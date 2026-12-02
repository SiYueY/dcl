#include "impl/observability_runtime.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>

#include <fastrtps/config.h>
#include <fastdds/dds/domain/qos/DomainParticipantQos.hpp>
#include <fastdds/dds/subscriber/SampleInfo.hpp>
#include <fastdds/dds/subscriber/qos/DataReaderQos.hpp>
#include <fastdds/dds/subscriber/qos/SubscriberQos.hpp>
#include <fastdds/dds/topic/TopicDataType.hpp>
#include <fastdds/dds/topic/TypeSupport.hpp>
#include <fastdds/dds/topic/qos/TopicQos.hpp>
#include <fastdds/rtps/common/Guid.h>
#include <fastdds/rtps/common/Locator.h>
#include <fastdds/rtps/resources/ResourceManagement.h>
#include <fastdds/statistics/topic_names.hpp>

#include "dmw/error.hpp"
#include "impl/graph_candidates.hpp"
#include "impl/identity.hpp"
#include "impl/observability_access.hpp"

namespace dmw::impl {

namespace {

constexpr std::size_t kMaxStatisticsPayloadBytes = 8192;

SteadyTimePoint steady_now() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return SteadyTimePoint{std::chrono::duration_cast<std::chrono::nanoseconds>(now).count()};
}

enum class StatsWireType {
    WriterReaderData,
    Locator2LocatorData,
    EntityData,
    Entity2LocatorTraffic,
    EntityCount,
    DiscoveryTime,
    SampleIdentityCount
};

struct MetricSpec {
    MetricKind kind;
    MetricTargetKind target_kind;
    MetricValueKind value_kind;
    MetricUnit unit;
    const char* topic_name;
    const char* property_alias;
    const char* wire_type_name;
    StatsWireType wire_type;
};

constexpr MetricSpec kMetricSpecs[kMetricKindCount] = {
    {MetricKind::HistoryLatency, MetricTargetKind::EndpointPair, MetricValueKind::Float64,
     MetricUnit::Nanoseconds, eprosima::fastdds::statistics::HISTORY_LATENCY_TOPIC,
     "HISTORY_LATENCY_TOPIC", "eprosima::fastdds::statistics::WriterReaderData",
     StatsWireType::WriterReaderData},
    {MetricKind::NetworkLatency, MetricTargetKind::ParticipantLocator, MetricValueKind::Float64,
     MetricUnit::Nanoseconds, eprosima::fastdds::statistics::NETWORK_LATENCY_TOPIC,
     "NETWORK_LATENCY_TOPIC", "eprosima::fastdds::statistics::Locator2LocatorData",
     StatsWireType::Locator2LocatorData},
    {MetricKind::PublicationThroughput, MetricTargetKind::Writer, MetricValueKind::Float64,
     MetricUnit::BytesPerSecond, eprosima::fastdds::statistics::PUBLICATION_THROUGHPUT_TOPIC,
     "PUBLICATION_THROUGHPUT_TOPIC", "eprosima::fastdds::statistics::EntityData",
     StatsWireType::EntityData},
    {MetricKind::SubscriptionThroughput, MetricTargetKind::Reader, MetricValueKind::Float64,
     MetricUnit::BytesPerSecond, eprosima::fastdds::statistics::SUBSCRIPTION_THROUGHPUT_TOPIC,
     "SUBSCRIPTION_THROUGHPUT_TOPIC", "eprosima::fastdds::statistics::EntityData",
     StatsWireType::EntityData},
    {MetricKind::RtpsPacketsSent, MetricTargetKind::ParticipantLocator, MetricValueKind::UInt64,
     MetricUnit::Count, eprosima::fastdds::statistics::RTPS_SENT_TOPIC, "RTPS_SENT_TOPIC",
     "eprosima::fastdds::statistics::Entity2LocatorTraffic",
     StatsWireType::Entity2LocatorTraffic},
    {MetricKind::RtpsBytesSent, MetricTargetKind::ParticipantLocator, MetricValueKind::UInt64,
     MetricUnit::Bytes, eprosima::fastdds::statistics::RTPS_SENT_TOPIC, "RTPS_SENT_TOPIC",
     "eprosima::fastdds::statistics::Entity2LocatorTraffic",
     StatsWireType::Entity2LocatorTraffic},
    {MetricKind::RtpsPacketsLost, MetricTargetKind::ParticipantLocator, MetricValueKind::UInt64,
     MetricUnit::Count, eprosima::fastdds::statistics::RTPS_LOST_TOPIC, "RTPS_LOST_TOPIC",
     "eprosima::fastdds::statistics::Entity2LocatorTraffic",
     StatsWireType::Entity2LocatorTraffic},
    {MetricKind::RtpsBytesLost, MetricTargetKind::ParticipantLocator, MetricValueKind::UInt64,
     MetricUnit::Bytes, eprosima::fastdds::statistics::RTPS_LOST_TOPIC, "RTPS_LOST_TOPIC",
     "eprosima::fastdds::statistics::Entity2LocatorTraffic",
     StatsWireType::Entity2LocatorTraffic},
    {MetricKind::ResentData, MetricTargetKind::Writer, MetricValueKind::UInt64, MetricUnit::Count,
     eprosima::fastdds::statistics::RESENT_DATAS_TOPIC, "RESENT_DATAS_TOPIC",
     "eprosima::fastdds::statistics::EntityCount", StatsWireType::EntityCount},
    {MetricKind::HeartbeatCount, MetricTargetKind::Writer, MetricValueKind::UInt64,
     MetricUnit::Count, eprosima::fastdds::statistics::HEARTBEAT_COUNT_TOPIC,
     "HEARTBEAT_COUNT_TOPIC", "eprosima::fastdds::statistics::EntityCount",
     StatsWireType::EntityCount},
    {MetricKind::AckNackCount, MetricTargetKind::Reader, MetricValueKind::UInt64, MetricUnit::Count,
     eprosima::fastdds::statistics::ACKNACK_COUNT_TOPIC, "ACKNACK_COUNT_TOPIC",
     "eprosima::fastdds::statistics::EntityCount", StatsWireType::EntityCount},
    {MetricKind::NackFragCount, MetricTargetKind::Reader, MetricValueKind::UInt64,
     MetricUnit::Count, eprosima::fastdds::statistics::NACKFRAG_COUNT_TOPIC,
     "NACKFRAG_COUNT_TOPIC", "eprosima::fastdds::statistics::EntityCount",
     StatsWireType::EntityCount},
    {MetricKind::GapCount, MetricTargetKind::Writer, MetricValueKind::UInt64, MetricUnit::Count,
     eprosima::fastdds::statistics::GAP_COUNT_TOPIC, "GAP_COUNT_TOPIC",
     "eprosima::fastdds::statistics::EntityCount", StatsWireType::EntityCount},
    {MetricKind::DataCount, MetricTargetKind::Writer, MetricValueKind::UInt64, MetricUnit::Count,
     eprosima::fastdds::statistics::DATA_COUNT_TOPIC, "DATA_COUNT_TOPIC",
     "eprosima::fastdds::statistics::EntityCount", StatsWireType::EntityCount},
    {MetricKind::PdpPackets, MetricTargetKind::Participant, MetricValueKind::UInt64,
     MetricUnit::Count, eprosima::fastdds::statistics::PDP_PACKETS_TOPIC, "PDP_PACKETS_TOPIC",
     "eprosima::fastdds::statistics::EntityCount", StatsWireType::EntityCount},
    {MetricKind::EdpPackets, MetricTargetKind::Participant, MetricValueKind::UInt64,
     MetricUnit::Count, eprosima::fastdds::statistics::EDP_PACKETS_TOPIC, "EDP_PACKETS_TOPIC",
     "eprosima::fastdds::statistics::EntityCount", StatsWireType::EntityCount},
    {MetricKind::DiscoveryTime, MetricTargetKind::DiscoveryPair, MetricValueKind::Float64,
     MetricUnit::Nanoseconds, eprosima::fastdds::statistics::DISCOVERY_TOPIC, "DISCOVERY_TOPIC",
     "eprosima::fastdds::statistics::DiscoveryTime", StatsWireType::DiscoveryTime},
    {MetricKind::SampleDataFragments, MetricTargetKind::Writer, MetricValueKind::UInt64,
     MetricUnit::Count, eprosima::fastdds::statistics::SAMPLE_DATAS_TOPIC, "SAMPLE_DATAS_TOPIC",
     "eprosima::fastdds::statistics::SampleIdentityCount", StatsWireType::SampleIdentityCount},
};

const MetricSpec* find_metric_spec(MetricKind kind) noexcept {
    const auto index = static_cast<std::size_t>(kind);
    if (index >= kMetricKindCount) return nullptr;
    return &kMetricSpecs[index];
}

bool is_valid_aggregation(MetricAggregation agg) noexcept {
    switch (agg) {
        case MetricAggregation::Raw:
        case MetricAggregation::Latest:
        case MetricAggregation::Count:
        case MetricAggregation::Mean:
        case MetricAggregation::Min:
        case MetricAggregation::Max:
            return true;
    }
    return false;
}

Gid participant_gid_from_entity_gid(const Gid& entity_gid) noexcept {
    Gid participant = entity_gid;
    // Standard RTPS participant entityId: {0x00, 0x00, 0x01, 0xC1}
    participant.data[12] = 0x00;
    participant.data[13] = 0x00;
    participant.data[14] = 0x01;
    participant.data[15] = 0xC1;
    return participant;
}

Result<LocatorKey> locator_key_from_raw(
    std::int32_t raw_kind, std::uint32_t port, const std::array<std::uint8_t, 16>& address) {
    LocatorKind kind = LocatorKind::Other;
    std::int32_t opaque_kind = 0;
    std::array<std::uint8_t, 16> canonical_addr = address;
    switch (raw_kind) {
        case LOCATOR_KIND_UDPv4:
            kind = LocatorKind::UdpV4;
            std::fill(canonical_addr.begin(), canonical_addr.begin() + 12, std::uint8_t{0});
            break;
        case LOCATOR_KIND_UDPv6:
            kind = LocatorKind::UdpV6;
            break;
        case LOCATOR_KIND_TCPv4:
            kind = LocatorKind::TcpV4;
            std::fill(canonical_addr.begin(), canonical_addr.begin() + 12, std::uint8_t{0});
            break;
        case LOCATOR_KIND_TCPv6:
            kind = LocatorKind::TcpV6;
            break;
        case LOCATOR_KIND_SHM:
            kind = LocatorKind::SharedMemory;
            break;
        default:
            kind = LocatorKind::Other;
            opaque_kind = raw_kind;
            break;
    }
    return LocatorKey::create(kind, canonical_addr, port, opaque_kind);
}

// Bounded CDR1 / XCDR2-DELIMIT_CDR2 reader for Fast DDS statistics wire payloads.
class StatsCdrReader {
public:
    StatsCdrReader(
        const std::uint8_t* data, std::size_t size, bool little_endian, bool xcdr2) noexcept
    : data_(data), size_(size), pos_(0), little_endian_(little_endian), xcdr2_(xcdr2) {}

