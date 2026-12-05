#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstring>
#include <thread>

#include <fastrtps/types/DynamicTypeBuilderFactory.h>
#include <fastrtps/types/DynamicTypeBuilder.h>

#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "dmw/publisher.hpp"
#include "dmw/subscriber.hpp"
#include "dmw/client.hpp"
#include "dmw/server.hpp"
#include "impl/native_sample.hpp"

namespace {
struct Padded {
    std::uint64_t sentinel{0xabcddcba11223344ULL};
    int value{0};
};
int& value(int& sample) { return sample; }
int& value(Padded& sample) {
    assert(sample.sentinel == 0xabcddcba11223344ULL);
    return sample.value;
}

struct Schema {
    eprosima::fastrtps::types::TypeIdentifier id;
    eprosima::fastrtps::types::TypeObject object;
    eprosima::fastrtps::types::TypeIdentifier minimal_id;
    eprosima::fastrtps::types::TypeObject minimal_object;
    Schema() {
        auto* factory = eprosima::fastrtps::types::DynamicTypeBuilderFactory::get_instance();
        auto* builder = factory->create_struct_builder();
        assert(builder);
        assert(
            builder->set_name("DclNativeDispatch") ==
            eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK);
        assert(
            builder->add_member(0, "value", factory->create_int32_type()) ==
            eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK);
        auto type = builder->build();
        assert(type);
        factory->build_type_object(type, object);
        factory->build_type_identifier(type, id);
        factory->build_type_object(type, minimal_object, false);
        factory->build_type_identifier(type, minimal_id, false);
        assert(
            factory->delete_builder(builder) ==
            eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK);
    }
};
const Schema& schema() {
    static const Schema result;
    return result;
}

// Two concrete ABIs encode the same SDK-built, one-member wire structure.
enum class Facet { Complete, Minimal, Pair };

template <class T, bool Keyed = false>
class Codec final : public eprosima::fastdds::dds::TopicDataType {
public:
    explicit Codec(Facet facet = Facet::Complete) {
        setName("DclNativeDispatch");
        m_typeSize = 8;
        m_isGetKeyDefined = Keyed;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
        type_identifier(eprosima::fastdds::dds::TypeIdV1(
            facet == Facet::Minimal ? schema().minimal_id : schema().id));
        type_object(eprosima::fastdds::dds::TypeObjectV1(
            facet == Facet::Minimal ? schema().minimal_object : schema().object));
        if (facet == Facet::Pair) {
            eprosima::fastrtps::types::TypeInformation information;
            information.minimal().typeid_with_size().type_id(schema().minimal_id);
            information.complete().typeid_with_size().type_id(schema().id);
            type_information(eprosima::fastdds::dds::xtypes::TypeInformation(information));
        }
    }
    bool serialize(void* source, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        if (throw_allocation) throw std::bad_alloc();
        assert(payload->max_size >= 8);
        const unsigned char header[4]{0, 1, 0, 0};
        std::memcpy(payload->data, header, 4);
        std::memcpy(payload->data + 4, &value(*static_cast<T*>(source)), 4);
        payload->length = 8;
        return true;
    }
    bool deserialize(
        eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* target) override {
        if (throw_allocation) throw std::bad_alloc();
        if (payload->length != 8) return false;
        std::memcpy(&value(*static_cast<T*>(target)), payload->data + 4, 4);
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return [] { return 8U; };
    }
    void* createData() override { return new T{}; }
    void deleteData(void* data) override { delete static_cast<T*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
    bool is_bounded() const override { return true; }
    static inline bool throw_allocation{false};
};

void roundtrip(
    const dmw::MessageType& writer_type, const dmw::MessageType& reader_type, const void* input,
    void* output, bool reverse, const dmw::MessageType* pair_witness = nullptr) {
    dmw::ContextOptions options;
    options.domain_id = 154;
    auto context = dmw::Context::create(options);
    assert(context);
    dmw::NodeOptions node_options;
    node_options.node_name = "native_dispatch";
    auto node = context.value()->create_node(node_options);
    assert(node);
    const auto qos = dmw::Qos::ros2_default();
    std::unique_ptr<dmw::Publisher> publisher;
    std::unique_ptr<dmw::Subscriber> subscriber;
    std::unique_ptr<dmw::Publisher> witness;
    auto create_writer = [&] {
        auto result = node.value()->create_publisher(writer_type, "/dispatch", qos);
        assert(result);
        publisher = std::move(result.value());
    };
    auto create_reader = [&] {
        auto result = node.value()->create_subscriber(reader_type, "/dispatch", qos);
        assert(result);
        subscriber = std::move(result.value());
    };
    if (reverse) {
        create_reader();
        if (pair_witness) {
            // A cross-name pair observation authorizes the other facet. Its
            // registration can retire after the requesting registration has
            // retained the proof needed by subsequent native callbacks.
            auto unknown = node.value()->create_publisher(writer_type, "/dispatch", qos);
            assert(!unknown && unknown.error().code() == dmw::ErrorCode::TypeMismatch);
            auto result = node.value()->create_publisher(*pair_witness, "/witness", qos);
            assert(result);
            witness = std::move(result.value());
        }
        create_writer();
    } else {
        create_writer();
        if (pair_witness) {
            auto unknown = node.value()->create_subscriber(reader_type, "/dispatch", qos);
            assert(!unknown && unknown.error().code() == dmw::ErrorCode::TypeMismatch);
            auto result = node.value()->create_publisher(*pair_witness, "/witness", qos);
            assert(result);
            witness = std::move(result.value());
        }
        create_reader();
    }
    witness.reset();
    if (pair_witness) {
        eprosima::fastdds::dds::TypeSupport conflicting_codec(new Codec<int>(Facet::Pair));
        conflicting_codec->setName("DclConflictingPair");
        auto conflicting_minimal = schema().minimal_id;
        conflicting_minimal.equivalence_hash()[0] ^= 1;
        conflicting_codec->type_information()
            ->type_information.minimal()
            .typeid_with_size()
            .type_id(conflicting_minimal);
        auto conflicting =
            dmw::fastdds::MessageTypeAdapter::create(conflicting_codec, typeid(Codec<int>));
        assert(conflicting);
        auto rejected = node.value()->create_publisher(conflicting.value(), "/conflicting", qos);
        assert(!rejected && rejected.error().code() == dmw::ErrorCode::TypeMismatch);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (publisher->matched_subscriber_count().value() == 0 ||
           subscriber->matched_publisher_count().value() == 0) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    assert(publisher->write(input));
    dmw::MessageInfo info;
    for (;;) {
        const auto received = subscriber->read(output, info);
        assert(received);
        if (received.value()) break;
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    assert(info.writer_sequence_valid);
    assert(!info.instance_handle_valid);
    if (pair_witness) {
        // The registration can learn a pair without mutating either public
        // snapshot, and retired facts must not authorize a fresh registration.
        assert(writer_type.identity().level() != dmw::TypeIdentityLevel::CompleteAndMinimal);
        assert(reader_type.identity().level() != dmw::TypeIdentityLevel::CompleteAndMinimal);
        publisher.reset();
        subscriber.reset();
        create_writer();
        auto unknown = node.value()->create_subscriber(reader_type, "/dispatch", qos);
        assert(!unknown && unknown.error().code() == dmw::ErrorCode::TypeMismatch);
    }
}
}  // namespace

int main() {
    auto small = dmw::fastdds::create_message_type<Codec<int>, int>();
    auto padded = dmw::fastdds::create_message_type<Codec<Padded>, Padded>();
    assert(small && padded);
    auto auto_fill_codec = eprosima::fastdds::dds::TypeSupport(new Codec<int>());
    auto_fill_codec->auto_fill_type_object(true);
    auto_fill_codec->auto_fill_type_information(true);
    auto auto_fill_type = dmw::fastdds::MessageTypeAdapter::create(
        auto_fill_codec, typeid(Codec<int>),
        &dmw::fastdds::detail::transactional_receive_commit<int>);
    assert(auto_fill_type);
    auto native = dmw::impl::make_native_type_support(auto_fill_type.value());
    assert(!native->auto_fill_type_object());
    assert(!native->auto_fill_type_information());
    assert(native->type_identifier());
    assert(native->type_object());
    assert(!native->is_plain());
    int input = 43;
    Padded output;
    dmw::impl::NativeSample write(small.value(), dmw::impl::NativeSample::Kind::TypedInput, &input);
    dmw::impl::NativeSample read(
        padded.value(), dmw::impl::NativeSample::Kind::TypedOutput, &output);
    eprosima::fastrtps::rtps::SerializedPayload_t payload(8);
    assert(native->serialize(&write, &payload));
    assert(native->deserialize(&payload, &read));
    assert(read.valid && output.value == input);
    assert(!native->serialize(&read, &payload));
    assert(!native->deserialize(&payload, &write));
    payload.length = 9;
    assert(!native->deserialize(&payload, &read));
    assert(!read.valid);
    payload.length = 8;
    Codec<Padded>::throw_allocation = true;
    assert(!native->deserialize(&payload, &read));
    bool allocation_thrown = false;
    try {
        read.rethrow_allocation();
    } catch (const std::bad_alloc&) {
        allocation_thrown = true;
    }
    assert(allocation_thrown && !read.valid);
    Codec<Padded>::throw_allocation = false;
    assert(native->deserialize(&payload, &read) && read.valid);
    auto* scratch = native->createData();
    assert(scratch);
    assert(!native->serialize(scratch, &payload));
    assert(native->deserialize(&payload, scratch));
    assert(native->serialize(scratch, &payload));
    native->deleteData(scratch);

    roundtrip(small.value(), padded.value(), &input, &output, false);
    assert(output.value == input);
    input = 79;
    roundtrip(small.value(), padded.value(), &input, &output, true);
    assert(output.value == input);
    int restored = 0;
    roundtrip(padded.value(), small.value(), &output, &restored, false);
    assert(restored == output.value);

    eprosima::fastdds::dds::TypeSupport minimal_codec(new Codec<int>(Facet::Minimal));
    auto minimal = dmw::fastdds::MessageTypeAdapter::create(
        minimal_codec, typeid(Codec<int>),
        &dmw::fastdds::detail::transactional_receive_commit<int>);
    assert(minimal && minimal.value().identity().level() == dmw::TypeIdentityLevel::Minimal);
    eprosima::fastdds::dds::TypeSupport paired_codec(new Codec<int>(Facet::Pair));
    paired_codec->setName("DclPairWitness");
    auto pair = dmw::fastdds::MessageTypeAdapter::create(paired_codec, typeid(Codec<int>));
    assert(pair && pair.value().identity().level() == dmw::TypeIdentityLevel::CompleteAndMinimal);
    roundtrip(minimal.value(), padded.value(), &input, &output, false, &pair.value());
    roundtrip(minimal.value(), padded.value(), &input, &output, true, &pair.value());
    roundtrip(padded.value(), minimal.value(), &output, &restored, false, &pair.value());
    roundtrip(padded.value(), minimal.value(), &output, &restored, true, &pair.value());
    eprosima::fastdds::dds::TypeSupport paired_padded_codec(new Codec<Padded>(Facet::Pair));
    auto paired_padded = dmw::fastdds::MessageTypeAdapter::create(
        paired_padded_codec, typeid(Codec<Padded>),
        &dmw::fastdds::detail::transactional_receive_commit<Padded>);
    assert(paired_padded);
    roundtrip(minimal.value(), paired_padded.value(), &input, &output, false);
    roundtrip(minimal.value(), paired_padded.value(), &input, &output, true);
    roundtrip(padded.value(), small.value(), &output, &restored, true);
    assert(restored == output.value);

    auto keyed = dmw::fastdds::create_message_type<Codec<int, true>, int>();
    assert(keyed);
    auto context = dmw::Context::create({});
    assert(context);
    dmw::NodeOptions options;
    options.node_name = "keyed_gate";
    auto node = context.value()->create_node(options);
    assert(node);
    auto existing = node.value()->create_publisher(small.value(), "/capacity", dmw::Qos{});
    assert(existing);
    eprosima::fastdds::dds::TypeSupport oversized_codec(new Codec<int>());
    oversized_codec->m_typeSize = 16;
    auto oversized = dmw::fastdds::MessageTypeAdapter::create(oversized_codec, typeid(Codec<int>));
    assert(oversized);
    auto oversized_writer =
        node.value()->create_publisher(oversized.value(), "/capacity_two", dmw::Qos{});
    assert(!oversized_writer && oversized_writer.error().code() == dmw::ErrorCode::Unsupported);
    auto keyed_writer = node.value()->create_publisher(keyed.value(), "/profile", dmw::Qos{});
    assert(!keyed_writer && keyed_writer.error().code() == dmw::ErrorCode::Unsupported);
    const auto denied = node.value()->create_subscriber(keyed.value(), "/keyed", dmw::Qos{});
    assert(!denied && denied.error().code() == dmw::ErrorCode::Unsupported);
    auto write_only = dmw::fastdds::create_message_type<Codec<int>>();
    assert(write_only);
    auto write_only_publisher =
        node.value()->create_publisher(write_only.value(), "/write_only", dmw::Qos{});
    assert(write_only_publisher && write_only_publisher.value()->write(&input));
    auto unsafe_receive =
        node.value()->create_subscriber(write_only.value(), "/write_only", dmw::Qos{});
    assert(!unsafe_receive && unsafe_receive.error().code() == dmw::ErrorCode::Unsupported);
    auto unsafe_client = node.value()->create_client(
        dmw::ServiceType(small.value(), write_only.value()), "/unsafe_response", dmw::Qos{});
    auto unsafe_server = node.value()->create_server(
        dmw::ServiceType(write_only.value(), small.value()), "/unsafe_request", dmw::Qos{});
    assert(!unsafe_client && unsafe_client.error().code() == dmw::ErrorCode::Unsupported);
    assert(!unsafe_server && unsafe_server.error().code() == dmw::ErrorCode::Unsupported);
}
