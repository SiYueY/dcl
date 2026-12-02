#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include <fastrtps/types/DynamicTypeBuilder.h>
#include <fastrtps/types/DynamicTypeBuilderFactory.h>
#include <fastrtps/types/TypeObjectFactory.h>

#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "dmw/node.hpp"
#include "dmw/publisher.hpp"
#include "dmw/qos.hpp"
#include "dmw/subscriber.hpp"
#include "impl/native_type_registry_coordinator.hpp"

namespace {

struct BuiltType {
    std::string name;
    eprosima::fastrtps::types::TypeIdentifier id;
    eprosima::fastrtps::types::TypeObject obj;
};

BuiltType make_struct_type(const std::string& name, const std::string& field_name, int kind) {
    // Build a single template once via DynamicTypeBuilderFactory, then derive
    // independent (name, TypeIdentifier, TypeObject) values in memory without
    // pre-mutating TypeObjectFactory before explicit admission tests.
    static const BuiltType tmpl = []() {
        auto* factory = eprosima::fastrtps::types::DynamicTypeBuilderFactory::get_instance();
        auto* builder = factory->create_struct_builder();
        assert(builder != nullptr);
        assert(
            builder->set_name("DclGnrTemplate") ==
            eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK);
        assert(
            builder->add_member(0, "v", factory->create_int32_type()) ==
            eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK);
        auto dyn_type = builder->build();
        assert(dyn_type != nullptr);
        BuiltType base;
        base.name = "DclGnrTemplate";
        factory->build_type_object(dyn_type, base.obj, true);
        factory->build_type_identifier(dyn_type, base.id, true);
        assert(base.id._d() == eprosima::fastrtps::types::EK_COMPLETE);
        assert(
            factory->delete_builder(builder) ==
            eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK);
        return base;
    }();

    BuiltType out = tmpl;
    out.name = name;
    out.obj.complete().struct_type().header().detail().type_name(name);
    if (!out.obj.complete().struct_type().member_seq().empty()) {
        out.obj.complete().struct_type().member_seq()[0].detail().name(field_name);
    }
    // Derive a unique deterministic 14-byte equivalence hash from (name, field_name, kind).
    auto hash = out.id.equivalence_hash();
    std::uint64_t h1 = 14695981039346656037ULL ^ static_cast<std::uint64_t>(kind);
    std::uint64_t h2 = 1099511628211ULL ^ (static_cast<std::uint64_t>(kind) * 2654435761ULL);
    for (unsigned char c : name) {
        h1 = (h1 ^ c) * 1099511628211ULL;
        h2 = (h2 ^ (c + 31U)) * 1099511628211ULL;
    }
    for (unsigned char c : field_name) {
        h1 = (h1 ^ c) * 1099511628211ULL;
        h2 = (h2 ^ (c + 17U)) * 1099511628211ULL;
    }
    for (std::size_t i = 0; i < 8; ++i) {
        hash[i] = static_cast<eprosima::fastrtps::rtps::octet>((h1 >> (i * 8)) & 0xFFU);
    }
    for (std::size_t i = 0; i < 6; ++i) {
        hash[8 + i] = static_cast<eprosima::fastrtps::rtps::octet>((h2 >> (i * 8)) & 0xFFU);
    }
    out.id.equivalence_hash(hash);
    return out;
}

class DiscoveryProbeCodec final : public eprosima::fastdds::dds::TopicDataType {
public:
    explicit DiscoveryProbeCodec(const BuiltType& schema) {
        setName(schema.name.c_str());
        m_typeSize = 8;
        m_isGetKeyDefined = false;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
        type_identifier(eprosima::fastdds::dds::TypeIdV1(schema.id));
        type_object(eprosima::fastdds::dds::TypeObjectV1(schema.obj));
        eprosima::fastrtps::types::TypeInformation info;
        info.complete().typeid_with_size().type_id(schema.id);
        type_information(eprosima::fastdds::dds::xtypes::TypeInformation(info));
    }

    bool serialize(void* source, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        const unsigned char header[4]{0, 1, 0, 0};
        std::memcpy(payload->data, header, 4);
        std::memcpy(payload->data + 4, source, 4);
        payload->length = 8;
        return true;
    }