    bool align(std::size_t n) noexcept {
        if (n <= 1) return true;
        const std::size_t eff = xcdr2_ ? std::min<std::size_t>(n, 4) : n;
        const std::size_t rem = pos_ % eff;
        if (rem == 0) return true;
        const std::size_t pad = eff - rem;
        if (pad > size_ - pos_) return false;
        pos_ += pad;
        return true;
    }

    bool read_bytes(std::uint8_t* dst, std::size_t len) noexcept {
        if (len > size_ - pos_) return false;
        if (len > 0) std::memcpy(dst, data_ + pos_, len);
        pos_ += len;
        return true;
    }

    bool read_u16(std::uint16_t& out) noexcept {
        if (!align(2) || 2 > size_ - pos_) return false;
        if (little_endian_) {
            out = static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(data_[pos_]) |
                (static_cast<std::uint16_t>(data_[pos_ + 1]) << 8U));
        } else {
            out = static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(data_[pos_]) << 8U) |
                static_cast<std::uint16_t>(data_[pos_ + 1]));
        }
        pos_ += 2;
        return true;
    }

    bool read_u32(std::uint32_t& out) noexcept {
        if (!align(4) || 4 > size_ - pos_) return false;
        if (little_endian_) {
            out = static_cast<std::uint32_t>(data_[pos_]) |
                  (static_cast<std::uint32_t>(data_[pos_ + 1]) << 8U) |
                  (static_cast<std::uint32_t>(data_[pos_ + 2]) << 16U) |
                  (static_cast<std::uint32_t>(data_[pos_ + 3]) << 24U);
        } else {
            out = (static_cast<std::uint32_t>(data_[pos_]) << 24U) |
                  (static_cast<std::uint32_t>(data_[pos_ + 1]) << 16U) |
                  (static_cast<std::uint32_t>(data_[pos_ + 2]) << 8U) |
                  static_cast<std::uint32_t>(data_[pos_ + 3]);
        }
        pos_ += 4;
        return true;
    }

    bool read_i32(std::int32_t& out) noexcept {
        std::uint32_t raw = 0;
        if (!read_u32(raw)) return false;
        std::memcpy(&out, &raw, sizeof(out));
        return true;
    }

    bool read_u64(std::uint64_t& out) noexcept {
        if (!align(8) || 8 > size_ - pos_) return false;
        std::uint64_t v = 0;
        if (little_endian_) {
            for (std::size_t i = 0; i < 8; ++i) {
                v |= static_cast<std::uint64_t>(data_[pos_ + i]) << (8U * i);
            }
        } else {
            for (std::size_t i = 0; i < 8; ++i) {
                v = (v << 8U) | static_cast<std::uint64_t>(data_[pos_ + i]);
            }
        }
        out = v;
        pos_ += 8;
        return true;
    }

    bool read_f32(float& out) noexcept {
        std::uint32_t raw = 0;
        if (!read_u32(raw)) return false;
        std::memcpy(&out, &raw, sizeof(out));
        return true;
    }

    struct StructScope {
        std::size_t saved_end{0};
        std::size_t struct_end{0};
        bool delimited{false};
    };

    bool enter_struct(StructScope& scope) noexcept {
        scope.saved_end = size_;
        scope.delimited = xcdr2_;
        if (!xcdr2_) {
            scope.struct_end = size_;
            return true;
        }
        std::uint32_t dheader = 0;
        if (!read_u32(dheader)) return false;
        if (dheader > size_ - pos_) return false;
        scope.struct_end = pos_ + dheader;
        size_ = scope.struct_end;
        return true;
    }

    bool leave_struct(const StructScope& scope) noexcept {
        if (scope.delimited) {
            pos_ = scope.struct_end;
            size_ = scope.saved_end;
        }
        return true;
    }

    bool read_guid(Gid& out) noexcept {
        StructScope guid_scope;
        if (!enter_struct(guid_scope)) return false;
        StructScope prefix_scope;
        if (!enter_struct(prefix_scope)) return false;
        if (!read_bytes(out.data.data(), 12)) return false;
        leave_struct(prefix_scope);
        StructScope entity_scope;
        if (!enter_struct(entity_scope)) return false;
        if (!read_bytes(out.data.data() + 12, 4)) return false;
        leave_struct(entity_scope);
        leave_struct(guid_scope);
        return true;
    }

    bool read_locator(LocatorKey& out) noexcept {
        StructScope loc_scope;
        if (!enter_struct(loc_scope)) return false;
        std::int32_t raw_kind = 0;
        std::uint32_t port = 0;
        std::array<std::uint8_t, 16> addr{};
        if (!read_i32(raw_kind) || !read_u32(port) || !read_bytes(addr.data(), 16)) {
            return false;
        }
        leave_struct(loc_scope);
        auto key = locator_key_from_raw(raw_kind, port, addr);
        if (!key) return false;
        out = key.value();
        return true;
    }

    bool read_sample_identity_writer_guid(Gid& writer_guid) noexcept {
        StructScope sid_scope;
        if (!enter_struct(sid_scope)) return false;
        if (!read_guid(writer_guid)) return false;
        StructScope seq_scope;
        if (!enter_struct(seq_scope)) return false;
        std::int32_t high = 0;
        std::uint32_t low = 0;
        if (!read_i32(high) || !read_u32(low)) return false;
        leave_struct(seq_scope);
        leave_struct(sid_scope);
        return true;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_;
    bool little_endian_;
    bool xcdr2_;
};

