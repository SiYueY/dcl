#include <dclcpp/dclcpp.hpp>
#include "rosidl_test_provider.hpp"

#include <dmw/dynamic_value.hpp>
#include <dmw/generic_conversion.hpp>

#include <fastrtps/types/DynamicTypeBuilder.h>
#include <fastrtps/types/DynamicTypeBuilderFactory.h>
#include <fastrtps/types/TypeObjectFactory.h>
#include <openssl/evp.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {

namespace xt = eprosima::fastrtps::types;

struct ExtDemoMsg {
    std::int32_t count{0};
    std::string text;
};

struct RegisteredExtSchema {
    xt::TypeIdentifier cid;
    xt::TypeObject cobj;
    xt::TypeInformation info;
};

xt::TypeIdentifier compute_object_id(const xt::TypeObject& obj) {
    std::vector<char> raw(65536);
    eprosima::fastcdr::FastBuffer buf(raw.data(), raw.size());
    eprosima::fastcdr::Cdr cdr(
        buf, eprosima::fastcdr::Cdr::LITTLE_ENDIANNESS, dclcpp_test::kRosCdrVersion);
#if FASTCDR_VERSION_MAJOR >= 2
    eprosima::fastcdr::serialize(cdr, obj);
#else
    obj.serialize(cdr);
#endif
    const std::size_t n = dclcpp_test::cdr_length(cdr);
    std::uint8_t digest[16]{};
    unsigned int len = 0;
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    assert(md != nullptr);
    assert(EVP_DigestInit_ex(md, EVP_md5(), nullptr) == 1);
    assert(EVP_DigestUpdate(md, raw.data(), n) == 1);
    assert(EVP_DigestFinal_ex(md, digest, &len) == 1 && len == 16);
    EVP_MD_CTX_free(md);

    xt::TypeIdentifier id;
    xt::EquivalenceHash h{};
    std::memcpy(h, digest, sizeof(h));
    id.equivalence_hash(h);
    id._d(obj._d());
    return id;
}

RegisteredExtSchema register_ext_demo_schema() {
    auto* factory = xt::DynamicTypeBuilderFactory::get_instance();
    auto* tof = xt::TypeObjectFactory::get_instance();
    auto* str_b = factory->create_string_builder(64);
    assert(str_b != nullptr);
    auto str_dt = str_b->build();
    assert(str_dt != nullptr);

    auto* sb = factory->create_struct_builder();
    assert(sb != nullptr);
    assert(sb->set_name("DclcppExtDemoMsg") == xt::ReturnCode_t::RETCODE_OK);
    assert(sb->add_member(0, "count", factory->create_int32_type()) == xt::ReturnCode_t::RETCODE_OK);
    assert(sb->add_member(1, "text", str_dt) == xt::ReturnCode_t::RETCODE_OK);
    auto dt = sb->build();
    assert(dt != nullptr);

    xt::TypeObject cobj;
    factory->build_type_object(dt, cobj, true);
    xt::TypeIdentifier cid = compute_object_id(cobj);
    tof->add_type_object("DclcppExtDemoMsg", &cid, &cobj);

    xt::TypeObject mobj;
    factory->build_type_object(dt, mobj, false);
    xt::TypeIdentifier mid = compute_object_id(mobj);
    tof->add_type_object("DclcppExtDemoMsg", &mid, &mobj);

    RegisteredExtSchema out;
    out.cid = cid;
    out.cobj = cobj;
    out.info.complete().typeid_with_size().type_id(cid);
    out.info.minimal().typeid_with_size().type_id(mid);
    return out;
}

class ExtDemoPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    ExtDemoPubSubType() {
        m_typeSize = 512U;
        m_isGetKeyDefined = false;
        setName("DclcppExtDemoMsg");
        auto_fill_type_object(false);
        auto_fill_type_information(false);
        auto schema = register_ext_demo_schema();
        type_identifier(eprosima::fastdds::dds::TypeIdV1(schema.cid));
        type_object(eprosima::fastdds::dds::TypeObjectV1(schema.cobj));
        type_information(eprosima::fastdds::dds::xtypes::TypeInformation(schema.info));
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* p) override {
        const auto& m = *static_cast<const ExtDemoMsg*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, dclcpp_test::kRosCdrVersion);
        cdr.serialize_encapsulation();
        cdr << m.count << m.text;
        p->length = dclcpp_test::cdr_length(cdr);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* p, void* data) override {
        auto& m = *static_cast<ExtDemoMsg*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->length);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, dclcpp_test::kRosCdrVersion);
        cdr.read_encapsulation();
        cdr >> m.count >> m.text;
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        const auto& m = *static_cast<const ExtDemoMsg*>(data);
        const auto sz = static_cast<std::uint32_t>(16U + m.text.size() + 1U);
        return [sz]() { return sz; };
    }
    void* createData() override { return new ExtDemoMsg(); }
    void deleteData(void* d) override { delete static_cast<ExtDemoMsg*>(d); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

}  // namespace

namespace dclcpp {
template <>
struct MessageTypeSupport<ExtDemoMsg> {
    static Result<dmw::MessageType> type() {
        return dmw::fastdds::create_message_type<ExtDemoPubSubType, ExtDemoMsg>();
    }
    static Result<std::size_t> measure(const ExtDemoMsg& m) {
        return Result<std::size_t>::success(16U + m.text.size() + 1U);
    }
};
}  // namespace dclcpp

namespace {

void test_cdr_bridge_and_schema_digest() {
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = 181;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));

    dmw::TopicIdentity topic{};
    topic.topic_name = "/cdr_bridge_topic";
    topic.wire_type_name = "std_msgs::msg::dds_::String_";

    std_msgs::msg::String in{};
    in.data = "public_cdr_roundtrip";

    auto sample = dclcpp::value_or_throw(dclcpp::serialize_message(*ctx, topic, in));
    assert(sample.payload().size() > 0);

    // 2-arg deserialize_message
    auto out1 = dclcpp::value_or_throw(dclcpp::deserialize_message<std_msgs::msg::String>(*ctx, sample));
    assert(out1->data == "public_cdr_roundtrip");

    // 4-arg deserialize_message with matching schema_digest succeeds.
    auto out2 = dclcpp::value_or_throw(dclcpp::deserialize_message<std_msgs::msg::String>(
        *ctx, topic, sample.payload().bytes(), "sha256:std_msgs_msg_String_v1"));
    assert(out2->data == "public_cdr_roundtrip");

    // 4-arg deserialize_message with mismatched schema_digest must be rejected!
    auto bad = dclcpp::deserialize_message<std_msgs::msg::String>(
        *ctx, topic, sample.payload().bytes(), "sha256:WRONG_DIGEST");
    assert(!bad);

    // OwnedPayload & diagnostics & interface registry.
    const std::vector<std::uint8_t> raw = {0x00, 0x01, 0x02, 0x03};
    auto owned = dclcpp::value_or_throw(ctx->make_owned_payload(dmw::ByteView{raw.data(), raw.size()}));
    assert(owned.size() == 4U);
    assert(owned.bytes().data()[2] == 0x02);
    auto diag = ctx->extension_diagnostics();
    assert(diag.metric_series_count == 0);

    auto ifaces = dclcpp::value_or_throw(dclcpp::list_interfaces());
    (void)ifaces;
    auto missing = dclcpp::describe_interface("nonexistent/msg/Missing");
    assert(!missing && missing.error().code() == dclcpp::ErrorCode::NotFound);

    dclcpp::value_or_throw(ctx->shutdown());
}

