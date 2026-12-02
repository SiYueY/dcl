#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include <fastrtps/types/DynamicTypeBuilder.h>
#include <fastrtps/types/DynamicTypeBuilderFactory.h>
#include <fastrtps/types/TypeObjectFactory.h>

#include "dmw/context.hpp"
#include "dmw/dynamic_value.hpp"
#include "dmw/extension_diagnostics.hpp"
#include "dmw/extension_resource_policy.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "dmw/generic_conversion.hpp"
#include "dmw/generic_publisher.hpp"
#include "dmw/generic_subscriber.hpp"
#include "dmw/node.hpp"
#include "dmw/qos.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/serialized_sample.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/type_archive.hpp"
#include "dmw/type_schema.hpp"
#include "dmw/wait_set.hpp"
#include "impl/native_type_registry_coordinator.hpp"
#include "impl/type_archive_codec.hpp"
#include <openssl/evp.h>

namespace {

namespace xt = eprosima::fastrtps::types;
using dmw::MemberPathElement;

struct BuiltArchiveSchema {
    std::string name;
    xt::TypeIdentifier cid;
    xt::TypeObject cobj;
    xt::TypeIdentifier mid;
    xt::TypeObject mobj;
    xt::TypeInformation info;
};

xt::TypeIdentifier compute_object_id(const xt::TypeObject& obj) {
    auto bytes = dmw::impl::encode_type_object_compat(obj, 65536).value();
    std::uint8_t digest[16]{};
    unsigned int len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    assert(ctx != nullptr);
    assert(EVP_DigestInit_ex(ctx, EVP_md5(), nullptr) == 1);
    assert(EVP_DigestUpdate(ctx, bytes.data(), bytes.size()) == 1);
    assert(EVP_DigestFinal_ex(ctx, digest, &len) == 1 && len == 16);
    EVP_MD_CTX_free(ctx);

    xt::TypeIdentifier id;
    xt::EquivalenceHash h{};
    std::memcpy(h, digest, sizeof(h));
    id.equivalence_hash(h);
    id._d(obj._d());
    return id;
}

xt::NameHash compute_name_hash(const char* name) {
    std::uint8_t digest[16]{};
    unsigned int dlen = 0;
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    assert(md != nullptr);
    assert(EVP_DigestInit_ex(md, EVP_md5(), nullptr) == 1);
    assert(EVP_DigestUpdate(md, name, std::strlen(name)) == 1);
    assert(EVP_DigestFinal_ex(md, digest, &dlen) == 1 && dlen == 16);
    EVP_MD_CTX_free(md);
    xt::NameHash nh{};
    std::memcpy(nh.data(), digest, nh.size());
    return nh;
}

xt::TypeIdentifier make_prim_id(std::uint8_t tk) {
    xt::TypeIdentifier id;
    id._d(tk);
    return id;
}

xt::TypeIdentifier make_string_id(std::uint8_t bound) {
    xt::TypeIdentifier id;
    id._d(xt::TI_STRING8_SMALL);
    id.string_sdefn().bound(bound);
    return id;
}

xt::TypeIdentifier make_array_id(std::uint8_t bound, const xt::TypeIdentifier& elem) {
    xt::TypeIdentifier id;
    id._d(xt::TI_PLAIN_ARRAY_SMALL);
    id.array_sdefn().header().equiv_kind(xt::EK_BOTH);
    id.array_sdefn().array_bound_seq().push_back(bound);
    id.array_sdefn().element_identifier(&elem);
    return id;
}

xt::TypeIdentifier make_seq_id(std::uint8_t bound, const xt::TypeIdentifier& elem) {
    xt::TypeIdentifier id;
    id._d(xt::TI_PLAIN_SEQUENCE_SMALL);
    id.seq_sdefn().header().equiv_kind(xt::EK_BOTH);
    id.seq_sdefn().bound(bound);
    id.seq_sdefn().element_identifier(&elem);
    return id;
}

BuiltArchiveSchema build_complex_archive_schema() {
    auto* tof = xt::TypeObjectFactory::get_instance();

    // 1. Enum: DclArchColor { RED=0, GREEN=1, BLUE=2 }
    xt::TypeObject enum_cobj;
    enum_cobj._d(xt::EK_COMPLETE);
    enum_cobj.complete()._d(xt::TK_ENUM);
    enum_cobj.complete().enumerated_type().header().common().bit_bound(32);
    enum_cobj.complete().enumerated_type().header().detail().type_name("DclArchColor");

    xt::TypeObject enum_mobj;
    enum_mobj._d(xt::EK_MINIMAL);
    enum_mobj.minimal()._d(xt::TK_ENUM);
    enum_mobj.minimal().enumerated_type().header().common().bit_bound(32);

    for (const auto& kv : std::vector<std::pair<std::int32_t, const char*>>{
             {0, "RED"}, {1, "GREEN"}, {2, "BLUE"}}) {
        xt::CompleteEnumeratedLiteral clit;
        clit.common().value(kv.first);
        clit.detail().name(kv.second);
        enum_cobj.complete().enumerated_type().literal_seq().push_back(clit);

        xt::MinimalEnumeratedLiteral mlit;
        mlit.common().value(kv.first);
        mlit.detail().name_hash(compute_name_hash(kv.second));
        enum_mobj.minimal().enumerated_type().literal_seq().push_back(mlit);
    }
    const xt::TypeIdentifier enum_cid = compute_object_id(enum_cobj);
    const xt::TypeIdentifier enum_mid = compute_object_id(enum_mobj);
    tof->add_type_object("DclArchColor", &enum_cid, &enum_cobj);
    tof->add_type_object("DclArchColor", &enum_mid, &enum_mobj);

    // 2. Nested struct: DclArchInner { int32 a; float64 b; }
    auto add_struct_field = [](xt::TypeObject& cobj, xt::TypeObject& mobj, std::uint32_t id,
                               const char* name, const xt::TypeIdentifier& ctid,
                               const xt::TypeIdentifier& mtid) {
        xt::CompleteStructMember cm;
        cm.common().member_id(id);
        cm.common().member_type_id(ctid);
        cm.detail().name(name);
        cobj.complete().struct_type().member_seq().push_back(cm);

        xt::MinimalStructMember mm;
        mm.common().member_id(id);
        mm.common().member_type_id(mtid);
        mm.detail().name_hash(compute_name_hash(name));
        mobj.minimal().struct_type().member_seq().push_back(mm);
    };

    xt::TypeObject inner_cobj;
    inner_cobj._d(xt::EK_COMPLETE);
    inner_cobj.complete()._d(xt::TK_STRUCTURE);
    inner_cobj.complete().struct_type().header().detail().type_name("DclArchInner");

    xt::TypeObject inner_mobj;
    inner_mobj._d(xt::EK_MINIMAL);
    inner_mobj.minimal()._d(xt::TK_STRUCTURE);

    add_struct_field(
        inner_cobj, inner_mobj, 0, "a", make_prim_id(xt::TK_INT32), make_prim_id(xt::TK_INT32));
    add_struct_field(
        inner_cobj, inner_mobj, 1, "b", make_prim_id(xt::TK_FLOAT64), make_prim_id(xt::TK_FLOAT64));
    const xt::TypeIdentifier inner_cid = compute_object_id(inner_cobj);
    const xt::TypeIdentifier inner_mid = compute_object_id(inner_mobj);
    tof->add_type_object("DclArchInner", &inner_cid, &inner_cobj);
    tof->add_type_object("DclArchInner", &inner_mid, &inner_mobj);

    // 3. Root struct: DclArchOuter
    BuiltArchiveSchema out;
    out.name = "DclArchOuter";
    out.cobj._d(xt::EK_COMPLETE);
    out.cobj.complete()._d(xt::TK_STRUCTURE);
    out.cobj.complete().struct_type().header().detail().type_name("DclArchOuter");

    out.mobj._d(xt::EK_MINIMAL);
    out.mobj.minimal()._d(xt::TK_STRUCTURE);

    const auto arr_id = make_array_id(3, make_prim_id(xt::TK_INT16));
    const auto seq_id = make_seq_id(16, make_prim_id(xt::TK_UINT32));
    const auto str_id = make_string_id(64);

    add_struct_field(
        out.cobj, out.mobj, 0, "active", make_prim_id(xt::TK_BOOLEAN),
        make_prim_id(xt::TK_BOOLEAN));
    add_struct_field(out.cobj, out.mobj, 1, "color", enum_cid, enum_mid);
    add_struct_field(out.cobj, out.mobj, 2, "inner", inner_cid, inner_mid);
    add_struct_field(out.cobj, out.mobj, 3, "fixed", arr_id, arr_id);
    add_struct_field(out.cobj, out.mobj, 4, "items", seq_id, seq_id);
    add_struct_field(out.cobj, out.mobj, 5, "tag", str_id, str_id);

    out.cid = compute_object_id(out.cobj);
    out.mid = compute_object_id(out.mobj);
    tof->add_type_object("DclArchOuter", &out.cid, &out.cobj);
    tof->add_type_object("DclArchOuter", &out.mid, &out.mobj);

    out.info.complete().typeid_with_size().type_id(out.cid);
    out.info.minimal().typeid_with_size().type_id(out.mid);
    return out;
}

class DummyArchiveCodec final : public eprosima::fastdds::dds::TopicDataType {
public:
    explicit DummyArchiveCodec(const BuiltArchiveSchema& s) {
        setName(s.name.c_str());
        m_typeSize = 512;
        m_isGetKeyDefined = false;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
        type_identifier(eprosima::fastdds::dds::TypeIdV1(s.cid));
        type_object(eprosima::fastdds::dds::TypeObjectV1(s.cobj));
        type_information(eprosima::fastdds::dds::xtypes::TypeInformation(s.info));
    }