bool parse_encapsulation(
    const std::uint8_t* bytes, std::size_t size, std::uint16_t fallback_encapsulation,
    const std::uint8_t*& body, std::size_t& body_size, bool& little_endian, bool& xcdr2) noexcept {
    if (bytes == nullptr || size < 4) return false;
    std::uint16_t enc =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[0]) << 8U) | bytes[1]);
    if (enc == 0U && fallback_encapsulation != 0U) {
        enc = fallback_encapsulation;
    }
    switch (enc) {
        case 0x0000:  // CDR_BE
            little_endian = false;
            xcdr2 = false;
            break;
        case 0x0001:  // CDR_LE
            little_endian = true;
            xcdr2 = false;
            break;
        case 0x0006:  // CDR2_BE
        case 0x0008:  // D_CDR2_BE
        case 0x000A:  // PL_CDR2_BE
            little_endian = false;
            xcdr2 = true;
            break;
        case 0x0007:  // CDR2_LE
        case 0x0009:  // D_CDR2_LE
        case 0x000B:  // PL_CDR2_LE
            little_endian = true;
            xcdr2 = true;
            break;
        default:
            return false;
    }
    body = bytes + 4;
    body_size = size - 4;
    return true;
}

struct RawStatisticsSample {
    std::vector<std::uint8_t> bytes;
    std::uint16_t encapsulation{0};
};

class StatisticsRawTopicDataType final : public eprosima::fastdds::dds::TopicDataType {
public:
    explicit StatisticsRawTopicDataType(const std::string& wire_type_name) {
        setName(wire_type_name.c_str());
        m_typeSize = static_cast<std::uint32_t>(kMaxStatisticsPayloadBytes);
        m_isGetKeyDefined = true;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
    }

    bool serialize(void*, eprosima::fastrtps::rtps::SerializedPayload_t*) override {
        return false;
    }

    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        if (!payload || !payload->data || !data || payload->length < 4 ||
            payload->length > kMaxStatisticsPayloadBytes || payload->length > payload->max_size) {
            return false;
        }
        try {
            auto* sample = static_cast<RawStatisticsSample*>(data);
            sample->bytes.assign(payload->data, payload->data + payload->length);
            sample->encapsulation = payload->encapsulation;
            return true;
        } catch (...) {
            return false;
        }
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return []() -> std::uint32_t { return 0U; };
    }

    void* createData() override { return new RawStatisticsSample(); }

    void deleteData(void* data) override { delete static_cast<RawStatisticsSample*>(data); }

    bool getKey(
        void* data, eprosima::fastrtps::rtps::InstanceHandle_t* handle, bool) override {
        if (!handle) return false;
        std::memset(handle->value, 0, sizeof(handle->value));
        const auto* sample = static_cast<const RawStatisticsSample*>(data);
        if (!sample || sample->bytes.empty()) return true;
        // Deterministic 128-bit FNV-1a mix for reader history instance keying.
        std::uint64_t h1 = 14695981039346656037ULL;
        std::uint64_t h2 = 1099511628211ULL;
        for (const std::uint8_t b : sample->bytes) {
            h1 ^= b;
            h1 *= 1099511628211ULL;
            h2 = (h2 * 1315423911ULL) ^ b;
        }
        std::memcpy(handle->value, &h1, sizeof(h1));
        std::memcpy(handle->value + 8, &h2, sizeof(h2));
        return true;
    }

    bool is_bounded() const override { return false; }
    bool is_plain() const override { return false; }
    bool construct_sample(void*) const override { return false; }
};

}  // namespace

class ObservabilityRuntime::StatsReaderListener final
    : public eprosima::fastdds::dds::DataReaderListener {
public:
    StatsReaderListener(std::weak_ptr<ObservabilityRuntime> runtime, std::string topic_name)
    : runtime_(std::move(runtime)), topic_name_(std::move(topic_name)) {}

    void activate() noexcept { active_.store(true, std::memory_order_release); }

    void close_and_drain() noexcept {
        active_.store(false, std::memory_order_release);
        std::unique_lock<std::mutex> lock(mutex_);
        accepting_ = false;
        cv_.wait(lock, [&] { return in_flight_ == 0; });
    }

    void on_data_available(eprosima::fastdds::dds::DataReader* reader) override {
        if (!reader || !active_.load(std::memory_order_acquire)) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!accepting_) return;
            ++in_flight_;
        }
        try {
            if (auto runtime = runtime_.lock()) {
                RawStatisticsSample sample;
                eprosima::fastdds::dds::SampleInfo info;
                constexpr std::size_t kMaxBatch = 128;
                for (std::size_t i = 0; i < kMaxBatch; ++i) {
                    if (!active_.load(std::memory_order_acquire)) break;
                    sample.bytes.clear();
                    const auto ret = reader->take_next_sample(&sample, &info);
                    if (ret != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) break;
                    if (!info.valid_data || sample.bytes.empty()) continue;
                    runtime->ingest_raw_statistics_payload(
                        topic_name_, sample.bytes.data(), sample.bytes.size(), sample.encapsulation,
                        steady_now());
                }
            }
        } catch (...) {
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (--in_flight_ == 0) cv_.notify_all();
        }
    }

