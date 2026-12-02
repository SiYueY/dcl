#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include <fastcdr/Cdr.h>
#include <fastcdr/FastBuffer.h>
#include <fastrtps/types/DynamicTypeBuilder.h>
#include <fastrtps/types/DynamicTypeBuilderFactory.h>
#include <fastrtps/types/TypeObjectFactory.h>

#include "dmw/context.hpp"
#include "dmw/dynamic_value.hpp"
#include "dmw/extension_diagnostics.hpp"
#include "dmw/extension_resource_policy.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "dmw/generic_conversion.hpp"
#include "dmw/generic_instance_key.hpp"
#include "dmw/generic_publisher.hpp"
#include "dmw/generic_subscriber.hpp"
#include "dmw/graph.hpp"
#include "dmw/graph_event.hpp"
#include "dmw/node.hpp"
#include "dmw/owned_payload.hpp"
#include "dmw/publisher.hpp"
#include "dmw/qos.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/serialized_sample.hpp"
#include "dmw/subscriber.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/type_schema.hpp"
#include "dmw/wait_set.hpp"
#include "impl/native_type_registry_coordinator.hpp"

namespace {

namespace xt = eprosima::fastrtps::types;
using dmw::MemberPath;
using dmw::MemberPathElement;

struct RichMessage {
    bool flag{false};
    std::int32_t count{0};
    double score{0.0};
    std::string label;
    std::vector<std::uint16_t> samples;
    std::int32_t inner_x{0};
    std::int32_t inner_y{0};
};

struct BuiltSchema {
    std::string name;
    xt::TypeIdentifier id;
    xt::TypeObject obj;
    xt::TypeInformation info;
};

BuiltSchema build_rich_schema(bool register_in_factory) {
    auto* factory = xt::DynamicTypeBuilderFactory::get_instance();
    auto* tof = xt::TypeObjectFactory::get_instance();

    auto* inner_b = factory->create_struct_builder();
    assert(inner_b != nullptr);
    assert(inner_b->set_name("DclPoint") == xt::ReturnCode_t::RETCODE_OK);
    assert(inner_b->add_member(0, "x", factory->create_int32_type()) == xt::ReturnCode_t::RETCODE_OK);
    assert(inner_b->add_member(1, "y", factory->create_int32_type()) == xt::ReturnCode_t::RETCODE_OK);
    auto inner_dt = inner_b->build();
    assert(inner_dt != nullptr);
    xt::TypeObject inner_obj;
    xt::TypeIdentifier inner_id;
    factory->build_type_object(inner_dt, inner_obj, true);
    factory->build_type_identifier(inner_dt, inner_id, true);

    auto* seq_b = factory->create_sequence_builder(factory->create_uint16_type(), 16);
    assert(seq_b != nullptr);
    auto seq_dt = seq_b->build();
    assert(seq_dt != nullptr);

    auto* str_b = factory->create_string_builder(64);
    assert(str_b != nullptr);
    auto str_dt = str_b->build();
    assert(str_dt != nullptr);

    auto* outer_b = factory->create_struct_builder();
    assert(outer_b != nullptr);
    assert(outer_b->set_name("DclRichMsg") == xt::ReturnCode_t::RETCODE_OK);
    assert(outer_b->add_member(0, "flag", factory->create_bool_type()) == xt::ReturnCode_t::RETCODE_OK);
    assert(outer_b->add_member(1, "count", factory->create_int32_type()) == xt::ReturnCode_t::RETCODE_OK);
    assert(outer_b->add_member(2, "score", factory->create_float64_type()) == xt::ReturnCode_t::RETCODE_OK);
    assert(outer_b->add_member(3, "label", str_dt) == xt::ReturnCode_t::RETCODE_OK);
    assert(outer_b->add_member(4, "samples", seq_dt) == xt::ReturnCode_t::RETCODE_OK);
    assert(outer_b->add_member(5, "origin", inner_dt) == xt::ReturnCode_t::RETCODE_OK);
    auto outer_dt = outer_b->build();
    assert(outer_dt != nullptr);

    BuiltSchema out;
    out.name = "DclRichMsg";
    factory->build_type_object(outer_dt, out.obj, true);
    factory->build_type_identifier(outer_dt, out.id, true);
    assert(out.id._d() == xt::EK_COMPLETE);
    assert(out.obj._d() == xt::EK_COMPLETE);

    if (register_in_factory) {
        tof->add_type_object("DclPoint", &inner_id, &inner_obj);
        tof->add_type_object("DclRichMsg", &out.id, &out.obj);
    }

    out.info.complete().typeid_with_size().type_id(out.id);
    out.info.complete().dependent_typeid_count(1);
    xt::TypeIdentifierWithSize dep;
    dep.type_id(inner_id);
    out.info.complete().dependent_typeids().push_back(dep);

    factory->delete_builder(outer_b);
    factory->delete_builder(str_b);
    factory->delete_builder(seq_b);
    factory->delete_builder(inner_b);
    return out;
}

BuiltSchema build_keyed_schema(const std::string& name, bool long_key) {
    auto* factory = xt::DynamicTypeBuilderFactory::get_instance();
    auto* tof = xt::TypeObjectFactory::get_instance();

    auto* b = factory->create_struct_builder();
    assert(b != nullptr);
    assert(b->set_name(name) == xt::ReturnCode_t::RETCODE_OK);
    assert(b->add_member(0, "id", factory->create_int32_type()) == xt::ReturnCode_t::RETCODE_OK);
    assert(b->apply_annotation_to_member(0, xt::ANNOTATION_KEY_ID, "value", "true") ==
           xt::ReturnCode_t::RETCODE_OK);
    if (long_key) {
        auto* sb = factory->create_string_builder(128);
        auto sdt = sb->build();
        assert(b->add_member(1, "key_str", sdt) == xt::ReturnCode_t::RETCODE_OK);
        assert(b->apply_annotation_to_member(1, xt::ANNOTATION_KEY_ID, "value", "true") ==
               xt::ReturnCode_t::RETCODE_OK);
        factory->delete_builder(sb);
    }
    assert(b->add_member(long_key ? 2 : 1, "value", factory->create_int32_type()) ==
           xt::ReturnCode_t::RETCODE_OK);

    auto dt = b->build();
    assert(dt != nullptr);
    BuiltSchema out;
    out.name = name;
    factory->build_type_object(dt, out.obj, true);
    factory->build_type_identifier(dt, out.id, true);
    out.obj.complete().struct_type().member_seq()[0].common().member_flags().IS_KEY(true);
    if (long_key) {
        out.obj.complete().struct_type().member_seq()[1].common().member_flags().IS_KEY(true);
    }
    tof->add_type_object(name, &out.id, &out.obj);
    out.info.complete().typeid_with_size().type_id(out.id);
    factory->delete_builder(b);
    return out;
}

class RichMessageCodec final : public eprosima::fastdds::dds::TopicDataType {
public:
    RichMessageCodec(const BuiltSchema& schema, bool attach_xtypes) {
        setName(schema.name.c_str());
        m_typeSize = 4096;
        m_isGetKeyDefined = false;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
        if (attach_xtypes) {
            type_identifier(eprosima::fastdds::dds::TypeIdV1(schema.id));
            type_object(eprosima::fastdds::dds::TypeObjectV1(schema.obj));
            type_information(eprosima::fastdds::dds::xtypes::TypeInformation(schema.info));
        }
    }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        const auto* msg = static_cast<const RichMessage*>(data);
        eprosima::fastcdr::FastBuffer fastbuffer(
            reinterpret_cast<char*>(payload->data), payload->max_size);
        eprosima::fastcdr::Cdr ser(
            fastbuffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN,
#if FASTCDR_VERSION_MAJOR >= 2
            eprosima::fastcdr::CdrVersion::XCDRv1
#else
            eprosima::fastcdr::Cdr::DDS_CDR
#endif
        );
#if FASTCDR_VERSION_MAJOR >= 2
        ser.set_encoding_flag(eprosima::fastcdr::EncodingAlgorithmFlag::PLAIN_CDR);
#endif
        payload->encapsulation =
            ser.endianness() == eprosima::fastcdr::Cdr::BIG_ENDIANNESS ? CDR_BE : CDR_LE;
        ser.serialize_encapsulation();
        ser << msg->flag << msg->count << msg->score << msg->label << msg->samples << msg->inner_x
            << msg->inner_y;
#if FASTCDR_VERSION_MAJOR >= 2
        payload->length = static_cast<std::uint32_t>(ser.get_serialized_data_length());
#else
        payload->length = static_cast<std::uint32_t>(ser.getSerializedDataLength());
#endif
        return true;
    }

    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        auto* msg = static_cast<RichMessage*>(data);
        eprosima::fastcdr::FastBuffer fastbuffer(
            reinterpret_cast<char*>(payload->data), payload->length);
        eprosima::fastcdr::Cdr deser(
            fastbuffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN,
#if FASTCDR_VERSION_MAJOR >= 2
            eprosima::fastcdr::CdrVersion::XCDRv1
#else
            eprosima::fastcdr::Cdr::DDS_CDR
#endif
        );
        deser.read_encapsulation();
        payload->encapsulation =
            deser.endianness() == eprosima::fastcdr::Cdr::BIG_ENDIANNESS ? CDR_BE : CDR_LE;
        deser >> msg->flag >> msg->count >> msg->score >> msg->label >> msg->samples >>
            msg->inner_x >> msg->inner_y;
        return true;
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        return [data]() -> std::uint32_t {
            const auto* msg = static_cast<const RichMessage*>(data);
            return static_cast<std::uint32_t>(
                64U + msg->label.size() + msg->samples.size() * sizeof(std::uint16_t));
        };
    }

    void* createData() override { return new RichMessage(); }
    void deleteData(void* data) override { delete static_cast<RichMessage*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
    bool is_bounded() const override { return false; }
};