    bool deserialize(
        eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* target) override {
        if (payload->length != 8) return false;
        std::memcpy(target, payload->data + 4, 4);
        return true;
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return [] { return 8U; };
    }
    void* createData() override { return new int(0); }
    void deleteData(void* data) override { delete static_cast<int*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
    bool is_bounded() const override { return true; }
};

void verify_fail_closed() {
    auto& coord = dmw::impl::NativeTypeRegistryCoordinator::instance();
    assert(!coord.preventive_admission_available());
    assert(!coord.remote_discovery_enabled());

    auto t = make_struct_type("DclFailClosedType", "v", 0);
    auto s = coord.stats();
    assert(!s && s.error().code() == dmw::ErrorCode::Unsupported);
    auto cfg = coord.configure_budget(10, 1024, 10, 10);
    assert(!cfg && cfg.error().code() == dmw::ErrorCode::Unsupported);
    auto id_res = coord.admit_identifier(t.name, t.id);
    assert(!id_res && id_res.error().code() == dmw::ErrorCode::Unsupported);
    auto obj_res = coord.admit_object(t.name, t.id, t.obj);
    assert(!obj_res && obj_res.error().code() == dmw::ErrorCode::Unsupported);
    auto alias_res = coord.admit_alias("DclFailClosedAlias", t.name);
    assert(!alias_res && alias_res.error().code() == dmw::ErrorCode::Unsupported);
    auto rem_res = coord.set_remote_discovery_enabled(true);
    assert(!rem_res && rem_res.error().code() == dmw::ErrorCode::Unsupported);
    std::cout << "[PASS] native_type_registry fail-closed checks\n";
}

void verify_discovery_isolation() {
    auto& coord = dmw::impl::NativeTypeRegistryCoordinator::instance();
    // Build a real, hash-consistent Fast DDS TypeObject/TypeIdentifier before taking
    // the pre-discovery snapshot so we measure only DDS discovery mutations.
    BuiltType probe;
    {
        auto* factory = eprosima::fastrtps::types::DynamicTypeBuilderFactory::get_instance();
        auto* builder = factory->create_struct_builder();
        assert(builder != nullptr);
        assert(
            builder->set_name("DclGnrDiscoveryProbe") ==
            eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK);
        assert(
            builder->add_member(0, "payload", factory->create_int32_type()) ==
            eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK);
        auto dyn_type = builder->build();
        assert(dyn_type != nullptr);
        probe.name = "DclGnrDiscoveryProbe";
        factory->build_type_object(dyn_type, probe.obj, true);
        factory->build_type_identifier(dyn_type, probe.id, true);
        assert(
            factory->delete_builder(builder) ==
            eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK);
    }

    const auto before = coord.stats();
    assert(before);

    auto msg_type = dmw::fastdds::MessageTypeAdapter::create(
        eprosima::fastdds::dds::TypeSupport(new DiscoveryProbeCodec(probe)),
        typeid(DiscoveryProbeCodec),
        &dmw::fastdds::detail::transactional_receive_commit<int>);
    assert(msg_type);

    dmw::ContextOptions opts;
    opts.domain_id = 171;
    auto ctx_a = dmw::Context::create(opts);
    auto ctx_b = dmw::Context::create(opts);
    assert(ctx_a && ctx_b);

    dmw::NodeOptions node_a_opts;
    node_a_opts.node_name = "gnr_pub";
    dmw::NodeOptions node_b_opts;
    node_b_opts.node_name = "gnr_sub";
    auto node_a = ctx_a.value()->create_node(node_a_opts);
    auto node_b = ctx_b.value()->create_node(node_b_opts);
    assert(node_a && node_b);

    auto qos = dmw::Qos::ros2_default();
    qos.set_durability(dmw::DurabilityKind::TransientLocal);
    auto pub = node_a.value()->create_publisher(msg_type.value(), "/gnr/probe", qos);
    auto sub = node_b.value()->create_subscriber(msg_type.value(), "/gnr/probe", qos);
    assert(pub && sub);

    int sent = 42;
    assert(pub.value()->write(&sent));

    int received = 0;
    dmw::MessageInfo info;
    bool got = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        auto take = sub.value()->read(&received, info);
        if (take && take.value()) {
            got = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(got && received == 42);

    sub.value().reset();
    pub.value().reset();
    node_b.value().reset();
    node_a.value().reset();
    ctx_b.value().reset();
    ctx_a.value().reset();

    const auto after = coord.stats();
    assert(after);
    assert(after.value().live_identifiers == before.value().live_identifiers);
    assert(after.value().live_objects == before.value().live_objects);
    assert(after.value().live_aliases == before.value().live_aliases);
    assert(after.value().live_bytes == before.value().live_bytes);
    std::cout << "[PASS] normal DDS discovery does not mutate process-global TypeObjectFactory\n";
}

void verify_controlled_admission() {
    auto& coord = dmw::impl::NativeTypeRegistryCoordinator::instance();
    assert(coord.preventive_admission_available());
    assert(!coord.remote_discovery_enabled());

    const auto init = coord.stats();
    assert(init);
    assert(init.value().max_objects == 16384);
    assert(init.value().max_bytes == 128ULL * 1024ULL * 1024ULL);
    assert(init.value().max_identifiers == 65536);
    assert(init.value().max_aliases == 65536);

    auto bad_cfg = coord.configure_budget(0, 1024, 10, 10);
    assert(!bad_cfg && bad_cfg.error().code() == dmw::ErrorCode::InvalidArgument);

    verify_discovery_isolation();

    // 1. Admission & duplicate idempotency.
    const auto type_a = make_struct_type("DclGnrTypeA", "field_a", 0);
    const auto type_b = make_struct_type("DclGnrTypeB", "field_b", 1);
    const auto type_c = make_struct_type("DclGnrTypeC", "field_c", 2);

    const auto s0 = coord.stats().value();
    assert(coord.admit_object(type_a.name, type_a.id, type_a.obj));
    const auto s1 = coord.stats().value();
    assert(s1.live_identifiers == s0.live_identifiers + 1);
    assert(s1.live_objects == s0.live_objects + 1);
    assert(s1.live_bytes > s0.live_bytes);

    // Repeat identical object & identifier -> idempotent, 0 extra charge.
    assert(coord.admit_object(type_a.name, type_a.id, type_a.obj));
    assert(coord.admit_identifier(type_a.name, type_a.id));
    const auto s1_dup = coord.stats().value();
    assert(s1_dup.live_identifiers == s1.live_identifiers);
    assert(s1_dup.live_objects == s1.live_objects);
    assert(s1_dup.live_bytes == s1.live_bytes);

    // Alias admission + duplicate idempotency.
    assert(coord.admit_alias("DclGnrAliasA", type_a.name));
    const auto s1_alias = coord.stats().value();
    assert(s1_alias.live_aliases == s1.live_aliases + 1);
    assert(coord.admit_alias("DclGnrAliasA", type_a.name));
    assert(coord.stats().value().live_aliases == s1_alias.live_aliases);

    // 2. Conflict rejection BEFORE mutation.
    auto* factory = eprosima::fastrtps::types::TypeObjectFactory::get_instance();
    const auto c0 = coord.stats().value();
    auto id_conflict = coord.admit_identifier(type_a.name, type_b.id);
    assert(!id_conflict && id_conflict.error().code() == dmw::ErrorCode::InvalidState);
    auto obj_conflict = coord.admit_object(type_a.name, type_a.id, type_b.obj);
    assert(!obj_conflict && obj_conflict.error().code() == dmw::ErrorCode::InvalidState);
    auto alias_conflict = coord.admit_alias("DclGnrAliasA", type_b.name);
    assert(!alias_conflict && alias_conflict.error().code() == dmw::ErrorCode::InvalidState);
    const auto c1 = coord.stats().value();
    assert(c1.rejected_conflict == c0.rejected_conflict + 3);
    assert(c1.live_identifiers == c0.live_identifiers);
    assert(c1.live_objects == c0.live_objects);
    assert(c1.live_aliases == c0.live_aliases);
    assert(c1.live_bytes == c0.live_bytes);
    const auto* stored_id = factory->get_type_identifier(type_a.name, true);
    assert(stored_id != nullptr && *stored_id == type_a.id);
    const auto* stored_obj = factory->get_type_object(&type_a.id);
    assert(stored_obj != nullptr && *stored_obj == type_a.obj);

    // 3. Hard count budget enforcement BEFORE mutation (zero partial mutation).
    assert(coord.configure_budget(
        c1.live_objects + 1, c1.live_bytes + (1024ULL * 1024ULL), c1.live_identifiers + 1,
        c1.live_aliases + 1));
    assert(coord.admit_object(type_b.name, type_b.id, type_b.obj));
    const auto b1 = coord.stats().value();
    assert(b1.live_objects == c1.live_objects + 1);
    assert(b1.live_identifiers == c1.live_identifiers + 1);

    auto over_count = coord.admit_object(type_c.name, type_c.id, type_c.obj);
    assert(!over_count && over_count.error().code() == dmw::ErrorCode::ResourceExhausted);
    const auto b2 = coord.stats().value();
    assert(b2.rejected_budget == b1.rejected_budget + 1);
    assert(b2.live_identifiers == b1.live_identifiers);
    assert(b2.live_objects == b1.live_objects);
    assert(b2.live_bytes == b1.live_bytes);
    assert(factory->get_type_identifier(type_c.name, true) == nullptr);
    assert(factory->get_type_object(&type_c.id) == nullptr);

    // Direct TypeObjectFactory ingress must also fail closed when over budget.
    factory->add_type_object(type_c.name, &type_c.id, &type_c.obj);
    assert(factory->get_type_identifier(type_c.name, true) == nullptr);
    assert(factory->get_type_object(&type_c.id) == nullptr);
    assert(coord.stats().value().live_objects == b1.live_objects);

    // 4. Hard byte budget enforcement BEFORE mutation.
    assert(coord.configure_budget(
        b1.live_objects + 100, b1.live_bytes + 1, b1.live_identifiers + 100,
        b1.live_aliases + 100));
    auto over_bytes = coord.admit_object(type_c.name, type_c.id, type_c.obj);
    assert(!over_bytes && over_bytes.error().code() == dmw::ErrorCode::ResourceExhausted);
    const auto b3 = coord.stats().value();
    assert(b3.live_identifiers == b1.live_identifiers);
    assert(b3.live_objects == b1.live_objects);
    assert(b3.live_bytes == b1.live_bytes);
    assert(factory->get_type_identifier(type_c.name, true) == nullptr);
    assert(factory->get_type_object(&type_c.id) == nullptr);

    // 5. Multi-thread concurrent admission under strict cap (TSan verified).
    constexpr std::size_t kPoolSize = 40;
    constexpr std::uint64_t kCapDelta = 16;
    std::vector<BuiltType> pool;
    pool.reserve(kPoolSize);
    for (std::size_t i = 0; i < kPoolSize; ++i) {
        pool.push_back(make_struct_type(
            "DclGnrConcurrent_" + std::to_string(i), "m_" + std::to_string(i),
            static_cast<int>(i)));
    }

    const auto pre_mt = coord.stats().value();
    assert(coord.configure_budget(
        pre_mt.live_objects + kCapDelta, pre_mt.live_bytes + (4ULL * 1024ULL * 1024ULL),
        pre_mt.live_identifiers + kCapDelta, pre_mt.live_aliases + kCapDelta));

    std::atomic<int> start_flag{0};
    std::vector<std::thread> workers;
    constexpr int kThreads = 4;
    for (int tid = 0; tid < kThreads; ++tid) {
        workers.emplace_back([&, tid]() {
            while (start_flag.load(std::memory_order_acquire) == 0) {
                std::this_thread::yield();
            }
            for (std::size_t idx = 0; idx < kPoolSize; ++idx) {
                const auto& item = pool[(idx + static_cast<std::size_t>(tid) * 7) % kPoolSize];
                auto r = coord.admit_object(item.name, item.id, item.obj);
                if (!r) {
                    assert(r.error().code() == dmw::ErrorCode::ResourceExhausted);
                }
                auto a = coord.admit_alias("Alias_" + item.name, item.name);
                if (!a) {
                    assert(a.error().code() == dmw::ErrorCode::ResourceExhausted);
                }
                auto st = coord.stats();
                assert(st);
                assert(st.value().live_objects <= st.value().max_objects);
                assert(st.value().live_bytes <= st.value().max_bytes);
            }
        });
    }
    start_flag.store(1, std::memory_order_release);
    for (auto& w : workers) w.join();

    const auto post_mt = coord.stats().value();
    assert(post_mt.live_objects == pre_mt.live_objects + kCapDelta);
    assert(post_mt.high_watermark_objects <= post_mt.max_objects);
    assert(post_mt.live_identifiers <= post_mt.max_identifiers);
    assert(post_mt.live_aliases == pre_mt.live_aliases + kCapDelta);
    assert(post_mt.live_bytes <= post_mt.max_bytes);
    assert(post_mt.high_watermark_bytes <= post_mt.max_bytes);
    assert(post_mt.rejected_budget > b3.rejected_budget);

    std::cout << "[PASS] native_type_registry controlled preventive admission checks\n";
}

}  // namespace

int main(int argc, char** argv) {
    const bool force_fail_closed = (argc > 1 && std::string(argv[1]) == "fail_closed");
#if DMW_USE_CONTROLLED_NATIVE_PROFILE
    if (force_fail_closed) {
        verify_fail_closed();
    } else {
        verify_controlled_admission();
    }
#else
    (void)force_fail_closed;
    verify_fail_closed();
#endif
    return 0;
}