private:
    std::weak_ptr<ObservabilityRuntime> runtime_;
    std::string topic_name_;
    std::atomic<bool> active_{false};
    std::mutex mutex_;
    std::condition_variable cv_;
    bool accepting_{true};
    std::size_t in_flight_{0};
};

bool native_statistics_supported() noexcept {
#ifdef FASTDDS_STATISTICS
    return true;
#else
    return false;
#endif
}

Result<void> validate_observability_options(const ObservabilityOptions& options) {
    if ((options.metrics.bits() & ~MetricKindMask::all().bits()) != 0U) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "ObservabilityOptions contains unknown metric bits"));
    }
    if (options.history_duration.count() <= 0) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument, "ObservabilityOptions::history_duration must be positive"));
    }
    if (options.stale_after.count() <= 0) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument, "ObservabilityOptions::stale_after must be positive"));
    }
    if (options.stale_after > options.history_duration) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "ObservabilityOptions::stale_after must not exceed history_duration"));
    }
    if (options.max_series == 0 || options.max_samples_per_series == 0 ||
        options.max_query_bins == 0 || options.max_query_workspace_bytes == 0) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument, "All ObservabilityOptions capacity limits must be positive"));
    }
    if (options.max_series > kMaxTotalRetainedStatisticsSamples / options.max_samples_per_series) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "ObservabilityOptions max_series * max_samples_per_series exceeds 65536 limit"));
    }
    return Result<void>::success();
}

void apply_local_statistics_qos(
    eprosima::fastdds::dds::DomainParticipantQos& qos, const ObservabilityOptions& options) {
    if (!native_statistics_supported() || !options.publish_local_statistics ||
        options.metrics.empty()) {
        return;
    }
    std::unordered_set<std::string> seen;
    std::string alias_list;
    for (std::size_t i = 0; i < kMetricKindCount; ++i) {
        const auto& spec = kMetricSpecs[i];
        if (!options.metrics.contains(spec.kind)) continue;
        if (!seen.insert(spec.property_alias).second) continue;
        if (!alias_list.empty()) alias_list.push_back(';');
        alias_list.append(spec.property_alias);
    }
    if (!alias_list.empty()) {
        qos.properties().properties().emplace_back("fastdds.statistics", alias_list);
    }
}

Result<LocatorKey> locator_key_from_rtps(const eprosima::fastrtps::rtps::Locator_t& locator) {
    std::array<std::uint8_t, 16> addr{};
    std::memcpy(addr.data(), locator.address, sizeof(addr));
    return locator_key_from_raw(locator.kind, locator.port, addr);
}

ObservabilityRuntime::LocatorOrderKey ObservabilityRuntime::LocatorOrderKey::from(
    const LocatorKey& key) noexcept {
    LocatorOrderKey out;
    if (key.valid()) {
        out.kind = key.kind();
        out.address = key.address();
        out.port = key.port();
        out.opaque_kind = key.opaque_kind();
    }
    return out;
}

bool ObservabilityRuntime::LocatorOrderKey::operator<(const LocatorOrderKey& other) const noexcept {
    return std::tie(kind, address, port, opaque_kind) <
           std::tie(other.kind, other.address, other.port, other.opaque_kind);
}

bool ObservabilityRuntime::LocatorOrderKey::operator==(
    const LocatorOrderKey& other) const noexcept {
    return std::tie(kind, address, port, opaque_kind) ==
           std::tie(other.kind, other.address, other.port, other.opaque_kind);
}

ObservabilityRuntime::TargetOrderKey ObservabilityRuntime::TargetOrderKey::from(
    const MetricTarget& t) noexcept {
    TargetOrderKey out;
    out.kind = t.kind();
    out.source = t.source().data;
    out.has_target = t.has_target();
    if (t.has_target()) out.target = t.target().data;
    out.has_locator = t.has_locator();
    if (t.has_locator()) out.locator = LocatorOrderKey::from(t.locator());
    return out;
}

bool ObservabilityRuntime::TargetOrderKey::operator<(const TargetOrderKey& other) const noexcept {
    return std::tie(kind, source, has_target, target, has_locator, locator) <
           std::tie(
               other.kind, other.source, other.has_target, other.target, other.has_locator,
               other.locator);
}

bool ObservabilityRuntime::SeriesKey::operator<(const SeriesKey& other) const noexcept {
    return std::tie(kind, target) < std::tie(other.kind, other.target);
}

ObservabilityRuntime::ObservabilityRuntime(
    std::uint64_t context_id, const ObservabilityOptions& options, RuntimeMode runtime_mode,
    std::shared_ptr<ExtensionRuntime> extension_runtime,
    std::shared_ptr<DiscoveryGraph> discovery_graph)
: context_id_(context_id),
  options_(options),
  runtime_mode_(runtime_mode),
  extension_runtime_(std::move(extension_runtime)),
  discovery_graph_(std::move(discovery_graph)) {}

ObservabilityRuntime::~ObservabilityRuntime() noexcept { stop_and_drain(); }

