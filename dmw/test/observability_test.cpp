#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include <fastrtps/config.h>
#include <fastdds/dds/topic/TopicDataType.hpp>
#include <fastdds/rtps/common/Locator.h>
#include <fastdds/statistics/topic_names.hpp>

#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "dmw/node.hpp"
#include "dmw/observability.hpp"
#include "dmw/publisher.hpp"
#include "dmw/qos.hpp"
#include "dmw/subscriber.hpp"
#include "impl/extension_runtime.hpp"
#include "impl/observability_access.hpp"
#include "impl/observability_runtime.hpp"

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

dmw::Gid make_gid(std::uint8_t seed, std::uint8_t entity_tail = 0x02) {
    dmw::Gid g{};
    for (std::size_t i = 0; i < 12; ++i) {
        g.data[i] = static_cast<std::uint8_t>(seed + i);
    }
    g.data[12] = 0x00;
    g.data[13] = 0x00;
    g.data[14] = 0x01;
    g.data[15] = entity_tail;
    return g;
}

dmw::SteadyTimePoint now_steady() {
    return dmw::SteadyTimePoint{std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch())
                                    .count()};
}

// Simple fixed 4-byte uint32 TopicDataType for live statistics E2E traffic.
struct PingMsg {
    std::uint32_t seq{0};
};

class PingPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    PingPubSubType() {
        setName("dcl_obs_test::msg::Ping");
        m_typeSize = 8;
        m_isGetKeyDefined = false;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        if (!data || !payload || payload->max_size < 8) return false;
        const auto* msg = static_cast<const PingMsg*>(data);
        payload->data[0] = 0x00;
        payload->data[1] = 0x01;
        payload->data[2] = 0x00;
        payload->data[3] = 0x00;
        std::memcpy(payload->data + 4, &msg->seq, 4);
        payload->length = 8;
        payload->encapsulation = CDR_LE;
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        if (!data || !payload || payload->length < 8) return false;
        auto* msg = static_cast<PingMsg*>(data);
        std::memcpy(&msg->seq, payload->data + 4, 4);
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return []() -> std::uint32_t { return 8U; };
    }
    void* createData() override { return new PingMsg(); }
    void deleteData(void* data) override { delete static_cast<PingMsg*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
    bool is_bounded() const override { return true; }
    bool is_plain() const override { return false; }
    bool construct_sample(void*) const override { return false; }
};

// Little-endian CDR1 / XCDR2-DELIMIT_CDR2 test encoder helpers for wire decoder verification.
struct TestCdrWriter {
    std::vector<std::uint8_t> buf;
    bool xcdr2{false};

    explicit TestCdrWriter(bool use_xcdr2) : xcdr2(use_xcdr2) {
        if (xcdr2) {
            buf = {0x00, 0x09, 0x00, 0x00};  // D_CDR2_LE
        } else {
            buf = {0x00, 0x01, 0x00, 0x00};  // CDR_LE
        }
    }

    void align(std::size_t n) {
        const std::size_t body_pos = buf.size() - 4;
        const std::size_t eff = xcdr2 ? std::min<std::size_t>(n, 4) : n;
        const std::size_t rem = body_pos % eff;
        if (rem != 0) buf.insert(buf.end(), eff - rem, 0U);
    }

    void u16(std::uint16_t v) {
        align(2);
        buf.push_back(static_cast<std::uint8_t>(v & 0xFFU));
        buf.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    }