class KeyedDummyCodec final : public eprosima::fastdds::dds::TopicDataType {
public:
    explicit KeyedDummyCodec(const BuiltSchema& schema) {
        setName(schema.name.c_str());
        m_typeSize = 256;
        m_isGetKeyDefined = true;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
        type_identifier(eprosima::fastdds::dds::TypeIdV1(schema.id));
        type_object(eprosima::fastdds::dds::TypeObjectV1(schema.obj));
        type_information(eprosima::fastdds::dds::xtypes::TypeInformation(schema.info));
    }

    bool serialize(void*, eprosima::fastrtps::rtps::SerializedPayload_t*) override { return false; }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t*, void*) override { return false; }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return [] { return 16U; };
    }
    void* createData() override { return new int(0); }
    void deleteData(void* d) override { delete static_cast<int*>(d); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

dmw::MessageType make_rich_message_type(
    const BuiltSchema& schema, bool attach_xtypes, std::string_view digest = {}) {
    eprosima::fastdds::dds::TypeSupport ts(new RichMessageCodec(schema, attach_xtypes));
    auto res = dmw::fastdds::MessageTypeAdapter::create(
        std::move(ts), typeid(RichMessageCodec),
        &dmw::fastdds::detail::transactional_receive_commit<RichMessage>, digest);
    assert(res.has_value());
    return std::move(res.value());
}

void test_policy_and_owned_payload(std::uint32_t domain_id) {
    std::cout << "[1] Testing ExtensionResourcePolicy & OwnedPayload...\n";
    {
        dmw::ContextOptions bad;
        bad.domain_id = domain_id;
        bad.extension_resources.max_generic_payload_bytes = 0;
        auto r = dmw::Context::create(bad);
        assert(!r.has_value());
        assert(r.error().code() == dmw::ErrorCode::InvalidArgument);
    }
    {
        dmw::ContextOptions bad;
        bad.domain_id = domain_id;
        bad.extension_resources.max_generic_payload_bytes = 2048;
        bad.extension_resources.generic_payload_pool_bytes = 1024;
        auto r = dmw::Context::create(bad);
        assert(!r.has_value());
        assert(r.error().code() == dmw::ErrorCode::InvalidArgument);
    }

    dmw::ContextOptions opts;
    opts.domain_id = domain_id;
    opts.extension_resources.max_generic_payload_bytes = 128;
    opts.extension_resources.generic_payload_pool_bytes = 192;
    auto ctx_res = dmw::Context::create(opts);
    assert(ctx_res.has_value());
    auto ctx = std::move(ctx_res.value());

    const std::uint8_t xcdr1_le[] = {0x00, 0x01, 0x00, 0x00, 1, 2, 3, 4};
    const std::uint8_t xcdr1_be[] = {0x00, 0x00, 0x00, 0x00, 1, 2, 3, 4};
    const std::uint8_t xcdr2_le[] = {0x00, 0x07, 0x00, 0x00, 1, 2, 3, 4};
    const std::uint8_t xcdr2_be[] = {0x00, 0x06, 0x00, 0x00, 1, 2, 3, 4};
    const std::uint8_t too_short[] = {0x00, 0x01, 0x00};
    const std::uint8_t unknown_enc[] = {0x00, 0x99, 0x00, 0x00, 1};

    auto p1 = ctx->make_owned_payload(dmw::ByteView(xcdr1_le, sizeof(xcdr1_le)));
    assert(p1.has_value() && p1.value().valid());
    assert(p1.value().representation() == dmw::DataRepresentation::Xcdr1);
    assert(p1.value().endianness() == dmw::CdrEndianness::Little);

    auto p2 = ctx->make_owned_payload(dmw::ByteView(xcdr1_be, sizeof(xcdr1_be)));
    assert(p2.has_value() && p2.value().representation() == dmw::DataRepresentation::Xcdr1 &&
           p2.value().endianness() == dmw::CdrEndianness::Big);

    auto p3 = ctx->make_owned_payload(dmw::ByteView(xcdr2_le, sizeof(xcdr2_le)));
    assert(p3.has_value() && p3.value().representation() == dmw::DataRepresentation::Xcdr2 &&
           p3.value().endianness() == dmw::CdrEndianness::Little);

    auto p4 = ctx->make_owned_payload(dmw::ByteView(xcdr2_be, sizeof(xcdr2_be)));
    assert(p4.has_value() && p4.value().representation() == dmw::DataRepresentation::Xcdr2 &&
           p4.value().endianness() == dmw::CdrEndianness::Big);

    auto bad_short = ctx->make_owned_payload(dmw::ByteView(too_short, sizeof(too_short)));
    assert(!bad_short.has_value() && bad_short.error().code() == dmw::ErrorCode::InvalidArgument);

    auto bad_enc = ctx->make_owned_payload(dmw::ByteView(unknown_enc, sizeof(unknown_enc)));
    assert(!bad_enc.has_value() && bad_enc.error().code() == dmw::ErrorCode::Unsupported);

    // Budget saturation and post-shutdown survival
    std::vector<std::uint8_t> big(100, 0);
    big[1] = 0x01;
    auto b1 = ctx->make_owned_payload(dmw::ByteView(big.data(), big.size()));
    assert(b1.has_value());
    auto b2 = ctx->make_owned_payload(dmw::ByteView(big.data(), big.size()));
    assert(!b2.has_value() && b2.error().code() == dmw::ErrorCode::ResourceExhausted);
    auto diag = ctx->extension_diagnostics();
    assert(diag.generic_payload_bytes_current >= 100);
    assert(diag.generic_payload_bytes_high_watermark >= 100);
    assert(diag.generic_payload_allocation_failures >= 1);

    dmw::OwnedPayload survivor = std::move(b1.value());
    assert(ctx->shutdown().has_value());
    ctx.reset();
    assert(survivor.valid() && survivor.bytes().size() == 100);
    std::cout << "  PASS\n";
}

void test_dynamic_value_codec_and_keys(std::uint32_t domain_id) {
    std::cout << "[2] Testing RuntimeType, DynamicValueBuilder, XCDR1/XCDR2 & Keys...\n";
    auto rich_schema = build_rich_schema(true);
    auto rich_mt = make_rich_message_type(rich_schema, true, "sha256:rich_v1");

    auto keyed_short = build_keyed_schema("DclKeyedShort", false);
    auto keyed_long = build_keyed_schema("DclKeyedLong", true);

    dmw::ContextOptions opts;
    opts.domain_id = domain_id;
    auto ctx = dmw::Context::create(opts).value();

    RichMessage msg_in{true, -42, 3.25, "hello_dcl", {10, 20, 30}, 7, -9};
    dmw::TopicIdentity tid{"/rich_topic", "DclRichMsg"};
    auto sample_res = ctx->serialize_message(rich_mt, tid, &msg_in);
    assert(sample_res.has_value());
    assert(sample_res.value().valid());
    assert(sample_res.value().provider_schema_digest().has_value());
    assert(*sample_res.value().provider_schema_digest() == "sha256:rich_v1");

    auto rt_res = ctx->resolve_runtime_type(rich_mt.identity(), dmw::WaitTimeout::poll());
    assert(rt_res.has_value());
    const dmw::RuntimeType rt = std::move(rt_res.value());
    assert(rt.identity().wire_type_name() == "DclRichMsg");

    auto idl = rt.schema(dmw::SchemaFormat::OmgIdl);
    assert(idl.has_value());
    assert(idl.value().text.find("struct DclRichMsg") != std::string::npos);
    assert(idl.value().text.find("label") != std::string::npos);
    auto ros2_schema = rt.schema(dmw::SchemaFormat::Ros2Msg);
    assert(!ros2_schema.has_value() && ros2_schema.error().code() == dmw::ErrorCode::Unsupported);

    auto members = rt.members();
    assert(members.has_value() && members.value().size() == 6);
    auto keys = rt.key_members();
    assert(keys.has_value() && keys.value().empty());

    // Decode serialized typed message into DynamicValue
    auto dv_res = dmw::decode(rt, sample_res.value());
    assert(dv_res.has_value());
    const dmw::DynamicValue& dv = dv_res.value();
    assert(dv.kind() == dmw::DynamicKind::Struct);
    assert(dv.member("flag").value().as_bool().value() == true);
    assert(dv.member("count").value().as_int64().value() == -42);
    assert(std::fabs(dv.member("score").value().as_double().value() - 3.25) < 1e-9);
    assert(dv.member("label").value().as_string().value() == "hello_dcl");
    auto samples_dv = dv.member("samples").value();
    assert(samples_dv.size().value() == 3);
    assert(samples_dv.element(0).value().as_uint64().value() == 10);
    assert(samples_dv.element(2).value().as_uint64().value() == 30);
    auto origin_dv = dv.member("origin").value();
    assert(origin_dv.member("x").value().as_int64().value() == 7);
    assert(origin_dv.member("y").value().as_int64().value() == -9);

    // Transactional DynamicValueBuilder + XCDR1 & XCDR2 round-trip
    auto builder = dmw::DynamicValueBuilder::create(rt).value();
    assert(builder.set_bool({MemberPathElement::member(0)}, false).has_value());
    assert(builder.set_int64({MemberPathElement::member(1)}, 12345).has_value());
    assert(builder.set_double({MemberPathElement::member(2)}, -9.5).has_value());
    assert(builder.set_string({MemberPathElement::member(3)}, "rebuilt").has_value());
    assert(builder.append_uint64({MemberPathElement::member(4)}, 100).has_value());
    assert(builder.append_uint64({MemberPathElement::member(4)}, 200).has_value());
    assert(builder.set_int64(
                      {MemberPathElement::member(5), MemberPathElement::member(0)}, 99)
               .has_value());
    assert(builder.set_int64(
                      {MemberPathElement::member(5), MemberPathElement::member(1)}, -88)
               .has_value());

    // Invalid mutations must NOT corrupt builder!
    auto bad_mut = builder.set_string({MemberPathElement::member(3)}, std::string(100, 'Z'));
    assert(!bad_mut.has_value());
    auto bad_field = builder.set_int64({MemberPathElement::member(999)}, 1);
    assert(!bad_field.has_value());

    auto built = builder.build();
    assert(built.has_value());
    {
        auto enc_sample = dmw::encode(tid, rt, built.value());
        assert(enc_sample.has_value());
        assert(enc_sample.value().valid());
        assert(enc_sample.value().payload().representation() == dmw::DataRepresentation::Xcdr1);
        auto dec = dmw::decode(rt, enc_sample.value());
        assert(dec.has_value());
        assert(dec.value().member("flag").value().as_bool().value() == false);
        assert(dec.value().member("count").value().as_int64().value() == 12345);
        assert(std::fabs(dec.value().member("score").value().as_double().value() + 9.5) < 1e-9);
        assert(dec.value().member("label").value().as_string().value() == "rebuilt");
        assert(dec.value().member("samples").value().element(1).value().as_uint64().value() == 200);
        assert(dec.value().member("origin").value().member("x").value().as_int64().value() == 99);
        assert(dec.value().member("origin").value().member("y").value().as_int64().value() == -88);

        // Also verify make_data_sample with OwnedPayload round-trip
        auto copied_payload =
            ctx->make_owned_payload(enc_sample.value().payload().bytes()).value();
        auto wrapped = dmw::make_data_sample(rt, tid, copied_payload);
        assert(wrapped.has_value());
        auto dec2 = dmw::decode(rt, wrapped.value());
        assert(dec2.has_value());
        assert(dec2.value().member("count").value().as_int64().value() == 12345);

        // Deserialize back into typed RichMessage
        RichMessage msg_out;
        assert(ctx->deserialize_message(rich_mt, enc_sample.value(), &msg_out).has_value());
        assert(msg_out.flag == false && msg_out.count == 12345 && msg_out.label == "rebuilt" &&
               msg_out.samples.size() == 2 && msg_out.samples[1] == 200 && msg_out.inner_x == 99 &&
               msg_out.inner_y == -88);
    }

    // Static typed CDR bridge with NameOnly MessageType + schema_digest
    auto nameonly_mt = make_rich_message_type(rich_schema, false, "sha256:nameonly_v1");
    assert(nameonly_mt.identity().level() == dmw::TypeIdentityLevel::NameOnly);
    auto bridge_sample = ctx->serialize_message(nameonly_mt, tid, &msg_in).value();
    assert(bridge_sample.provider_schema_digest().has_value() &&
           *bridge_sample.provider_schema_digest() == "sha256:nameonly_v1");
    auto bad_decode = dmw::decode(rt, bridge_sample);
    assert(!bad_decode.has_value() && bad_decode.error().code() == dmw::ErrorCode::TypeMismatch);
    RichMessage bridge_out;
    assert(ctx->deserialize_message(nameonly_mt, bridge_sample, &bridge_out).has_value());
    assert(bridge_out.count == -42 && bridge_out.label == "hello_dcl");
    assert(ctx->deserialize_message(
                  nameonly_mt, tid, bridge_sample.payload().bytes(), "sha256:nameonly_v1",
                  &bridge_out)
               .has_value());
    auto wrong_digest = ctx->deserialize_message(
        nameonly_mt, tid, bridge_sample.payload().bytes(), "sha256:wrong", &bridge_out);
    assert(!wrong_digest.has_value() &&
           wrong_digest.error().code() == dmw::ErrorCode::TypeMismatch);

    // Keyed extraction: <=16B direct KeyHash vs >16B MD5 KeyHash + keyed endpoint fail-closed
    auto ks_mt = dmw::fastdds::MessageTypeAdapter::create(
                     eprosima::fastdds::dds::TypeSupport(new KeyedDummyCodec(keyed_short)),
                     typeid(KeyedDummyCodec))
                     .value();
    auto kl_mt = dmw::fastdds::MessageTypeAdapter::create(
                     eprosima::fastdds::dds::TypeSupport(new KeyedDummyCodec(keyed_long)),
                     typeid(KeyedDummyCodec))
                     .value();
    auto ks_rt = ctx->resolve_runtime_type(ks_mt.identity(), dmw::WaitTimeout::poll()).value();
    auto kl_rt = ctx->resolve_runtime_type(kl_mt.identity(), dmw::WaitTimeout::poll()).value();
    assert(ks_rt.key_members().value().size() == 1);
    assert(kl_rt.key_members().value().size() == 2);

    auto ks_b = dmw::DynamicValueBuilder::create(ks_rt).value();
    assert(ks_b.set_int64({MemberPathElement::member(0)}, 0x11223344).has_value());
    assert(ks_b.set_int64({MemberPathElement::member(1)}, 999).has_value());
    auto ks_val = ks_b.build().value();
    auto ks_key_dv = dmw::extract_instance_key(ks_rt, ks_val).value();
    auto ks_samp = dmw::encode({"", "DclKeyedShort"}, ks_rt, ks_val);
    assert(!ks_samp.has_value());  // empty topic rejected
    auto ks_samp_ok = dmw::encode({"/kshort", "DclKeyedShort"}, ks_rt, ks_val).value();
    auto ks_key_s = dmw::extract_instance_key(ks_rt, ks_samp_ok).value();
    assert(ks_key_dv.key_hash() == ks_key_s.key_hash());
    assert(ks_key_dv.canonical_key_bytes().size() == ks_key_s.canonical_key_bytes().size());
    assert(ks_key_dv.canonical_key_bytes().size() <= 16);
    assert(ks_key_dv.key_hash().bytes[0] == 0x11 && ks_key_dv.key_hash().bytes[1] == 0x22 &&
           ks_key_dv.key_hash().bytes[2] == 0x33 && ks_key_dv.key_hash().bytes[3] == 0x44);

    auto kl_b = dmw::DynamicValueBuilder::create(kl_rt).value();
    assert(kl_b.set_int64({MemberPathElement::member(0)}, 7).has_value());
    assert(kl_b.set_string(
                   {MemberPathElement::member(1)},
                   "this_key_exceeds_sixteen_bytes_so_md5_is_used")
               .has_value());
    assert(kl_b.set_int64({MemberPathElement::member(2)}, 1).has_value());
    auto kl_val = kl_b.build().value();
    auto kl_key_dv = dmw::extract_instance_key(kl_rt, kl_val).value();
    auto kl_samp = dmw::encode({"/klong", "DclKeyedLong"}, kl_rt, kl_val).value();
    auto kl_key_s = dmw::extract_instance_key(kl_rt, kl_samp).value();
    assert(kl_key_dv.canonical_key_bytes().size() > 16);
    assert(kl_key_dv.key_hash() == kl_key_s.key_hash());

    auto node = ctx->create_node(dmw::NodeOptions{"key_gate_node", "/"}).value();
    auto kgp = node->create_generic_publisher(ks_rt, "/kshort", dmw::Qos{});
    assert(!kgp.has_value() && kgp.error().code() == dmw::ErrorCode::Unsupported);
    auto kgs = node->create_generic_subscriber(ks_rt, "/kshort", dmw::Qos{});
    assert(!kgs.has_value() && kgs.error().code() == dmw::ErrorCode::Unsupported);

    assert(ctx->shutdown().has_value());
    std::cout << "  PASS\n";
}

void test_resolution_tokens_and_interrupt(std::uint32_t domain_id) {
    std::cout << "[3] Testing TypeResolutionToken RC-07 & Interrupts...\n";
    dmw::ContextOptions opts;
    opts.domain_id = domain_id;
    opts.extension_resources.max_type_resolution_waiters = 2;
    auto ctx1 = dmw::Context::create(opts).value();
    auto ctx2 = dmw::Context::create(opts).value();

    auto nf = ctx1->resolve_topic_type("/nonexistent_topic", dmw::WaitTimeout::poll());
    assert(!nf.has_value() && nf.error().code() == dmw::ErrorCode::NotFound);

    auto t1 = ctx1->prepare_type_resolution();
    assert(t1.has_value() && t1.value().valid());
    auto t2 = ctx1->prepare_type_resolution();
    assert(t2.has_value() && t2.value().valid());
    auto t3 = ctx1->prepare_type_resolution();
    assert(!t3.has_value() && t3.error().code() == dmw::ErrorCode::ResourceExhausted);

    auto foreign = ctx2->interrupt_type_resolution(t1.value());
    assert(!foreign.has_value() && foreign.error().code() == dmw::ErrorCode::InvalidArgument);

    assert(ctx1->interrupt_type_resolution(t1.value()).has_value());
    auto t3_retry = ctx1->prepare_type_resolution();
    assert(t3_retry.has_value());

    auto rich_schema = build_rich_schema(true);
    auto rich_mt = make_rich_message_type(rich_schema, true);
    auto intr_res = ctx1->resolve_runtime_type(
        rich_mt.identity(), dmw::WaitTimeout::finite(std::chrono::milliseconds(50)).value(),
        t1.value());
    assert(!intr_res.has_value() && intr_res.error().code() == dmw::ErrorCode::Interrupted);

    auto ok_res = ctx1->resolve_runtime_type(
        rich_mt.identity(), dmw::WaitTimeout::poll(), t2.value());
    assert(ok_res.has_value());
    auto reuse_res = ctx1->resolve_runtime_type(
        rich_mt.identity(), dmw::WaitTimeout::poll(), t2.value());
    assert(!reuse_res.has_value() && reuse_res.error().code() == dmw::ErrorCode::InvalidState);

    assert(ctx1->shutdown().has_value());
    assert(ctx2->shutdown().has_value());
    std::cout << "  PASS\n";
}

void test_same_context_sharing(std::uint32_t domain_id) {
    std::cout << "[4] Testing same-Context typed + generic Topic sharing...\n";
    auto rich_schema = build_rich_schema(true);
    auto rich_mt = make_rich_message_type(rich_schema, true);

    dmw::ContextOptions opts;
    opts.domain_id = domain_id;
    auto ctx = dmw::Context::create(opts).value();
    auto node = ctx->create_node(dmw::NodeOptions{"share_node", "/"}).value();
    auto qos = dmw::Qos::keep_last(8).value();
    assert(qos.set_reliability(dmw::ReliabilityKind::Reliable).has_value());

    // Order A: Typed Publisher first, then GenericSubscriber on same Topic
    auto pub = node->create_publisher(rich_mt, "/shared_a", qos).value();
    auto rt = ctx->resolve_topic_type("/shared_a", dmw::WaitTimeout::poll()).value();
    auto gsub = node->create_generic_subscriber(rt, "/shared_a", qos).value();

    // Order B: GenericPublisher first, then Typed Subscriber on same Topic
    auto gpub = node->create_generic_publisher(rt, "/shared_b", qos).value();
    auto sub = node->create_subscriber(rich_mt, "/shared_b", qos).value();

    auto ws = ctx->create_wait_set().value();
    auto reg = ws->add(*gsub).value();
    assert(reg.kind() == dmw::WaitableKind::Subscriber);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pub->matched_subscriber_count().value() >= 1 &&
            gpub->matched_subscriber_count().value() >= 1) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    assert(pub->matched_subscriber_count().value() >= 1);
    assert(gpub->matched_subscriber_count().value() >= 1);

    RichMessage orig{true, 77, 1.5, "from_typed", {3, 6, 9}, 11, 22};
    assert(pub->write(&orig).has_value());

    auto wr = ws->wait(dmw::WaitTimeout::finite(std::chrono::seconds(5)).value()).value();
    assert(wr.status() == dmw::WaitStatus::Ready);
    bool found_reg = false;
    for (const auto& item : wr.ready()) {
        if (item.registration == reg && item.kind == dmw::WaitableKind::Subscriber &&
            (item.detail_mask & dmw::kWaitableReadyBit) != 0) {
            found_reg = true;
        }
    }
    assert(found_reg);

    dmw::SerializedSample sample;
    assert(gsub->read(sample).value() == true);
    assert(sample.valid() && sample.kind() == dmw::SampleKind::Data);
    auto dv = dmw::decode(rt, sample).value();
    assert(dv.member("count").value().as_int64().value() == 77);
    assert(dv.member("label").value().as_string().value() == "from_typed");

    auto b = dmw::DynamicValueBuilder::create(rt).value();
    assert(b.set_bool({MemberPathElement::member(0)}, false).has_value());
    assert(b.set_int64({MemberPathElement::member(1)}, 888).has_value());
    assert(b.set_double({MemberPathElement::member(2)}, 4.25).has_value());
    assert(b.set_string({MemberPathElement::member(3)}, "from_generic").has_value());
    assert(b.append_uint64({MemberPathElement::member(4)}, 42).has_value());
    assert(b.append_uint64({MemberPathElement::member(4)}, 84).has_value());
    assert(b.set_int64({MemberPathElement::member(5), MemberPathElement::member(0)}, -5).has_value());
    assert(b.set_int64({MemberPathElement::member(5), MemberPathElement::member(1)}, 15).has_value());
    auto out_sample = dmw::encode(gpub->topic_identity(), rt, b.build().value()).value();
    assert(gpub->write(out_sample).has_value());

    RichMessage received{};
    dmw::MessageInfo info{};
    bool got = false;
    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        auto taken = sub->read(&received, info);
        assert(taken.has_value());
        if (taken.value()) {
            got = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(got);
    assert(received.flag == false && received.count == 888 &&
           std::fabs(received.score - 4.25) < 1e-9 && received.label == "from_generic" &&
           received.samples.size() == 2 && received.samples[0] == 42 &&
           received.samples[1] == 84 && received.inner_x == -5 && received.inner_y == 15);

    auto diag = ctx->extension_diagnostics();
    assert(diag.generic_samples_taken >= 1);
    assert(diag.generic_samples_written >= 1);

    assert(ws->remove(reg).has_value());
    assert(ctx->shutdown().has_value());
    std::cout << "  PASS\n";
}

int run_remote_generic_peer(std::uint32_t domain_id) {
    dmw::ContextOptions opts;
    opts.domain_id = domain_id;
    auto ctx = dmw::Context::create(opts).value();

    auto ge = ctx->create_graph_event().value();
    auto ws = ctx->create_wait_set().value();
    auto greg = ws->add(*ge).value();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    bool discovered = false;
    while (std::chrono::steady_clock::now() < deadline) {
        auto snap = ctx->graph_snapshot().value();
        for (const auto& t : snap.topics) {
            if (t.topic_name == "/remote_req") {
                discovered = true;
                break;
            }
        }
        if (discovered) break;
        (void)ws->wait(dmw::WaitTimeout::finite(std::chrono::milliseconds(100)).value());
        dmw::GraphChangeInfo info{};
        (void)ge->take(info);
    }
    if (!discovered) {
        std::cerr << "remote_peer: timed out discovering /remote_req\n";
        return 2;
    }

    auto rt_res = ctx->resolve_topic_type(
        "/remote_req", dmw::WaitTimeout::finite(std::chrono::seconds(10)).value());
    if (!dmw::impl::NativeTypeRegistryCoordinator::instance().preventive_admission_available()) {
        if (!rt_res.has_value() && rt_res.error().code() == dmw::ErrorCode::Unsupported) {
            (void)ctx->shutdown();
            return 0;
        }
        std::cerr << "remote_peer: expected Unsupported on unpatched Fast DDS!\n";
        return 3;
    }

    if (!rt_res.has_value()) {
        std::cerr << "remote_peer: resolve_topic_type failed: " << rt_res.error().message() << "\n";
        return 4;
    }
    const auto rt = std::move(rt_res.value());
    auto idl = rt.schema(dmw::SchemaFormat::OmgIdl);
    if (!idl.has_value() || idl.value().text.find("DclRichMsg") == std::string::npos) {
        std::cerr << "remote_peer: invalid IDL schema\n";
        return 5;
    }

    auto node = ctx->create_node(dmw::NodeOptions{"remote_generic_peer", "/"}).value();
    auto qos = dmw::Qos::keep_last(8).value();
    assert(qos.set_reliability(dmw::ReliabilityKind::Reliable).has_value());
    auto gsub = node->create_generic_subscriber(rt, "/remote_req", qos).value();
    auto gpub = node->create_generic_publisher(rt, "/remote_rep", qos).value();
    auto sreg = ws->add(*gsub).value();

    dmw::SerializedSample req_sample;
    bool got_req = false;
    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        auto r = gsub->read(req_sample);
        if (r.has_value() && r.value()) {
            got_req = true;
            break;
        }
        (void)ws->wait(dmw::WaitTimeout::finite(std::chrono::milliseconds(100)).value());
    }
    if (!got_req) {
        std::cerr << "remote_peer: timed out waiting for /remote_req sample, gsub matched="
                  << gsub->matched_publisher_count().value()
                  << " gpub matched=" << gpub->matched_subscriber_count().value() << "\n";
        return 6;
    }

    auto dv = dmw::decode(rt, req_sample).value();
    if (dv.member("count").value().as_int64().value() != 2026 ||
        dv.member("label").value().as_string().value() != "hello_remote") {
        std::cerr << "remote_peer: unexpected decoded request values\n";
        return 7;
    }

    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        if (gpub->matched_subscriber_count().value() >= 1) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    auto b = dmw::DynamicValueBuilder::create(rt).value();
    assert(b.set_bool({MemberPathElement::member(0)}, true).has_value());
    assert(b.set_int64({MemberPathElement::member(1)}, 4052).has_value());
    assert(b.set_double({MemberPathElement::member(2)}, 9.75).has_value());
    assert(b.set_string({MemberPathElement::member(3)}, "echo_from_no_provider").has_value());
    assert(b.append_uint64({MemberPathElement::member(4)}, 7).has_value());
    assert(b.append_uint64({MemberPathElement::member(4)}, 8).has_value());
    assert(b.append_uint64({MemberPathElement::member(4)}, 9).has_value());
    assert(b.set_int64({MemberPathElement::member(5), MemberPathElement::member(0)}, 101).has_value());
    assert(b.set_int64({MemberPathElement::member(5), MemberPathElement::member(1)}, 202).has_value());

    auto rep_sample = dmw::encode(gpub->topic_identity(), rt, b.build().value()).value();
    assert(gpub->write(rep_sample).has_value());
    (void)gpub->wait_for_all_acked(dmw::WaitTimeout::finite(std::chrono::seconds(5)).value());

    assert(ws->remove(sreg).has_value());
    assert(ws->remove(greg).has_value());
    assert(ctx->shutdown().has_value());
    return 0;
}