void ObservabilityRuntime::start_collector(
    eprosima::fastdds::dds::DomainParticipantFactory* factory,
    std::uint32_t domain_id,
    const eprosima::fastdds::dds::DomainParticipantQos& base_qos,
    const Gid& local_participant_gid,
    const std::vector<LocatorKey>& local_locators) noexcept {
    try {
        if (!local_locators.empty()) {
            observe_participant_locators(local_participant_gid, local_locators, false);
        }
        if (!native_statistics_supported() || !options_.collect_native_statistics ||
            options_.metrics.empty() || factory == nullptr) {
            return;
        }
        std::lock_guard<std::mutex> lock(collector_mutex_);
        if (collector_started_ || collector_stopped_) return;
        collector_started_ = true;

        auto monitor_qos = base_qos;
        monitor_qos.name("dcl_stats_monitor_" + std::to_string(context_id_));
        monitor_qos.wire_protocol().builtin.typelookup_config.use_client = false;
        monitor_qos.wire_protocol().builtin.typelookup_config.use_server = false;
        auto& props = monitor_qos.properties().properties();
        props.erase(
            std::remove_if(
                props.begin(), props.end(),
                [](const auto& p) { return p.name() == "fastdds.statistics"; }),
            props.end());

        auto* participant = factory->create_participant(domain_id, monitor_qos, nullptr);
        if (!participant) return;
        auto* subscriber = participant->create_subscriber(
            eprosima::fastdds::dds::SUBSCRIBER_QOS_DEFAULT);
        if (!subscriber) {
            participant->delete_contained_entities();
            factory->delete_participant(participant);
            return;
        }

        factory_ = factory;
        monitor_participant_ = participant;
        monitor_subscriber_ = subscriber;

        std::unordered_set<std::string> registered_types;
        std::unordered_set<std::string> subscribed_topics;

        eprosima::fastdds::dds::DataReaderQos reader_qos =
            eprosima::fastdds::dds::DATAREADER_QOS_DEFAULT;
        reader_qos.reliability().kind = eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS;
        reader_qos.durability().kind = eprosima::fastdds::dds::TRANSIENT_LOCAL_DURABILITY_QOS;
        reader_qos.history().kind = eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS;
        reader_qos.history().depth = static_cast<std::int32_t>(
            std::min<std::size_t>(100, std::max<std::size_t>(1, options_.max_samples_per_series)));
        reader_qos.endpoint().history_memory_policy =
            eprosima::fastrtps::rtps::PREALLOCATED_WITH_REALLOC_MEMORY_MODE;

        for (std::size_t i = 0; i < kMetricKindCount; ++i) {
            const auto& spec = kMetricSpecs[i];
            if (!options_.metrics.contains(spec.kind)) continue;
            if (!subscribed_topics.insert(spec.topic_name).second) continue;

            if (registered_types.insert(spec.wire_type_name).second) {
                eprosima::fastdds::dds::TypeSupport ts(
                    new StatisticsRawTopicDataType(spec.wire_type_name));
                if (participant->register_type(ts, spec.wire_type_name) !=
                    eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                    continue;
                }
            }

            auto* topic = participant->create_topic(
                spec.topic_name, spec.wire_type_name, eprosima::fastdds::dds::TOPIC_QOS_DEFAULT);
            if (!topic) continue;

            auto listener = std::make_unique<StatsReaderListener>(
                weak_from_this(), std::string(spec.topic_name));
            listener->activate();
            auto* reader = subscriber->create_datareader(topic, reader_qos, listener.get());
            if (!reader) {
                listener->close_and_drain();
                participant->delete_topic(topic);
                continue;
            }
            ReaderSlot slot;
            slot.topic_name = spec.topic_name;
            slot.topic = topic;
            slot.reader = reader;
            slot.listener = std::move(listener);
            reader_slots_.push_back(std::move(slot));
        }

        collector_active_ = !reader_slots_.empty();
    } catch (...) {
        // Collection setup failure must never break Context communication.
    }
}

void ObservabilityRuntime::stop_and_drain() noexcept {
    std::lock_guard<std::mutex> lock(collector_mutex_);
    if (collector_stopped_) return;
    collector_stopped_ = true;
    collector_active_ = false;

    for (auto& slot : reader_slots_) {
        if (slot.reader) {
            try {
                slot.reader->set_listener(nullptr);
            } catch (...) {
            }
        }
        if (slot.listener) {
            slot.listener->close_and_drain();
        }
    }
    if (monitor_participant_ && factory_) {
        try {
            monitor_participant_->delete_contained_entities();
            factory_->delete_participant(monitor_participant_);
        } catch (...) {
        }
    }
    reader_slots_.clear();
    monitor_subscriber_ = nullptr;
    monitor_participant_ = nullptr;
    factory_ = nullptr;
}

void ObservabilityRuntime::observe_participant_locators(
    const Gid& participant_gid, const std::vector<LocatorKey>& locators, bool removed) noexcept {
    try {
        std::lock_guard<std::mutex> lock(locator_mutex_);
        if (removed) {
            for (auto it = locator_to_participant_.begin(); it != locator_to_participant_.end();) {
                if (it->second == participant_gid) {
                    it = locator_to_participant_.erase(it);
                } else {
                    ++it;
                }
            }
            return;
        }
        for (const auto& loc : locators) {
            if (!loc.valid()) continue;
            locator_to_participant_[LocatorOrderKey::from(loc)] = participant_gid;
        }
    } catch (...) {
    }
}

std::optional<Gid> ObservabilityRuntime::resolve_participant_for_locator(
    const LocatorKey& locator) const noexcept {
    if (!locator.valid()) return std::nullopt;
    std::lock_guard<std::mutex> lock(locator_mutex_);
    const auto it = locator_to_participant_.find(LocatorOrderKey::from(locator));
    if (it == locator_to_participant_.end()) return std::nullopt;
    return it->second;
}

void ObservabilityRuntime::trim_series_locked(SeriesEntry& entry, SteadyTimePoint now) noexcept {
    const std::int64_t cutoff = now.nanoseconds - options_.history_duration.count();
    while (entry.samples.size() > options_.max_samples_per_series) {
        entry.samples.pop_front();
    }
    while (!entry.samples.empty() && entry.samples.front().observed_at.nanoseconds < cutoff) {
        entry.samples.pop_front();
    }
}

bool ObservabilityRuntime::ingest_sample(
    MetricKind kind, const MetricTarget& target, const MetricValue& value,
    SteadyTimePoint observed_at) noexcept {
    try {
        const auto* spec = find_metric_spec(kind);
        if (!spec || !target.valid() || target.kind() != spec->target_kind || !value.valid() ||
            value.kind() != spec->value_kind || value.unit() != spec->unit) {
            if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
            return false;
        }
        if (value.kind() == MetricValueKind::Float64) {
            const auto fv = value.as_float64();
            if (!fv || !std::isfinite(fv.value())) {
                if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
                return false;
            }
        }
        if (extension_runtime_) extension_runtime_->note_statistics_sample_received();

        const SeriesKey key{kind, TargetOrderKey::from(target)};
        std::lock_guard<std::mutex> lock(store_mutex_);
        auto it = series_.find(key);
        if (it == series_.end()) {
            if (series_.size() >= options_.max_series) {
                // Evict the oldest stale series if no active query pins the store.
                if (active_queries_ == 0) {
                    const std::int64_t stale_cutoff =
                        observed_at.nanoseconds - options_.stale_after.count();
                    auto victim = series_.end();
                    for (auto cand = series_.begin(); cand != series_.end(); ++cand) {
                        if (cand->second.last_observed_at.nanoseconds < stale_cutoff) {
                            if (victim == series_.end() ||
                                cand->second.last_observed_at.nanoseconds <
                                    victim->second.last_observed_at.nanoseconds) {
                                victim = cand;
                            }
                        }
                    }
                    if (victim != series_.end()) {
                        series_.erase(victim);
                    }
                }
                if (series_.size() >= options_.max_series) {
                    if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
                    return false;
                }
            }
            SeriesEntry entry;
            entry.target = target;
            auto inserted = series_.emplace(key, std::move(entry));
            it = inserted.first;
        }

        auto& entry = it->second;
        MetricSample sample;
        sample.kind = kind;
        sample.target = target;
        sample.value = value;
        sample.observed_at = observed_at;
        entry.samples.push_back(std::move(sample));
        if (!entry.ever_had_sample ||
            observed_at.nanoseconds > entry.last_observed_at.nanoseconds) {
            entry.last_observed_at = observed_at;
        }
        entry.ever_had_sample = true;
        trim_series_locked(entry, observed_at);
        if (extension_runtime_) {
            extension_runtime_->note_metric_series_count(series_.size());
        }
        return true;
    } catch (...) {
        if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
        return false;
    }
}