    void u32(std::uint32_t v) {
        align(4);
        for (int i = 0; i < 4; ++i) buf.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFU));
    }

    void i32(std::int32_t v) {
        std::uint32_t raw = 0;
        std::memcpy(&raw, &v, 4);
        u32(raw);
    }

    void u64(std::uint64_t v) {
        align(8);
        for (int i = 0; i < 8; ++i) buf.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFU));
    }

    void f32(float v) {
        std::uint32_t raw = 0;
        std::memcpy(&raw, &v, 4);
        u32(raw);
    }

    void bytes(const std::uint8_t* p, std::size_t n) { buf.insert(buf.end(), p, p + n); }

    std::size_t begin_struct() {
        if (!xcdr2) return 0;
        align(4);
        const std::size_t pos = buf.size();
        u32(0);
        return pos;
    }

    void end_struct(std::size_t pos) {
        if (!xcdr2) return;
        const auto len = static_cast<std::uint32_t>(buf.size() - (pos + 4));
        buf[pos + 0] = static_cast<std::uint8_t>(len & 0xFFU);
        buf[pos + 1] = static_cast<std::uint8_t>((len >> 8U) & 0xFFU);
        buf[pos + 2] = static_cast<std::uint8_t>((len >> 16U) & 0xFFU);
        buf[pos + 3] = static_cast<std::uint8_t>((len >> 24U) & 0xFFU);
    }

    void guid(const dmw::Gid& g) {
        const auto s0 = begin_struct();
        const auto s1 = begin_struct();
        bytes(g.data.data(), 12);
        end_struct(s1);
        const auto s2 = begin_struct();
        bytes(g.data.data() + 12, 4);
        end_struct(s2);
        end_struct(s0);
    }

    void locator(std::int32_t kind, std::uint32_t port, const std::array<std::uint8_t, 16>& addr) {
        const auto s0 = begin_struct();
        i32(kind);
        u32(port);
        bytes(addr.data(), 16);
        end_struct(s0);
    }
};

void test_value_types_and_options() {
    // MetricKindMask
    auto mask = dmw::MetricKindMask::none();
    CHECK(mask.empty());
    CHECK(mask.bits() == 0U);
    mask.enable(dmw::MetricKind::HistoryLatency);
    mask.enable(dmw::MetricKind::SampleDataFragments);
    CHECK(!mask.empty());
    CHECK(mask.contains(dmw::MetricKind::HistoryLatency));
    CHECK(mask.contains(dmw::MetricKind::SampleDataFragments));
    CHECK(!mask.contains(dmw::MetricKind::NetworkLatency));
    mask.disable(dmw::MetricKind::HistoryLatency);
    CHECK(!mask.contains(dmw::MetricKind::HistoryLatency));
    const auto all_mask = dmw::MetricKindMask::all();
    CHECK(all_mask.bits() == ((std::uint64_t{1} << dmw::kMetricKindCount) - 1U));

    // LocatorKey canonicalization & validation
    std::array<std::uint8_t, 16> ipv4_ok{};
    ipv4_ok[12] = 127;
    ipv4_ok[15] = 1;
    auto loc_ok = dmw::LocatorKey::create(dmw::LocatorKind::UdpV4, ipv4_ok, 7400, 0);
    CHECK(loc_ok.has_value());
    CHECK(loc_ok.value().valid());
    CHECK(loc_ok.value().kind() == dmw::LocatorKind::UdpV4);
    CHECK(loc_ok.value().port() == 7400U);
    CHECK(loc_ok.value().opaque_kind() == 0);

    // Non-zero upper 12 bytes rejected for IPv4
    auto ipv4_bad = ipv4_ok;
    ipv4_bad[0] = 1;
    auto loc_bad_ipv4 = dmw::LocatorKey::create(dmw::LocatorKind::UdpV4, ipv4_bad, 7400, 0);
    CHECK(!loc_bad_ipv4.has_value() && loc_bad_ipv4.error().code() == dmw::ErrorCode::InvalidArgument);

    // Non-zero opaque_kind rejected for non-Other
    auto loc_bad_opaque = dmw::LocatorKey::create(dmw::LocatorKind::UdpV4, ipv4_ok, 7400, 99);
    CHECK(!loc_bad_opaque.has_value() && loc_bad_opaque.error().code() == dmw::ErrorCode::InvalidArgument);

    // Other allows non-zero opaque_kind
    auto loc_other = dmw::LocatorKey::create(dmw::LocatorKind::Other, ipv4_ok, 0, 42);
    CHECK(loc_other.has_value() && loc_other.value().opaque_kind() == 42);
    CHECK(loc_ok.value() != loc_other.value());

    // MetricTarget factories & rejections
    const dmw::Gid zero_gid{};
    const dmw::Gid p_gid = make_gid(1, 0xC1);
    const dmw::Gid w_gid = make_gid(2, 0x02);
    const dmw::Gid r_gid = make_gid(3, 0x07);

    CHECK(!dmw::MetricTarget::participant(zero_gid).has_value());
    CHECK(!dmw::MetricTarget::writer(zero_gid).has_value());
    CHECK(!dmw::MetricTarget::reader(zero_gid).has_value());
    CHECK(!dmw::MetricTarget::endpoint_pair(w_gid, zero_gid).has_value());
    CHECK(!dmw::MetricTarget::participant_locator(p_gid, dmw::LocatorKey{}).has_value());
    CHECK(!dmw::MetricTarget::discovery_pair(zero_gid, w_gid).has_value());

    auto t_ep = dmw::MetricTarget::endpoint_pair(w_gid, r_gid);
    CHECK(t_ep.has_value() && t_ep.value().valid());
    CHECK(t_ep.value().kind() == dmw::MetricTargetKind::EndpointPair);
    CHECK(t_ep.value().source() == w_gid);
    CHECK(t_ep.value().has_target() && t_ep.value().target() == r_gid);
    CHECK(!t_ep.value().has_locator());

    auto t_pl = dmw::MetricTarget::participant_locator(p_gid, loc_ok.value());
    CHECK(t_pl.has_value() && t_pl.value().valid());
    CHECK(t_pl.value().kind() == dmw::MetricTargetKind::ParticipantLocator);
    CHECK(t_pl.value().has_locator() && t_pl.value().locator() == loc_ok.value());
    CHECK(!t_pl.value().has_target());

    // MetricValue invalid / wrong-kind access
    dmw::MetricValue empty_val;
    CHECK(!empty_val.valid());
    CHECK(empty_val.as_float64().error().code() == dmw::ErrorCode::InvalidState);
    CHECK(empty_val.as_uint64().error().code() == dmw::ErrorCode::InvalidState);

    auto fval = dmw::detail::MetricValueAccess::make_float64(123.5, dmw::MetricUnit::Nanoseconds);
    CHECK(fval.valid() && fval.kind() == dmw::MetricValueKind::Float64);
    CHECK(fval.as_float64().has_value() && fval.as_float64().value() == 123.5);
    CHECK(fval.as_uint64().error().code() == dmw::ErrorCode::TypeMismatch);

    auto uval = dmw::detail::MetricValueAccess::make_uint64(42, dmw::MetricUnit::Count);
    CHECK(uval.valid() && uval.kind() == dmw::MetricValueKind::UInt64);
    CHECK(uval.as_uint64().has_value() && uval.as_uint64().value() == 42U);
    CHECK(uval.as_float64().error().code() == dmw::ErrorCode::TypeMismatch);

    // ObservabilityOptions validation
    dmw::ObservabilityOptions opts;
    CHECK(dmw::impl::validate_observability_options(opts).has_value());
    opts.stale_after = std::chrono::seconds(61);
    CHECK(dmw::impl::validate_observability_options(opts).error().code() ==
          dmw::ErrorCode::InvalidArgument);
    opts = dmw::ObservabilityOptions{};
    opts.history_duration = std::chrono::nanoseconds(0);
    CHECK(!dmw::impl::validate_observability_options(opts).has_value());
    opts = dmw::ObservabilityOptions{};
    opts.max_series = 1000;
    opts.max_samples_per_series = 100;  // 100,000 > 65,536
    CHECK(dmw::impl::validate_observability_options(opts).error().code() ==
          dmw::ErrorCode::InvalidArgument);
    opts = dmw::ObservabilityOptions{};
    opts.max_query_bins = 0;
    CHECK(!dmw::impl::validate_observability_options(opts).has_value());
}