void test_runtime_type_archive_cold_restore_and_generic_pubsub() {
    // 1. Producer registers ExtDemoMsg, resolves RuntimeType via Context::resolve_runtime_type,
    //    and exports Format 1.0 TypeArchive.
    dclcpp::ContextOptions prod_opts;
    prod_opts.runtime.domain_id = 182;
    prod_opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
    auto prod_ctx = dclcpp::value_or_throw(dclcpp::Context::create(prod_opts));
    auto prod_node = dclcpp::value_or_throw(prod_ctx->create_node("ext_producer"));
    auto prod_pub = dclcpp::value_or_throw(
        prod_node->create_publisher<ExtDemoMsg>("/dclcpp_ext_topic", dclcpp::Qos::ros2_default()));

    // Negative check on resolve_topic_type for undiscovered topic.
    auto missing_topic = prod_ctx->resolve_topic_type("/no_such_topic", dclcpp::WaitTimeout::poll());
    assert(!missing_topic);

    auto rt = dclcpp::value_or_throw(prod_ctx->resolve_runtime_type(
        prod_pub->message_type().identity(), dclcpp::WaitTimeout::poll()));
    assert(rt.identity().wire_type_name() == "DclcppExtDemoMsg");

    auto archive = dclcpp::value_or_throw(rt.export_archive());
    assert(archive.valid());
    auto encoded_archive = dclcpp::value_or_throw(dmw::encode_type_archive(archive));
    assert(!encoded_archive.empty());

    // Shut down producer so restore is 100% cold!
    dclcpp::value_or_throw(prod_ctx->shutdown());

    // 3. Cold Context decodes & imports TypeArchive, runs GenericPublisher -> GenericSubscription!
    dclcpp::ContextOptions cold_opts;
    cold_opts.runtime.domain_id = 183;
    cold_opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
    auto cold_ctx = dclcpp::value_or_throw(dclcpp::Context::create(cold_opts));
    auto decoded_archive = dclcpp::value_or_throw(dmw::decode_type_archive(
        dmw::ByteView{encoded_archive.data(), encoded_archive.size()},
        cold_opts.runtime.extension_resources));
    auto cold_rt = dclcpp::value_or_throw(cold_ctx->import_type_archive(decoded_archive));
    assert(cold_rt.identity().wire_type_name() == "DclcppExtDemoMsg");

    auto cold_node = dclcpp::value_or_throw(cold_ctx->create_node("cold_generic_node"));
    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(cold_ctx));
    dclcpp::value_or_throw(exec->add_node(cold_node));

    auto qos = dclcpp::Qos::ros2_default();
    dclcpp::value_or_throw(qos.set_durability(dmw::DurabilityKind::TransientLocal));

    auto gpub = dclcpp::value_or_throw(
        cold_node->create_generic_publisher("/cold_generic_topic", cold_rt, qos));
    assert(static_cast<bool>(gpub->actual_qos()));

    std::shared_ptr<const dclcpp::SerializedSample> received;
    auto gsub = dclcpp::value_or_throw(cold_node->create_generic_subscription(
        "/cold_generic_topic", cold_rt, qos,
        [&received](std::shared_ptr<const dclcpp::SerializedSample> s) { received = std::move(s); }));
    assert(static_cast<bool>(gsub->actual_qos()));

    // Encode a DynamicValue via public DynamicValueBuilder + dmw::encode and publish raw SerializedSample.
    auto builder = dclcpp::value_or_throw(dmw::DynamicValueBuilder::create(cold_rt));
    dclcpp::value_or_throw(builder.set_int64({dmw::MemberPathElement::member(0)}, 2026));
    dclcpp::value_or_throw(builder.set_string({dmw::MemberPathElement::member(1)}, "cold_restored_ok"));
    auto dv = dclcpp::value_or_throw(builder.build());

    dmw::TopicIdentity tid{};
    tid.topic_name = "/cold_generic_topic";
    tid.wire_type_name = std::string(cold_rt.identity().wire_type_name());
    auto encoded = dclcpp::value_or_throw(dmw::encode(tid, cold_rt, dv));

    const auto deadline = std::chrono::steady_clock::now() + 3000ms;
    while (!received && std::chrono::steady_clock::now() < deadline) {
        dclcpp::value_or_throw(gpub->publish(encoded));
        (void)exec->spin_once(dclcpp::WaitTimeout::finite(50ms).value());
    }
    assert(received != nullptr);
    assert(received->payload().size() == encoded.payload().size());

    // Explicit decode only (never implicit in callback).
    auto decoded = dclcpp::value_or_throw(dmw::decode(cold_rt, *received));
    assert(decoded.member("count").value().as_int64().value() == 2026);
    assert(decoded.member("text").value().as_string().value() == "cold_restored_ok");

    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(cold_ctx->shutdown());
}