void ObservabilityRuntime::ingest_raw_statistics_payload(
    std::string_view topic_name, const std::uint8_t* bytes, std::size_t size,
    std::uint16_t encapsulation, SteadyTimePoint observed_at) noexcept {
    try {
        const std::uint8_t* body = nullptr;
        std::size_t body_size = 0;
        bool little_endian = true;
        bool xcdr2 = false;
        if (!parse_encapsulation(
                bytes, size, encapsulation, body, body_size, little_endian, xcdr2)) {
            if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
            return;
        }
        StatsCdrReader reader(body, body_size, little_endian, xcdr2);
        StatsCdrReader::StructScope top;
        if (!reader.enter_struct(top)) {
            if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
            return;
        }

        if (topic_name == eprosima::fastdds::statistics::HISTORY_LATENCY_TOPIC) {
            Gid writer_gid{};
            Gid reader_gid{};
            float data = 0.0f;
            if (!reader.read_guid(writer_gid) || !reader.read_guid(reader_gid) ||
                !reader.read_f32(data)) {
                if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
                return;
            }
            auto target = MetricTarget::endpoint_pair(writer_gid, reader_gid);
            if (!target) {
                if (extension_runtime_) extension_runtime_->note_statistics_unmapped_sample();
                return;
            }
            ingest_sample(
                MetricKind::HistoryLatency, target.value(),
                detail::MetricValueAccess::make_float64(
                    static_cast<double>(data), MetricUnit::Nanoseconds),
                observed_at);
            return;
        }

        if (topic_name == eprosima::fastdds::statistics::NETWORK_LATENCY_TOPIC) {
            LocatorKey src_loc;
            LocatorKey dst_loc;
            float data = 0.0f;
            if (!reader.read_locator(src_loc) || !reader.read_locator(dst_loc) ||
                !reader.read_f32(data)) {
                if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
                return;
            }
            const auto participant_gid = resolve_participant_for_locator(src_loc);
            if (!participant_gid) {
                if (extension_runtime_) extension_runtime_->note_statistics_unmapped_sample();
                return;
            }
            auto target = MetricTarget::participant_locator(*participant_gid, dst_loc);
            if (!target) {
                if (extension_runtime_) extension_runtime_->note_statistics_unmapped_sample();
                return;
            }
            ingest_sample(
                MetricKind::NetworkLatency, target.value(),
                detail::MetricValueAccess::make_float64(
                    static_cast<double>(data), MetricUnit::Nanoseconds),
                observed_at);
            return;
        }

        if (topic_name == eprosima::fastdds::statistics::PUBLICATION_THROUGHPUT_TOPIC ||
            topic_name == eprosima::fastdds::statistics::SUBSCRIPTION_THROUGHPUT_TOPIC) {
            Gid guid{};
            float data = 0.0f;
            if (!reader.read_guid(guid) || !reader.read_f32(data)) {
                if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
                return;
            }
            const bool is_pub =
                (topic_name == eprosima::fastdds::statistics::PUBLICATION_THROUGHPUT_TOPIC);
            auto target = is_pub ? MetricTarget::writer(guid) : MetricTarget::reader(guid);
            if (!target) {
                if (extension_runtime_) extension_runtime_->note_statistics_unmapped_sample();
                return;
            }
            ingest_sample(
                is_pub ? MetricKind::PublicationThroughput : MetricKind::SubscriptionThroughput,
                target.value(),
                detail::MetricValueAccess::make_float64(
                    static_cast<double>(data), MetricUnit::BytesPerSecond),
                observed_at);
            return;
        }

        if (topic_name == eprosima::fastdds::statistics::RTPS_SENT_TOPIC ||
            topic_name == eprosima::fastdds::statistics::RTPS_LOST_TOPIC) {
            Gid src_guid{};
            LocatorKey dst_loc;
            std::uint64_t packet_count = 0;
            std::uint64_t byte_count = 0;
            std::uint16_t byte_mag_raw = 0;
            if (!reader.read_guid(src_guid) || !reader.read_locator(dst_loc) ||
                !reader.read_u64(packet_count) || !reader.read_u64(byte_count) ||
                !reader.read_u16(byte_mag_raw)) {
                if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
                return;
            }
            const Gid participant_gid = participant_gid_from_entity_gid(src_guid);
            auto target = MetricTarget::participant_locator(participant_gid, dst_loc);
            if (!target) {
                if (extension_runtime_) extension_runtime_->note_statistics_unmapped_sample();
                return;
            }
            const bool is_sent = (topic_name == eprosima::fastdds::statistics::RTPS_SENT_TOPIC);
            const MetricKind pkt_kind =
                is_sent ? MetricKind::RtpsPacketsSent : MetricKind::RtpsPacketsLost;
            const MetricKind byte_kind =
                is_sent ? MetricKind::RtpsBytesSent : MetricKind::RtpsBytesLost;
            if (options_.metrics.contains(pkt_kind)) {
                ingest_sample(
                    pkt_kind, target.value(),
                    detail::MetricValueAccess::make_uint64(packet_count, MetricUnit::Count),
                    observed_at);
            }
            if (options_.metrics.contains(byte_kind)) {
                ingest_sample(
                    byte_kind, target.value(),
                    detail::MetricValueAccess::make_uint64(byte_count, MetricUnit::Bytes),
                    observed_at);
            }
            return;
        }

        if (topic_name == eprosima::fastdds::statistics::DISCOVERY_TOPIC) {
            Gid local_participant{};
            Gid remote_entity{};
            std::uint64_t discovery_ns = 0;
            if (!reader.read_guid(local_participant) || !reader.read_guid(remote_entity) ||
                !reader.read_u64(discovery_ns)) {
                if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
                return;
            }
            auto target = MetricTarget::discovery_pair(local_participant, remote_entity);
            if (!target) {
                if (extension_runtime_) extension_runtime_->note_statistics_unmapped_sample();
                return;
            }
            ingest_sample(
                MetricKind::DiscoveryTime, target.value(),
                detail::MetricValueAccess::make_float64(
                    static_cast<double>(discovery_ns), MetricUnit::Nanoseconds),
                observed_at);
            return;
        }

        if (topic_name == eprosima::fastdds::statistics::SAMPLE_DATAS_TOPIC) {
            Gid writer_guid{};
            std::uint64_t count = 0;
            if (!reader.read_sample_identity_writer_guid(writer_guid) ||
                !reader.read_u64(count)) {
                if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
                return;
            }
            auto target = MetricTarget::writer(writer_guid);
            if (!target) {
                if (extension_runtime_) extension_runtime_->note_statistics_unmapped_sample();
                return;
            }
            ingest_sample(
                MetricKind::SampleDataFragments, target.value(),
                detail::MetricValueAccess::make_uint64(count, MetricUnit::Count), observed_at);
            return;
        }

        // EntityCount family: ResentData, HeartbeatCount, AckNackCount, NackFragCount,
        // GapCount, DataCount, PdpPackets, EdpPackets.
        for (const auto& spec : kMetricSpecs) {
            if (spec.wire_type != StatsWireType::EntityCount) continue;
            if (topic_name != spec.topic_name) continue;
            Gid guid{};
            std::uint64_t count = 0;
            if (!reader.read_guid(guid) || !reader.read_u64(count)) {
                if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
                return;
            }
            Result<MetricTarget> target = Result<MetricTarget>::failure(
                Error(ErrorCode::InvalidArgument, "Unsupported EntityCount target kind"));
            if (spec.target_kind == MetricTargetKind::Writer) {
                target = MetricTarget::writer(guid);
            } else if (spec.target_kind == MetricTargetKind::Reader) {
                target = MetricTarget::reader(guid);
            } else if (spec.target_kind == MetricTargetKind::Participant) {
                target = MetricTarget::participant(participant_gid_from_entity_gid(guid));
            }
            if (!target) {
                if (extension_runtime_) extension_runtime_->note_statistics_unmapped_sample();
                return;
            }
            ingest_sample(
                spec.kind, target.value(),
                detail::MetricValueAccess::make_uint64(count, MetricUnit::Count), observed_at);
            return;
        }
    } catch (...) {
        if (extension_runtime_) extension_runtime_->note_statistics_sample_dropped();
    }
}