    bool serialize(void*, eprosima::fastrtps::rtps::SerializedPayload_t*) override { return false; }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t*, void*) override { return false; }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return [] { return 16U; };
    }
    void* createData() override { return new int(0); }
    void deleteData(void* p) override { delete static_cast<int*>(p); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

void write_file_bytes(const std::string& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    assert(f.good());
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    assert(f.good());
}

std::vector<std::uint8_t> read_file_bytes(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    assert(f.good());
    const auto sz = f.tellg();
    assert(sz > 0);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(sz));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(out.data()), sz);
    assert(f.good());
    return out;
}

std::vector<std::uint8_t> export_canonical_fixture_bytes(std::uint32_t domain_id) {
    auto schema = build_complex_archive_schema();
    auto mt_res = dmw::fastdds::MessageTypeAdapter::create(
        eprosima::fastdds::dds::TypeSupport(new DummyArchiveCodec(schema)),
        typeid(DummyArchiveCodec));
    if (!mt_res.has_value()) {
        std::cerr << "MessageTypeAdapter::create failed: " << mt_res.error().message() << "\n";
    }
    auto mt = std::move(mt_res.value());
    dmw::ContextOptions opts;
    opts.domain_id = domain_id;
    auto ctx = dmw::Context::create(opts).value();

    auto rt = ctx->resolve_runtime_type(mt.identity(), dmw::WaitTimeout::poll()).value();
    auto arch_res = rt.export_archive();
    if (!arch_res.has_value()) {
        std::cerr << "export_archive failed: " << arch_res.error().message() << "\n";
    }
    assert(arch_res.has_value());
    const auto& arch = arch_res.value();
    assert(arch.valid());
    assert(arch.format_major() == 1 && arch.format_minor() == 0);
    assert(arch.codec() == dmw::TypeArchiveCodec::FastDds2CompatDdsCdrLe);
    assert(arch.root_identity().wire_type_name() == "DclArchOuter");
    assert(arch.root_identity().level() == dmw::TypeIdentityLevel::CompleteAndMinimal);
    // Complete (outer + inner + enum) + Minimal (outer + inner + enum) = 6 entries!
    assert(arch.entries().size() == 6);

    auto bytes1 = dmw::encode_type_archive(arch).value();
    auto bytes2 = dmw::encode_type_archive(arch).value();
    assert(bytes1 == bytes2);  // deterministic canonical output
    assert(bytes1.size() > 16);
    assert(std::memcmp(bytes1.data(), "DCLTARCH", 8) == 0);

    auto diag = ctx->extension_diagnostics();
    assert(diag.type_archive_export_bytes == bytes1.size());

    // Decode & canonical round-trip check
    dmw::ExtensionResourcePolicy pol;
    auto decoded = dmw::decode_type_archive(dmw::ByteView(bytes1.data(), bytes1.size()), pol);
    assert(decoded.has_value());
    assert(decoded.value().entries().size() == 6);
    auto bytes3 = dmw::encode_type_archive(decoded.value()).value();
    assert(bytes3 == bytes1);

    assert(ctx->shutdown().has_value());
    return bytes1;
}