void test_store_aggregations_and_wire_codec() {
    auto ext_rt = std::make_shared<dmw::impl::ExtensionRuntime>(dmw::ExtensionResourcePolicy{});
    auto graph = std::make_shared<dmw::impl::DiscoveryGraph>();

    dmw::ObservabilityOptions opts;
    opts.collect_native_statistics = true;
    opts.metrics = dmw::MetricKindMask::all();
    opts.history_duration = std::chrono::seconds(10);
    opts.stale_after = std::chrono::milliseconds(500);
    opts.max_series = 3;
    opts.max_samples_per_series = 5;
    opts.max_query_bins = 16;
    opts.max_query_workspace_bytes = 65536;

    dmw::impl::ObservabilityRuntime rt(99, opts, dmw::RuntimeMode::DDS, ext_rt, graph);

    const auto w1 = make_gid(10, 0x02);
    const auto r1 = make_gid(20, 0x07);
    const auto p1 = make_gid(30, 0xC1);
    const auto t_lat = dmw::MetricTarget::endpoint_pair(w1, r1).value();
    const auto t_cnt = dmw::MetricTarget::writer(w1).value();

    // Wire codec verification for BOTH XCDR1 (false) and XCDR2 DELIMIT_CDR2 (true)
    const auto base_t = now_steady();
    for (bool xcdr2 : {false, true}) {
        TestCdrWriter wr(xcdr2);
        const auto s = wr.begin_struct();
        wr.guid(w1);
        wr.guid(r1);
        wr.f32(xcdr2 ? 300.0f : 100.0f);
        wr.end_struct(s);
        rt.ingest_raw_statistics_payload(
            eprosima::fastdds::statistics::HISTORY_LATENCY_TOPIC, wr.buf.data(), wr.buf.size(), 0,
            dmw::SteadyTimePoint{base_t.nanoseconds - (xcdr2 ? 100'000'000 : 200'000'000)});
    }
    // NaN sample must be dropped and counted
    {
        TestCdrWriter wr(true);
        const auto s = wr.begin_struct();
        wr.guid(w1);
        wr.guid(r1);
        wr.f32(std::numeric_limits<float>::quiet_NaN());
        wr.end_struct(s);
        rt.ingest_raw_statistics_payload(
            eprosima::fastdds::statistics::HISTORY_LATENCY_TOPIC, wr.buf.data(), wr.buf.size(), 0,
            base_t);
    }
    CHECK(ext_rt->snapshot().statistics_samples_dropped >= 1U);

    // Raw query
    dmw::MetricQuery q;
    q.kind = dmw::MetricKind::HistoryLatency;
    q.target = t_lat;
    q.window = std::chrono::seconds(1);
    q.aggregation = dmw::MetricAggregation::Raw;
    q.bins = 0;
    auto snap_raw = rt.query_statistics(q);
    CHECK(snap_raw.has_value());
    CHECK(snap_raw.value().availability == dmw::MetricAvailability::Available);
    CHECK(snap_raw.value().raw_samples.size() == 2U);
    CHECK(snap_raw.value().raw_samples[0].value.as_float64().value() == 100.0);
    CHECK(snap_raw.value().raw_samples[1].value.as_float64().value() == 300.0);

    // Latest query
    q.aggregation = dmw::MetricAggregation::Latest;
    q.bins = 1;
    auto snap_latest = rt.query_statistics(q);
    CHECK(snap_latest.has_value() && snap_latest.value().bins.size() == 1U);
    CHECK(snap_latest.value().bins[0].has_value);
    CHECK(snap_latest.value().bins[0].value.as_float64().value() == 300.0);
    CHECK(snap_latest.value().bins[0].source_sample_count == 2U);

    // Mean / Min / Max / Count
    q.aggregation = dmw::MetricAggregation::Mean;
    q.bins = 1;
    auto snap_mean = rt.query_statistics(q);
    CHECK(snap_mean.has_value() && std::abs(snap_mean.value().bins[0].value.as_float64().value() - 200.0) < 1e-6);

    q.aggregation = dmw::MetricAggregation::Min;
    CHECK(rt.query_statistics(q).value().bins[0].value.as_float64().value() == 100.0);
    q.aggregation = dmw::MetricAggregation::Max;
    CHECK(rt.query_statistics(q).value().bins[0].value.as_float64().value() == 300.0);
    q.aggregation = dmw::MetricAggregation::Count;
    auto snap_cnt = rt.query_statistics(q);
    CHECK(snap_cnt.value().bins[0].value.kind() == dmw::MetricValueKind::UInt64);
    CHECK(snap_cnt.value().bins[0].value.unit() == dmw::MetricUnit::Count);
    CHECK(snap_cnt.value().bins[0].value.as_uint64().value() == 2U);

    // Multi-bin with empty sub-bins (has_value == false)
    q.aggregation = dmw::MetricAggregation::Mean;
    q.bins = 10;
    auto snap_multi = rt.query_statistics(q);
    CHECK(snap_multi.has_value() && snap_multi.value().bins.size() == 10U);
    std::size_t empty_bins = 0;
    for (const auto& b : snap_multi.value().bins) {
        if (!b.has_value) {
            ++empty_bins;
            CHECK(!b.value.valid());
            CHECK(b.source_sample_count == 0U);
        }
    }
    CHECK(empty_bins > 0U);

    // Invalid query combinations
    q.aggregation = dmw::MetricAggregation::Raw;
    q.bins = 1;
    CHECK(rt.query_statistics(q).error().code() == dmw::ErrorCode::InvalidArgument);
    q.aggregation = dmw::MetricAggregation::Latest;
    q.bins = 2;
    CHECK(rt.query_statistics(q).error().code() == dmw::ErrorCode::InvalidArgument);
    q.aggregation = dmw::MetricAggregation::Mean;
    q.bins = 100;  // > max_query_bins (16)
    CHECK(rt.query_statistics(q).error().code() == dmw::ErrorCode::ResourceExhausted);
    q.bins = 1;
    q.target = t_cnt;  // wrong target kind for HistoryLatency
    CHECK(rt.query_statistics(q).error().code() == dmw::ErrorCode::InvalidArgument);

    // Available(value=0) != InsufficientData
    CHECK(rt.ingest_sample(
        dmw::MetricKind::DataCount, t_cnt,
        dmw::detail::MetricValueAccess::make_uint64(0, dmw::MetricUnit::Count), base_t));
    dmw::MetricQuery q0;
    q0.kind = dmw::MetricKind::DataCount;
    q0.target = t_cnt;
    q0.window = std::chrono::seconds(1);
    q0.aggregation = dmw::MetricAggregation::Mean;
    q0.bins = 1;
    auto s0 = rt.query_statistics(q0);
    CHECK(s0.has_value() && s0.value().availability == dmw::MetricAvailability::Available);
    // Mean on UInt64 converts to Float64 keeping source unit (Count)
    CHECK(s0.value().bins[0].value.kind() == dmw::MetricValueKind::Float64);
    CHECK(s0.value().bins[0].value.unit() == dmw::MetricUnit::Count);
    CHECK(s0.value().bins[0].value.as_float64().value() == 0.0);

    // Entity2LocatorTraffic splits into RtpsPacketsSent + RtpsBytesSent; test max_series cap + stale eviction
    std::array<std::uint8_t, 16> dst_addr{};
    dst_addr[12] = 127;
    dst_addr[15] = 1;
    TestCdrWriter traffic_wr(true);
    {
        const auto s = traffic_wr.begin_struct();
        traffic_wr.guid(p1);
        traffic_wr.locator(LOCATOR_KIND_UDPv4, 7410, dst_addr);
        traffic_wr.u64(77);
        traffic_wr.u64(4096);
        traffic_wr.u16(3);
        traffic_wr.end_struct(s);
    }
    // Series count is currently 2 (HistoryLatency + DataCount); max_series=3, so PacketsSent fits,
    // BytesSent gets dropped while none are stale!
    const auto dropped_before = ext_rt->snapshot().statistics_samples_dropped;
    rt.ingest_raw_statistics_payload(
        eprosima::fastdds::statistics::RTPS_SENT_TOPIC, traffic_wr.buf.data(), traffic_wr.buf.size(),
        0, base_t);
    CHECK(ext_rt->snapshot().metric_series_count == 3U);
    CHECK(ext_rt->snapshot().statistics_samples_dropped == dropped_before + 1U);

    // NetworkLatency unmapped locator increments statistics_unmapped_samples
    TestCdrWriter nl_wr(true);
    {
        const auto s = nl_wr.begin_struct();
        nl_wr.locator(LOCATOR_KIND_UDPv4, 7499, dst_addr);
        nl_wr.locator(LOCATOR_KIND_UDPv4, 7410, dst_addr);
        nl_wr.f32(550.0f);
        nl_wr.end_struct(s);
    }
    const auto unmapped_before = ext_rt->snapshot().statistics_unmapped_samples;
    rt.ingest_raw_statistics_payload(
        eprosima::fastdds::statistics::NETWORK_LATENCY_TOPIC, nl_wr.buf.data(), nl_wr.buf.size(), 0,
        base_t);
    CHECK(ext_rt->snapshot().statistics_unmapped_samples == unmapped_before + 1U);

    // Stale transition check: sleep past stale_after (500ms) -> query returns Stale
    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    auto s_stale = rt.query_statistics(q0);
    CHECK(s_stale.has_value() && s_stale.value().availability == dmw::MetricAvailability::Stale);
}