Result<std::vector<MetricTarget>> ObservabilityRuntime::metric_targets(MetricKind kind) const {
    const auto* spec = find_metric_spec(kind);
    if (!spec) {
        return Result<std::vector<MetricTarget>>::failure(
            Error(ErrorCode::InvalidArgument, "Invalid MetricKind"));
    }

    std::map<TargetOrderKey, MetricTarget> ordered;
    {
        std::lock_guard<std::mutex> lock(store_mutex_);
        for (const auto& [key, entry] : series_) {
            if (key.kind == kind && entry.target.valid()) {
                ordered.emplace(key.target, entry.target);
            }
        }
    }

    // If the metric is not enabled, return only any materialized targets (typically empty).
    std::vector<MetricTarget> out;
    out.reserve(ordered.size());
    for (auto& [_, target] : ordered) {
        out.push_back(std::move(target));
    }
    return Result<std::vector<MetricTarget>>::success(std::move(out));
}

Result<StatisticsSnapshot> ObservabilityRuntime::query_statistics(const MetricQuery& query) const {
    const auto* spec = find_metric_spec(query.kind);
    if (!spec) {
        return Result<StatisticsSnapshot>::failure(
            Error(ErrorCode::InvalidArgument, "Invalid MetricKind in MetricQuery"));
    }
    if (!query.target.valid() || query.target.kind() != spec->target_kind) {
        return Result<StatisticsSnapshot>::failure(Error(
            ErrorCode::InvalidArgument,
            "MetricQuery target is invalid or incompatible with MetricKind"));
    }
    if (query.window.count() <= 0) {
        return Result<StatisticsSnapshot>::failure(
            Error(ErrorCode::InvalidArgument, "MetricQuery window must be positive"));
    }
    if (!is_valid_aggregation(query.aggregation)) {
        return Result<StatisticsSnapshot>::failure(
            Error(ErrorCode::InvalidArgument, "Invalid MetricAggregation in MetricQuery"));
    }
    if (query.aggregation == MetricAggregation::Raw && query.bins != 0) {
        return Result<StatisticsSnapshot>::failure(
            Error(ErrorCode::InvalidArgument, "Raw aggregation requires bins == 0"));
    }
    if (query.aggregation == MetricAggregation::Latest && query.bins != 1) {
        return Result<StatisticsSnapshot>::failure(
            Error(ErrorCode::InvalidArgument, "Latest aggregation requires bins == 1"));
    }
    if (query.aggregation != MetricAggregation::Raw &&
        query.aggregation != MetricAggregation::Latest && query.bins < 1) {
        return Result<StatisticsSnapshot>::failure(
            Error(ErrorCode::InvalidArgument, "Requested aggregation requires bins >= 1"));
    }
    if (query.bins > options_.max_query_bins) {
        return Result<StatisticsSnapshot>::failure(
            Error(ErrorCode::ResourceExhausted, "MetricQuery bins exceeds max_query_bins"));
    }

    // Pre-check workspace budget before reserving snapshot buffers.
    const std::size_t bin_bytes =
        (query.bins > std::numeric_limits<std::size_t>::max() / sizeof(MetricBin))
            ? std::numeric_limits<std::size_t>::max()
            : query.bins * sizeof(MetricBin);
    if (bin_bytes > options_.max_query_workspace_bytes) {
        return Result<StatisticsSnapshot>::failure(Error(
            ErrorCode::ResourceExhausted,
            "MetricQuery bin workspace exceeds max_query_workspace_bytes"));
    }

    const SteadyTimePoint query_end = steady_now();
    const SteadyTimePoint query_begin{query_end.nanoseconds - query.window.count()};

    StatisticsSnapshot snapshot;
    snapshot.kind = query.kind;
    snapshot.target = query.target;
    snapshot.aggregation = query.aggregation;
    snapshot.window_begin = query_begin;
    snapshot.window_end = query_end;

    if (!options_.collect_native_statistics || !options_.metrics.contains(query.kind)) {
        snapshot.availability = MetricAvailability::NotEnabled;
        snapshot.diagnostic = "Local statistics collector is not enabled for this MetricKind";
        return Result<StatisticsSnapshot>::success(std::move(snapshot));
    }

    // Copy matching samples under store_mutex_ while pinning against stale GC.
    std::vector<MetricSample> window_samples;
    bool ever_had_sample = false;
    SteadyTimePoint last_observed_at{0};
    {
        std::unique_lock<std::mutex> lock(store_mutex_);
        ++active_queries_;
        const SeriesKey key{query.kind, TargetOrderKey::from(query.target)};
        const auto it = series_.find(key);
        if (it != series_.end() && it->second.ever_had_sample) {
            ever_had_sample = true;
            last_observed_at = it->second.last_observed_at;
            const std::size_t max_retained_copy =
                options_.max_series * options_.max_samples_per_series;
            const std::size_t remaining_workspace =
                options_.max_query_workspace_bytes - bin_bytes;
            const std::size_t max_samples_by_workspace =
                remaining_workspace / sizeof(MetricSample);
            const std::size_t sample_cap =
                std::min<std::size_t>(max_retained_copy, max_samples_by_workspace);
            for (const auto& s : it->second.samples) {
                if (s.observed_at.nanoseconds >= query_begin.nanoseconds &&
                    s.observed_at.nanoseconds <= query_end.nanoseconds) {
                    if (window_samples.size() >= sample_cap) {
                        --active_queries_;
                        return Result<StatisticsSnapshot>::failure(Error(
                            ErrorCode::ResourceExhausted,
                            "MetricQuery sample workspace exceeds max_query_workspace_bytes"));
                    }
                    window_samples.push_back(s);
                }
            }
        }
        --active_queries_;
    }

    if (!ever_had_sample) {
        if (!native_statistics_supported()) {
            if (extension_runtime_) extension_runtime_->note_statistics_unsupported_query();
            snapshot.availability = MetricAvailability::Unsupported;
            snapshot.diagnostic =
                "Linked Fast DDS library was built without FASTDDS_STATISTICS support";
            return Result<StatisticsSnapshot>::success(std::move(snapshot));
        }
        snapshot.availability = MetricAvailability::InsufficientData;
        snapshot.diagnostic = "No statistics samples have been observed for the requested target";
        return Result<StatisticsSnapshot>::success(std::move(snapshot));
    }

    std::stable_sort(
        window_samples.begin(), window_samples.end(),
        [](const MetricSample& a, const MetricSample& b) {
            return a.observed_at.nanoseconds < b.observed_at.nanoseconds;
        });

    const bool is_stale =
        (query_end.nanoseconds - last_observed_at.nanoseconds) > options_.stale_after.count();

    if (window_samples.empty()) {
        snapshot.availability =
            is_stale ? MetricAvailability::Stale : MetricAvailability::InsufficientData;
        snapshot.diagnostic =
            is_stale ? "Last observed statistics sample exceeded stale_after"
                     : "No statistics samples fell within the requested query window";
        return Result<StatisticsSnapshot>::success(std::move(snapshot));
    }

    snapshot.availability = is_stale ? MetricAvailability::Stale : MetricAvailability::Available;
    if (is_stale) {
        snapshot.diagnostic = "Last observed statistics sample exceeded stale_after";
    }

    if (query.aggregation == MetricAggregation::Raw) {
        snapshot.raw_samples = std::move(window_samples);
        return Result<StatisticsSnapshot>::success(std::move(snapshot));
    }

    if (query.aggregation == MetricAggregation::Latest) {
        MetricBin bin;
        bin.begin = query_begin;
        bin.end = query_end;
        bin.has_value = true;
        bin.value = window_samples.back().value;
        bin.source_sample_count = static_cast<std::uint64_t>(window_samples.size());
        snapshot.bins.push_back(std::move(bin));
        return Result<StatisticsSnapshot>::success(std::move(snapshot));
    }

    // Count / Mean / Min / Max across query.bins equal sub-intervals.
    const auto mul_div_u64 = [](std::uint64_t a, std::uint64_t b, std::uint64_t d) -> std::uint64_t {
        // Portable exact (a * b) / d without overflow or GNU __int128.
        const std::uint64_t q = a / d;
        const std::uint64_t r = a % d;
        // For typical window_ns * bins, double fallback handles huge products safely.
        if (r == 0 || b <= std::numeric_limits<std::uint64_t>::max() / r) {
            return q * b + (r * b) / d;
        }
        return static_cast<std::uint64_t>(
            (static_cast<long double>(a) * static_cast<long double>(b)) /
            static_cast<long double>(d));
    };

    snapshot.bins.reserve(query.bins);
    const std::int64_t window_ns = query.window.count();
    for (std::size_t i = 0; i < query.bins; ++i) {
        MetricBin bin;
        const auto offset_begin = static_cast<std::int64_t>(mul_div_u64(
            static_cast<std::uint64_t>(window_ns), static_cast<std::uint64_t>(i),
            static_cast<std::uint64_t>(query.bins)));
        const auto offset_end = static_cast<std::int64_t>(mul_div_u64(
            static_cast<std::uint64_t>(window_ns), static_cast<std::uint64_t>(i + 1),
            static_cast<std::uint64_t>(query.bins)));
        bin.begin = SteadyTimePoint{query_begin.nanoseconds + offset_begin};
        bin.end = SteadyTimePoint{query_begin.nanoseconds + offset_end};
        snapshot.bins.push_back(std::move(bin));
    }

    // Bucket samples into bins.
    std::vector<std::vector<const MetricSample*>> buckets(query.bins);
    for (const auto& sample : window_samples) {
        const std::int64_t rel = sample.observed_at.nanoseconds - query_begin.nanoseconds;
        std::size_t idx = 0;
        if (rel >= window_ns) {
            idx = query.bins - 1;
        } else if (rel > 0) {
            idx = static_cast<std::size_t>(mul_div_u64(
                static_cast<std::uint64_t>(rel), static_cast<std::uint64_t>(query.bins),
                static_cast<std::uint64_t>(window_ns)));
            if (idx >= query.bins) idx = query.bins - 1;
        }
        buckets[idx].push_back(&sample);
    }

    for (std::size_t i = 0; i < query.bins; ++i) {
        const auto& bucket = buckets[i];
        auto& bin = snapshot.bins[i];
        if (bucket.empty()) {
            bin.has_value = false;
            bin.source_sample_count = 0;
            continue;
        }
        bin.has_value = true;
        bin.source_sample_count = static_cast<std::uint64_t>(bucket.size());

        if (query.aggregation == MetricAggregation::Count) {
            bin.value = detail::MetricValueAccess::make_uint64(
                static_cast<std::uint64_t>(bucket.size()), MetricUnit::Count);
            continue;
        }

        if (spec->value_kind == MetricValueKind::Float64) {
            double sum = 0.0;
            double min_v = std::numeric_limits<double>::infinity();
            double max_v = -std::numeric_limits<double>::infinity();
            for (const auto* s : bucket) {
                const double v = s->value.as_float64().value();
                sum += v;
                if (v < min_v) min_v = v;
                if (v > max_v) max_v = v;
            }
            double agg_v = 0.0;
            if (query.aggregation == MetricAggregation::Mean) {
                agg_v = sum / static_cast<double>(bucket.size());
            } else if (query.aggregation == MetricAggregation::Min) {
                agg_v = min_v;
            } else {
                agg_v = max_v;
            }
            bin.value = detail::MetricValueAccess::make_float64(agg_v, spec->unit);
        } else {
            double sum = 0.0;
            std::uint64_t min_v = std::numeric_limits<std::uint64_t>::max();
            std::uint64_t max_v = 0;
            for (const auto* s : bucket) {
                const std::uint64_t v = s->value.as_uint64().value();
                sum += static_cast<double>(v);
                if (v < min_v) min_v = v;
                if (v > max_v) max_v = v;
            }
            if (query.aggregation == MetricAggregation::Mean) {
                bin.value = detail::MetricValueAccess::make_float64(
                    sum / static_cast<double>(bucket.size()), spec->unit);
            } else if (query.aggregation == MetricAggregation::Min) {
                bin.value = detail::MetricValueAccess::make_uint64(min_v, spec->unit);
            } else {
                bin.value = detail::MetricValueAccess::make_uint64(max_v, spec->unit);
            }
        }
    }

    return Result<StatisticsSnapshot>::success(std::move(snapshot));
}

}  // namespace dmw::impl