void test_preflight_rejections(const std::vector<std::uint8_t>& valid_bytes) {
    std::cout << "[2] Testing TypeArchive hostile/malformed/policy preflight rejections...\n";
    dmw::ExtensionResourcePolicy pol;

    // 1. Bad magic
    {
        auto b = valid_bytes;
        b[0] = 'X';
        auto r = dmw::decode_type_archive(dmw::ByteView(b.data(), b.size()), pol);
        assert(!r.has_value() && r.error().code() == dmw::ErrorCode::ProtocolFault);
    }
    // 2. Unsupported version
    {
        auto b = valid_bytes;
        b[8] = 2;
        auto r = dmw::decode_type_archive(dmw::ByteView(b.data(), b.size()), pol);
        assert(!r.has_value() && r.error().code() == dmw::ErrorCode::Unsupported);
    }
    // 3. Unsupported codec
    {
        auto b = valid_bytes;
        b[12] = 9;
        auto r = dmw::decode_type_archive(dmw::ByteView(b.data(), b.size()), pol);
        assert(!r.has_value() && r.error().code() == dmw::ErrorCode::Unsupported);
    }
    // 4. Non-zero flags
    {
        auto b = valid_bytes;
        b[14] = 1;
        auto r = dmw::decode_type_archive(dmw::ByteView(b.data(), b.size()), pol);
        assert(!r.has_value() && r.error().code() == dmw::ErrorCode::Unsupported);
    }
    // 5. Truncated
    {
        auto b = valid_bytes;
        b.resize(b.size() - 5);
        auto r = dmw::decode_type_archive(dmw::ByteView(b.data(), b.size()), pol);
        assert(!r.has_value() && r.error().code() == dmw::ErrorCode::ProtocolFault);
    }
    // 6. Trailing garbage
    {
        auto b = valid_bytes;
        b.push_back(0x00);
        auto r = dmw::decode_type_archive(dmw::ByteView(b.data(), b.size()), pol);
        assert(!r.has_value() && r.error().code() == dmw::ErrorCode::ProtocolFault);
    }
    // 7. Corrupted TypeObject byte (MD5 equivalence hash mismatch or grammar fault)
    {
        auto b = valid_bytes;
        b[b.size() - 2] ^= 0xFFU;
        auto r = dmw::decode_type_archive(dmw::ByteView(b.data(), b.size()), pol);
        assert(!r.has_value() && (r.error().code() == dmw::ErrorCode::ProtocolFault ||
                                  r.error().code() == dmw::ErrorCode::Unsupported ||
                                  r.error().code() == dmw::ErrorCode::ResourceExhausted));
    }
    // 8. Policy limits: max_type_archive_bytes and max_type_archive_entries
    {
        dmw::ExtensionResourcePolicy tight = pol;
        tight.max_type_archive_bytes = valid_bytes.size() - 1;
        auto r = dmw::decode_type_archive(dmw::ByteView(valid_bytes.data(), valid_bytes.size()), tight);
        assert(!r.has_value() && r.error().code() == dmw::ErrorCode::ResourceExhausted);
    }
    {
        dmw::ExtensionResourcePolicy tight = pol;
        tight.max_type_archive_entries = 2;
        auto r = dmw::decode_type_archive(dmw::ByteView(valid_bytes.data(), valid_bytes.size()), tight);
        assert(!r.has_value() && r.error().code() == dmw::ErrorCode::ResourceExhausted);
    }
    // 9. Reject SCC (0xB0) TypeIdentifier before native decode!
    {
        std::vector<std::uint8_t> scc_archive = {'D', 'C', 'L', 'T', 'A', 'R', 'C', 'H',
                                                 1,   0,   0,   0,   1,   0,   0,   0};
        auto put_u32 = [&](std::uint32_t v) {
            for (int i = 0; i < 4; ++i) scc_archive.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
        };
        auto put_field = [&](const std::vector<std::uint8_t>& f) {
            put_u32(static_cast<std::uint32_t>(f.size()));
            scc_archive.insert(scc_archive.end(), f.begin(), f.end());
        };
        put_field({'R', 'e', 'c'});
        put_field({});
        put_field({0xB0, 0x01, 0x02});  // SCC discriminator!
        put_u32(1);
        put_field({0xB0, 0x01, 0x02});
        put_field({0xF2, 0x51, 0x00, 0x00});
        auto r = dmw::decode_type_archive(
            dmw::ByteView(scc_archive.data(), scc_archive.size()), pol);
        assert(!r.has_value() && r.error().code() == dmw::ErrorCode::Unsupported);
    }
    // 10. Default invalid TypeArchive rejected by encode_type_archive
    {
        dmw::TypeArchive invalid;
        assert(!invalid.valid());
        auto r = dmw::encode_type_archive(invalid);
        assert(!r.has_value() && r.error().code() == dmw::ErrorCode::InvalidArgument);
    }
    std::cout << "  PASS\n";
}