void test_context_integration_and_live_statistics() {
    const std::uint32_t domain_id = static_cast<std::uint32_t>(140 + (::getpid() % 60));

    // 1. Default Context (observability disabled): NotEnabled, zero series, empty targets
    {
        dmw::ContextOptions opts;
        opts.domain_id = domain_id;
        opts.runtime_mode = dmw::RuntimeMode::DDS;
                auto ctx = dmw::Context::create(opts);
        CHECK(ctx.has_value());
        auto targets = ctx.value()->metric_targets(dmw::MetricKind::HistoryLatency);
        CHECK(targets.has_value() && targets.value().empty());

        dmw::MetricQuery q;
        q.kind = dmw::MetricKind::DataCount;
        q.target = dmw::MetricTarget::writer(make_gid(1, 0x02)).value();
        q.window = std::chrono::seconds(1);
        q.aggregation = dmw::MetricAggregation::Raw;
        q.bins = 0;
        auto snap = ctx.value()->query_statistics(q);
        CHECK(snap.has_value() && snap.value().availability == dmw::MetricAvailability::NotEnabled);
        CHECK(ctx.value()->extension_diagnostics().metric_series_count == 0U);
        CHECK(ctx.value()->shutdown().has_value());
        CHECK(ctx.value()->finalize().has_value());
    }

    // 2. Context with collect_native_statistics + publish_local_statistics
    dmw::ContextOptions pub_opts;
    pub_opts.domain_id = domain_id;
    pub_opts.runtime_mode = dmw::RuntimeMode::DDS;
    pub_opts.observability.publish_local_statistics = true;
    pub_opts.observability.metrics = dmw::MetricKindMask::all();

    dmw::ContextOptions sub_opts;
    sub_opts.domain_id = domain_id;
    sub_opts.runtime_mode = dmw::RuntimeMode::DDS;
    sub_opts.observability.collect_native_statistics = true;
    sub_opts.observability.publish_local_statistics = true;
    sub_opts.observability.metrics = dmw::MetricKindMask::all();

    auto pub_ctx = dmw::Context::create(pub_opts);
    auto sub_ctx = dmw::Context::create(sub_opts);
    CHECK(pub_ctx.has_value());
    CHECK(sub_ctx.has_value());

    auto pub_node = pub_ctx.value()->create_node({"obs_pub_node", "/"});
    auto sub_node = sub_ctx.value()->create_node({"obs_sub_node", "/"});
    CHECK(pub_node.has_value() && sub_node.has_value());

    auto ping_type = dmw::fastdds::create_message_type<PingPubSubType, PingMsg>();
    CHECK(ping_type.has_value());
    const dmw::Qos qos = dmw::Qos::keep_last(10).value();
    auto pub = pub_node.value()->create_publisher(ping_type.value(), "/obs_ping", qos);
    auto sub = sub_node.value()->create_subscriber(ping_type.value(), "/obs_ping", qos);
    CHECK(pub.has_value() && sub.has_value());

    // Wait for match and exchange real messages
    const auto match_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < match_deadline) {
        auto mc = pub.value()->matched_subscriber_count();
        if (mc.has_value() && mc.value() >= 1U) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(pub.value()->matched_subscriber_count().value() >= 1U);

    std::size_t received_pings = 0;
    for (std::uint32_t i = 1; i <= 20; ++i) {
        PingMsg msg{i};
        CHECK(pub.value()->write(&msg).has_value());
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        PingMsg rx{};
        dmw::MessageInfo info{};
        while (true) {
            auto r = sub.value()->read(&rx, info);
            if (!r.has_value() || !r.value()) break;
            ++received_pings;
        }
    }
    const auto drain_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (received_pings < 20 && std::chrono::steady_clock::now() < drain_deadline) {
        PingMsg rx{};
        dmw::MessageInfo info{};
        auto r = sub.value()->read(&rx, info);
        if (r.has_value() && r.value()) {
            ++received_pings;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    CHECK(received_pings >= 1U);

    // Statistics topics must NEVER leak into GraphSnapshot::topics
    auto gsnap = sub_ctx.value()->graph_snapshot();
    CHECK(gsnap.has_value());
    for (const auto& t : gsnap.value().topics) {
        CHECK(t.topic_name.find("_fastdds_statistics_") == std::string::npos);
        CHECK(t.topic_name.find("_fastdds_monitor_service_status") == std::string::npos);
    }

#ifdef FASTDDS_STATISTICS
    // Live Fast DDS 2.14+ Statistics collection & query verification
    const auto stats_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    while (std::chrono::steady_clock::now() < stats_deadline) {
        const auto d = sub_ctx.value()->extension_diagnostics();
        if (d.statistics_samples_received >= 5 && d.metric_series_count >= 1) break;
        PingMsg msg{999};
        (void)pub.value()->write(&msg);
        PingMsg rx{};
        dmw::MessageInfo info{};
        (void)sub.value()->read(&rx, info);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    const auto diag = sub_ctx.value()->extension_diagnostics();
    std::cout << "[JAZZY LIVE STATS] received=" << diag.statistics_samples_received
              << " series=" << diag.metric_series_count
              << " hwm=" << diag.metric_series_high_watermark
              << " dropped=" << diag.statistics_samples_dropped
              << " unmapped=" << diag.statistics_unmapped_samples << "\n";
    CHECK(diag.statistics_samples_received > 0U);
    CHECK(diag.metric_series_count > 0U);
    CHECK(diag.metric_series_high_watermark >= diag.metric_series_count);

    // Find at least one metric kind with live targets and verify full query + post-shutdown query
    dmw::MetricKind found_kind = dmw::MetricKind::DataCount;
    dmw::MetricTarget found_target;
    std::size_t live_metric_kinds = 0;
    for (std::size_t k = 0; k < dmw::kMetricKindCount; ++k) {
        const auto kind = static_cast<dmw::MetricKind>(k);
        auto targets = sub_ctx.value()->metric_targets(kind);
        CHECK(targets.has_value());
        if (!targets.value().empty()) {
            ++live_metric_kinds;
            if (!found_target.valid()) {
                found_kind = kind;
                found_target = targets.value().front();
            }
        }
    }
    std::cout << "[JAZZY LIVE STATS] live_metric_kinds=" << live_metric_kinds << "\n";
    CHECK(live_metric_kinds >= 1U);
    CHECK(found_target.valid());

    dmw::MetricQuery lq;
    lq.kind = found_kind;
    lq.target = found_target;
    lq.window = std::chrono::seconds(30);
    lq.aggregation = dmw::MetricAggregation::Latest;
    lq.bins = 1;
    auto lsnap = sub_ctx.value()->query_statistics(lq);
    CHECK(lsnap.has_value());
    CHECK(lsnap.value().availability == dmw::MetricAvailability::Available);
    CHECK(lsnap.value().bins.size() == 1U && lsnap.value().bins[0].has_value);
    CHECK(lsnap.value().bins[0].value.valid());

    // Verify post-shutdown query still reads materialized store without error
    pub.value().reset();
    sub.value().reset();
    pub_node.value().reset();
    sub_node.value().reset();
    CHECK(pub_ctx.value()->shutdown().has_value());
    CHECK(sub_ctx.value()->shutdown().has_value());

    auto post_targets = sub_ctx.value()->metric_targets(found_kind);
    CHECK(post_targets.has_value() && !post_targets.value().empty());
    auto post_snap = sub_ctx.value()->query_statistics(lq);
    CHECK(post_snap.has_value());
    CHECK(post_snap.value().availability == dmw::MetricAvailability::Available ||
          post_snap.value().availability == dmw::MetricAvailability::Stale);

    CHECK(pub_ctx.value()->finalize().has_value());
    CHECK(sub_ctx.value()->finalize().has_value());
#else
    // Humble build without FASTDDS_STATISTICS: communication succeeds, query reports Unsupported
    dmw::MetricQuery uq;
    uq.kind = dmw::MetricKind::HistoryLatency;
    uq.target = dmw::MetricTarget::endpoint_pair(make_gid(1, 0x02), make_gid(2, 0x07)).value();
    uq.window = std::chrono::seconds(1);
    uq.aggregation = dmw::MetricAggregation::Raw;
    uq.bins = 0;
    auto usnap = sub_ctx.value()->query_statistics(uq);
    CHECK(usnap.has_value());
    CHECK(usnap.value().availability == dmw::MetricAvailability::Unsupported);
    CHECK(sub_ctx.value()->extension_diagnostics().statistics_unsupported_queries == 1U);

    pub.value().reset();
    sub.value().reset();
    pub_node.value().reset();
    sub_node.value().reset();
    CHECK(pub_ctx.value()->shutdown().has_value());
    CHECK(sub_ctx.value()->shutdown().has_value());
    CHECK(pub_ctx.value()->finalize().has_value());
    CHECK(sub_ctx.value()->finalize().has_value());
#endif
}

}  // namespace

int main() {
    test_value_types_and_options();
    test_store_aggregations_and_wire_codec();
    test_context_integration_and_live_statistics();
    if (g_failures != 0) {
        std::cerr << "observability_test FAILED with " << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "observability_test PASSED\n";
    return 0;
}
