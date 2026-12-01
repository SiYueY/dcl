#include <array>
#include "impl/message_type_access.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <string>

#include <fastcdr/Cdr.h>
#include <fastcdr/FastBuffer.h>
#include <fastcdr/config.h>
#include <fastrtps/types/TypeObject.h>

#include "dmw/fastdds/message_type.hpp"
#include "dmw/context.hpp"
#include "impl/type_identity.hpp"
#include "impl/type_identity_relations.hpp"

namespace {
namespace xt = eprosima::fastrtps::types;

// Synthetic native metadata exercises immutable facts and the canonical hash
// arm, not schema resolution, provider qualification or native registration.
xt::TypeIdentifier identifier(std::uint8_t kind, std::uint8_t value) {
    xt::TypeIdentifier result;
    result._d(kind);
    std::fill_n(result.equivalence_hash(), sizeof(xt::EquivalenceHash), value);
    return result;
}

class IdentityCodec final : public eprosima::fastdds::dds::TopicDataType {
public:
    IdentityCodec() {
        setName("dmw.test.Identity");
        m_typeSize = 4;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
    }
    bool serialize(void*, eprosima::fastrtps::rtps::SerializedPayload_t*) override { return false; }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t*, void*) override {
        return false;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return [] { return 4U; };
    }
    void* createData() override { return new int(0); }
    void deleteData(void* value) override { delete static_cast<int*>(value); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

void native_encoding_matches(const xt::TypeIdentifier& id, dmw::ByteView expected) {
    std::array<char, 64> bytes{};
    eprosima::fastcdr::FastBuffer buffer(bytes.data(), bytes.size());
#if FASTCDR_VERSION_MAJOR == 1
    eprosima::fastcdr::Cdr cdr(
        buffer, eprosima::fastcdr::Cdr::LITTLE_ENDIANNESS, eprosima::fastcdr::Cdr::DDS_CDR);
    id.serialize(cdr);
    const auto size = cdr.getSerializedDataLength();
#else
    eprosima::fastcdr::Cdr cdr(
        buffer, eprosima::fastcdr::Cdr::LITTLE_ENDIANNESS, eprosima::fastcdr::CdrVersion::XCDRv1);
    cdr.set_encoding_flag(eprosima::fastcdr::EncodingAlgorithmFlag::PLAIN_CDR);
    id.serialize(cdr);
    const auto size = cdr.get_serialized_data_length();
#endif
    assert(size == expected.size());
    assert(std::memcmp(bytes.data(), expected.data(), size) == 0);
}

}  // namespace

int main() {
    static_assert(dmw::ByteView{}.empty() && dmw::ByteView{}.valid());
    static_assert(!dmw::ByteView(nullptr, 1).valid());
    dmw::TypeIdentity empty;
    assert(!empty.valid() && empty.wire_type_name().empty());
    assert(!empty.minimal_identifier().valid() && empty.minimal_identifier().bytes().empty());
    auto name_only = dmw::fastdds::create_message_type<IdentityCodec, int>();
    assert(name_only && name_only.value().identity().valid());
    assert(name_only.value().identity().level() == dmw::TypeIdentityLevel::NameOnly);
    assert(name_only.value().identity().wire_type_name() == name_only.value().type_name());
    assert(!name_only.value().schema_digest());

    const auto minimal = identifier(xt::EK_MINIMAL, 17);
    const auto complete = identifier(xt::EK_COMPLETE, 23);
    xt::TypeInformation information;
    information.minimal().typeid_with_size().type_id(minimal);
    information.complete().typeid_with_size().type_id(complete);
    eprosima::fastdds::dds::TypeSupport codec(new IdentityCodec());
    codec->type_information(eprosima::fastdds::dds::xtypes::TypeInformation(information));
    codec->type_identifier(eprosima::fastdds::dds::TypeIdV1(minimal));
    std::string digest = "provider-schema-digest";
    auto type =
        dmw::fastdds::MessageTypeAdapter::create(codec, typeid(IdentityCodec), nullptr, digest);
    assert(type);
    assert(type.value().identity().level() == dmw::TypeIdentityLevel::CompleteAndMinimal);
    assert(type.value().schema_digest().value() == digest);
    native_encoding_matches(minimal, type.value().identity().minimal_identifier().bytes());
    native_encoding_matches(complete, type.value().identity().complete_identifier().bytes());
    auto snapshot = type.value().identity();
    digest.assign("changed");
    codec->type_information()->type_information.complete().typeid_with_size().type_id(
        identifier(xt::EK_COMPLETE, 42));
    codec->type_identifier()->m_type_identifier = identifier(xt::EK_MINIMAL, 43);
    assert(type.value().schema_digest().value() == "provider-schema-digest");
    native_encoding_matches(complete, snapshot.complete_identifier().bytes());
    auto retained = dmw::impl::MessageTypeAccess::codec(type.value());
    assert(retained->type_information() != codec->type_information());
    assert(retained->type_identifier() != codec->type_identifier());
    assert(
        retained->type_information()->type_information.complete().typeid_with_size().type_id() ==
        complete);
    assert(retained->type_identifier()->m_type_identifier == minimal);
    type.value() = name_only.value();
    native_encoding_matches(complete, snapshot.complete_identifier().bytes());
    assert(dmw::impl::compare_type_identities(snapshot, snapshot) == dmw::TypeIdentityMatch::Same);
    assert(
        dmw::impl::compare_type_identities(snapshot, name_only.value().identity()) ==
        dmw::TypeIdentityMatch::Unknown);

    // Pair knowledge belongs to live registrations. A Minimal identifier can
    // correspond to multiple Complete identifiers; learning one must not make
    // two different Complete identities interchangeable on one registration.
    const auto min_bytes = snapshot.minimal_identifier().bytes();
    const auto full_bytes = snapshot.complete_identifier().bytes();
    const auto minimal_only = dmw::impl::TypeIdentityAccess::create(
        "alias-minimal", {min_bytes.data(), min_bytes.data() + min_bytes.size()}, {});
    const auto complete_only = dmw::impl::TypeIdentityAccess::create(
        "alias-complete", {}, {full_bytes.data(), full_bytes.data() + full_bytes.size()});
    dmw::impl::TypeIdentityRelations relations;
    auto facts = relations.retain(minimal_only);
    assert(relations.compare(*facts, complete_only) == dmw::TypeIdentityMatch::Unknown);
    auto witness = relations.retain(snapshot);
    assert(relations.compare(*facts, complete_only) == dmw::TypeIdentityMatch::Same);
    assert(relations.learn(*facts, complete_only));
    witness.reset();
    assert(relations.compare(*facts, complete_only) == dmw::TypeIdentityMatch::Same);
    auto other_complete_bytes =
        std::vector<std::uint8_t>(full_bytes.data(), full_bytes.data() + full_bytes.size());
    other_complete_bytes.back() ^= 1;
    const auto another_pair = dmw::impl::TypeIdentityAccess::create(
        "another-complete", {min_bytes.data(), min_bytes.data() + min_bytes.size()},
        other_complete_bytes);
    assert(relations.consistent(another_pair));
    assert(relations.compare(*facts, another_pair) == dmw::TypeIdentityMatch::Different);
    assert(!relations.learn(*facts, another_pair));
    auto other_minimal_bytes =
        std::vector<std::uint8_t>(min_bytes.data(), min_bytes.data() + min_bytes.size());
    other_minimal_bytes.back() ^= 1;
    const auto conflicting_pair = dmw::impl::TypeIdentityAccess::create(
        "inconsistent-pair", other_minimal_bytes,
        {full_bytes.data(), full_bytes.data() + full_bytes.size()});
    assert(!relations.consistent(conflicting_pair));
    assert(!relations.learn(*facts, conflicting_pair));
    facts.reset();
    auto fresh_facts = relations.retain(minimal_only);
    assert(relations.compare(*fresh_facts, complete_only) == dmw::TypeIdentityMatch::Unknown);

    codec->type_information(eprosima::fastdds::dds::xtypes::TypeInformation(information));
    auto conflicting = dmw::fastdds::MessageTypeAdapter::create(codec, typeid(IdentityCodec));
    assert(!conflicting && conflicting.error().code() == dmw::ErrorCode::TypeMismatch);
    codec->type_identifier(eprosima::fastdds::dds::TypeIdV1(minimal));
    auto invalid_digest = dmw::fastdds::MessageTypeAdapter::create(
        codec, typeid(IdentityCodec), nullptr, std::string_view("a\0b", 3));
    assert(!invalid_digest && invalid_digest.error().code() == dmw::ErrorCode::InvalidArgument);

    auto original = dmw::fastdds::MessageTypeAdapter::create(codec, typeid(IdentityCodec));
    assert(original);
    information.complete().typeid_with_size().type_id(identifier(xt::EK_COMPLETE, 41));
    codec->type_information(eprosima::fastdds::dds::xtypes::TypeInformation(information));
    auto different = dmw::fastdds::MessageTypeAdapter::create(codec, typeid(IdentityCodec));
    assert(different);
    assert(
        dmw::impl::compare_type_identities(
            original.value().identity(), different.value().identity()) ==
        dmw::TypeIdentityMatch::Different);
    dmw::ContextOptions options;
    options.domain_id = 153;
    auto context = dmw::Context::create(options);
    assert(context);
    dmw::NodeOptions node_options;
    node_options.node_name = "identity_collision";
    auto node = context.value()->create_node(node_options);
    assert(node);
    auto first = node.value()->create_publisher(original.value(), "first", {});
    assert(first);
    auto rejected = node.value()->create_publisher(different.value(), "second", {});
    assert(!rejected && rejected.error().code() == dmw::ErrorCode::TypeMismatch);
    first.value().reset();
    node.value().reset();
    assert(context.value()->shutdown());
    assert(context.value()->finalize());
    original.value() = name_only.value();
    different.value() = name_only.value();
    retained.reset();
    codec.reset();
    native_encoding_matches(complete, snapshot.complete_identifier().bytes());
}