void test_cross_process_remote_typelookup(const char* self_exe, std::uint32_t domain_id) {
    std::cout << "[5] Testing cross-process NO-PROVIDER remote TypeLookup & E2E...\n";
    auto rich_schema = build_rich_schema(true);
    auto rich_mt = make_rich_message_type(rich_schema, true);

    dmw::ContextOptions opts;
    opts.domain_id = domain_id;
    auto ctx = dmw::Context::create(opts).value();
    auto node = ctx->create_node(dmw::NodeOptions{"typed_host_node", "/"}).value();
    auto qos = dmw::Qos::keep_last(8).value();
    assert(qos.set_reliability(dmw::ReliabilityKind::Reliable).has_value());
    auto pub = node->create_publisher(rich_mt, "/remote_req", qos).value();
    auto sub = node->create_subscriber(rich_mt, "/remote_rep", qos).value();

    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        std::string dom = std::to_string(domain_id);
        execl(self_exe, self_exe, "remote_peer", dom.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }

    const bool has_gnr =
        dmw::impl::NativeTypeRegistryCoordinator::instance().preventive_admission_available();
    if (has_gnr) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
            if (pub->matched_subscriber_count().value() >= 1) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        assert(pub->matched_subscriber_count().value() >= 1);

        RichMessage req{false, 2026, 2.5, "hello_remote", {1, 2}, 3, 4};
        assert(pub->write(&req).has_value());

        RichMessage rep{};
        dmw::MessageInfo info{};
        bool got_rep = false;
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
            auto r = sub->read(&rep, info);
            assert(r.has_value());
            if (r.value()) {
                got_rep = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        assert(got_rep);
        assert(rep.flag == true && rep.count == 4052 && std::fabs(rep.score - 9.75) < 1e-9 &&
               rep.label == "echo_from_no_provider" && rep.samples.size() == 3 &&
               rep.samples[2] == 9 && rep.inner_x == 101 && rep.inner_y == 202);
    }

    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(ctx->shutdown().has_value());
    std::cout << "  PASS (" << (has_gnr ? "controlled G-NR TypeLookup" : "unpatched fail-closed")
              << ")\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "remote_peer") == 0) {
        return run_remote_generic_peer(static_cast<std::uint32_t>(std::stoul(argv[2])));
    }

    const std::uint32_t base_domain = 140U + (static_cast<std::uint32_t>(getpid()) % 40U);
    test_policy_and_owned_payload(base_domain);
    test_dynamic_value_codec_and_keys(base_domain + 1U);
    test_resolution_tokens_and_interrupt(base_domain + 2U);
    test_same_context_sharing(base_domain + 3U);
    test_cross_process_remote_typelookup(argv[0], base_domain + 4U);
    std::cout << "ALL S2-11 GENERIC RUNTIME TESTS PASSED\n";
    return 0;
}