// Executed in a 100% COLD child process: EMPTY TypeObjectFactory, ZERO static types, ZERO peers!
int run_cold_restore_child(const std::string& archive_path, std::uint32_t domain_id) {
    const auto raw = read_file_bytes(archive_path);
    dmw::ExtensionResourcePolicy pol;
    auto arch_res = dmw::decode_type_archive(dmw::ByteView(raw.data(), raw.size()), pol);
    if (!arch_res.has_value()) {
        std::cerr << "cold_restore: decode_type_archive failed: " << arch_res.error().message() << "\n";
        return 2;
    }

    // Confirm process-global TypeObjectFactory is truly cold before import!
    auto* tof = xt::TypeObjectFactory::get_instance();
    if (tof->get_type_object("DclArchOuter", true) != nullptr) {
        std::cerr << "cold_restore: TypeObjectFactory was NOT cold!\n";
        return 3;
    }

    // Also verify tight-policy Context rejects Stage A with ZERO native mutation!
    {
        dmw::ContextOptions tight_opts;
        tight_opts.domain_id = domain_id;
        tight_opts.extension_resources.max_type_archive_entries = 2;
        auto tight_ctx = dmw::Context::create(tight_opts).value();
        auto rej = tight_ctx->import_type_archive(arch_res.value());
        if (rej.has_value() || rej.error().code() != dmw::ErrorCode::ResourceExhausted) {
            std::cerr << "cold_restore: tight policy did not reject\n";
            return 4;
        }
        auto diag = tight_ctx->extension_diagnostics();
        if (diag.type_archive_reject_count != 1) {
            std::cerr << "cold_restore: reject counter not incremented\n";
            return 5;
        }
        (void)tight_ctx->shutdown();
    }

    dmw::ContextOptions opts;
    opts.domain_id = domain_id + 1U;
    auto ctx = dmw::Context::create(opts).value();

    auto rt_res = ctx->import_type_archive(arch_res.value());
    if (!dmw::impl::NativeTypeRegistryCoordinator::instance().preventive_admission_available()) {
        // Unpatched system Fast DDS must fail closed with Unsupported!
        if (!rt_res.has_value() && rt_res.error().code() == dmw::ErrorCode::Unsupported) {
            auto diag = ctx->extension_diagnostics();
            assert(diag.type_archive_reject_count >= 1);
            (void)ctx->shutdown();
            return 0;
        }
        std::cerr << "cold_restore: expected Unsupported on unpatched Fast DDS!\n";
        return 6;
    }

    if (!rt_res.has_value()) {
        std::cerr << "cold_restore: import_type_archive failed: " << rt_res.error().message() << "\n";
        return 7;
    }
    const auto rt = std::move(rt_res.value());
    assert(rt.identity().wire_type_name() == "DclArchOuter");
    assert(rt.identity().level() == dmw::TypeIdentityLevel::CompleteAndMinimal);

    // Idempotent second import succeeds cleanly
    auto rt2 = ctx->import_type_archive(arch_res.value());
    assert(rt2.has_value());
    assert(ctx->extension_diagnostics().type_archive_import_bytes == raw.size());

    // Introspect IDL & members from cold-restored RuntimeType
    auto idl = rt.schema(dmw::SchemaFormat::OmgIdl);
    assert(idl.has_value());
    assert(idl.value().text.find("struct DclArchOuter") != std::string::npos);
    assert(idl.value().text.find("DclArchInner") != std::string::npos);
    assert(rt.members().value().size() == 6);

    // Re-export from cold-restored RuntimeType and prove 100% byte-identical archive!
    auto reexport = rt.export_archive().value();
    auto rebytes = dmw::encode_type_archive(reexport).value();
    if (rebytes != raw) {
        std::cerr << "cold_restore: re-exported archive bytes differ from input!\n";
        return 8;
    }

    // Build DynamicValue, encode, publish via GenericPublisher -> receive via GenericSubscriber -> decode!
    auto node = ctx->create_node(dmw::NodeOptions{"cold_node", "/"}).value();
    auto qos = dmw::Qos::keep_last(4).value();
    assert(qos.set_reliability(dmw::ReliabilityKind::Reliable).has_value());
    auto gpub = node->create_generic_publisher(rt, "/cold_topic", qos).value();
    auto gsub = node->create_generic_subscriber(rt, "/cold_topic", qos).value();
    auto ws = ctx->create_wait_set().value();
    auto reg = ws->add(*gsub).value();

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        if (gpub->matched_subscriber_count().value() >= 1) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    assert(gpub->matched_subscriber_count().value() >= 1);

    auto b = dmw::DynamicValueBuilder::create(rt).value();
    assert(b.set_bool({MemberPathElement::member(0)}, true).has_value());
    assert(b.set_int64({MemberPathElement::member(1)}, 2).has_value());  // BLUE
    assert(b.set_int64({MemberPathElement::member(2), MemberPathElement::member(0)}, -321).has_value());
    assert(b.set_double({MemberPathElement::member(2), MemberPathElement::member(1)}, 6.25).has_value());
    assert(b.set_int64({MemberPathElement::member(3), MemberPathElement::index(0)}, -10).has_value());
    assert(b.set_int64({MemberPathElement::member(3), MemberPathElement::index(1)}, 20).has_value());
    assert(b.set_int64({MemberPathElement::member(3), MemberPathElement::index(2)}, -30).has_value());
    assert(b.append_uint64({MemberPathElement::member(4)}, 1000).has_value());
    assert(b.append_uint64({MemberPathElement::member(4)}, 2000).has_value());
    assert(b.set_string({MemberPathElement::member(5)}, "cold_ok").has_value());

    auto sample_out = dmw::encode(gpub->topic_identity(), rt, b.build().value()).value();
    assert(gpub->write(sample_out).has_value());

    auto wr = ws->wait(dmw::WaitTimeout::finite(std::chrono::seconds(5)).value()).value();
    assert(wr.status() == dmw::WaitStatus::Ready);

    dmw::SerializedSample sample_in;
    assert(gsub->read(sample_in).value() == true);
    auto dv = dmw::decode(rt, sample_in).value();
    assert(dv.member("active").value().as_bool().value() == true);
    assert(dv.member("color").value().as_int64().value() == 2);
    assert(dv.member("inner").value().member("a").value().as_int64().value() == -321);
    assert(std::fabs(dv.member("inner").value().member("b").value().as_double().value() - 6.25) < 1e-9);
    assert(dv.member("fixed").value().element(2).value().as_int64().value() == -30);
    assert(dv.member("items").value().element(1).value().as_uint64().value() == 2000);
    assert(dv.member("tag").value().as_string().value() == "cold_ok");

    assert(ws->remove(reg).has_value());
    assert(ctx->shutdown().has_value());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "dump") == 0) {
        const std::uint32_t dom = 180U + (static_cast<std::uint32_t>(getpid()) % 20U);
        const auto bytes = export_canonical_fixture_bytes(dom);
        write_file_bytes(argv[2], bytes);
        std::cout << "DUMPED " << bytes.size() << " bytes to " << argv[2] << "\n";
        return 0;
    }
    if (argc >= 4 && std::strcmp(argv[1], "cold_restore") == 0) {
        return run_cold_restore_child(
            argv[2], static_cast<std::uint32_t>(std::stoul(argv[3])));
    }

    const std::uint32_t base_dom = 180U + (static_cast<std::uint32_t>(getpid()) % 30U);
    std::cout << "[1] Testing TypeArchive export + canonical deterministic encode/decode...\n";
    const auto bytes = export_canonical_fixture_bytes(base_dom);
    std::cout << "  PASS (" << bytes.size() << " bytes)\n";

    test_preflight_rejections(bytes);

    std::cout << "[3] Testing isolated COLD process restore + Generic pub/sub + re-export...\n";
    const std::string tmp_path = "/tmp/dcl_type_archive_test_" + std::to_string(getpid()) + ".bin";
    write_file_bytes(tmp_path, bytes);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        std::string dom = std::to_string(base_dom + 2U);
        execl(argv[0], argv[0], "cold_restore", tmp_path.c_str(), dom.c_str(),
              static_cast<char*>(nullptr));
        _exit(127);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    std::remove(tmp_path.c_str());
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    const bool has_gnr =
        dmw::impl::NativeTypeRegistryCoordinator::instance().preventive_admission_available();
    std::cout << "  PASS (" << (has_gnr ? "cold restore + Generic E2E + byte-identical re-export"
                                        : "unpatched fail-closed")
              << ")\n";
    std::cout << "ALL S2-12 TYPE ARCHIVE TESTS PASSED\n";
    return 0;
}