void test_observability_facade() {
    dmw::Gid dummy_gid{};
    dummy_gid.data[0] = 1;
    dummy_gid.data[15] = 2;

    // 1. Default (disabled) observability: metric_targets is empty, query_statistics reports Disabled/Unsupported.
    {
        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = 184;
        opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
        auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
        auto targets = dclcpp::value_or_throw(ctx->metric_targets(dmw::MetricKind::DataCount));
        assert(targets.empty());
        dmw::MetricQuery q{};
        q.kind = dmw::MetricKind::DataCount;
        q.target = dmw::MetricTarget::writer(dummy_gid).value();
        auto snap = dclcpp::value_or_throw(ctx->query_statistics(q));
        assert(snap.availability == dmw::MetricAvailability::NotEnabled ||
               snap.availability == dmw::MetricAvailability::Unsupported);
        dclcpp::value_or_throw(ctx->shutdown());
    }

    // 2. Enabled observability: works live on Jazzy (FASTDDS_STATISTICS), reports Unsupported on Humble!
    {
        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = 185;
        opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
        opts.runtime.observability.collect_native_statistics = true;
        opts.runtime.observability.publish_local_statistics = true;
        opts.runtime.observability.metrics = dmw::MetricKindMask::all();

        auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
        auto node = dclcpp::value_or_throw(ctx->create_node("obs_node"));
        auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
        dclcpp::value_or_throw(exec->add_node(node));

        auto pub = dclcpp::value_or_throw(
            node->create_publisher<std_msgs::msg::String>("/obs_topic", dclcpp::Qos::ros2_default()));
        auto sub = dclcpp::value_or_throw(node->create_subscription<std_msgs::msg::String>(
            "/obs_topic", dclcpp::Qos::ros2_default(), [](const std_msgs::msg::String&) {}));

        std_msgs::msg::String m{};
        m.data = "stats_ping";
        for (int i = 0; i < 5; ++i) {
            dclcpp::value_or_throw(pub->publish(m));
            (void)exec->spin_once(dclcpp::WaitTimeout::finite(20ms).value());
        }

        auto targets = dclcpp::value_or_throw(ctx->metric_targets(dmw::MetricKind::DataCount));
        dmw::MetricQuery q{};
        q.kind = dmw::MetricKind::DataCount;
        q.target = targets.empty() ? dmw::MetricTarget::writer(dummy_gid).value() : targets.front();
        auto snap = dclcpp::value_or_throw(ctx->query_statistics(q));
        assert(snap.availability == dmw::MetricAvailability::Unsupported ||
               snap.availability == dmw::MetricAvailability::Available ||
               snap.availability == dmw::MetricAvailability::InsufficientData ||
               snap.availability == dmw::MetricAvailability::Stale);
        std::cout << "  observability: targets=" << targets.size()
                  << " availability=" << static_cast<int>(snap.availability) << "\n";
        dclcpp::value_or_throw(exec->shutdown());
        dclcpp::value_or_throw(ctx->shutdown());
    }
}

}  // namespace

int main() {
    test_cdr_bridge_and_schema_digest();
    test_runtime_type_archive_cold_restore_and_generic_pubsub();
    test_observability_facade();
    std::cout << "dclcpp_extensions_test PASSED\n";
    return 0;
}
