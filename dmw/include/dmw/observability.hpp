#ifndef DMW_OBSERVABILITY_HPP_
#define DMW_OBSERVABILITY_HPP_

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "dmw/gid.hpp"
#include "dmw/result.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {

namespace detail {
class MetricValueAccess;
}  // namespace detail

enum class MetricKind : std::uint8_t {
    HistoryLatency = 0,
    NetworkLatency,
    PublicationThroughput,
    SubscriptionThroughput,
    RtpsPacketsSent,
    RtpsBytesSent,
    RtpsPacketsLost,
    RtpsBytesLost,
    ResentData,
    HeartbeatCount,
    AckNackCount,
    NackFragCount,
    GapCount,
    DataCount,
    PdpPackets,
    EdpPackets,
    DiscoveryTime,
    SampleDataFragments
};

inline constexpr std::size_t kMetricKindCount = 18;

class MetricKindMask {
public:
    constexpr MetricKindMask() noexcept = default;

    static constexpr MetricKindMask none() noexcept {
        return MetricKindMask(0);
    }

    static constexpr MetricKindMask all() noexcept {
        return MetricKindMask((std::uint64_t{1} << kMetricKindCount) - 1U);
    }

    constexpr bool empty() const noexcept { return bits_ == 0; }

    constexpr bool contains(MetricKind kind) const noexcept {
        return (bits_ & bit(kind)) != 0;
    }

    constexpr void enable(MetricKind kind) noexcept {
        bits_ |= bit(kind);
    }

    constexpr void disable(MetricKind kind) noexcept {
        bits_ &= ~bit(kind);
    }

    constexpr std::uint64_t bits() const noexcept { return bits_; }

private:
    explicit constexpr MetricKindMask(std::uint64_t bits) noexcept : bits_(bits) {}

    static constexpr std::uint64_t bit(MetricKind kind) noexcept {
        return std::uint64_t{1} << static_cast<std::uint8_t>(kind);
    }

    std::uint64_t bits_{0};
};

enum class LocatorKind {
    UdpV4,
    UdpV6,
    TcpV4,
    TcpV6,
    SharedMemory,
    Other
};

class DMW_PUBLIC LocatorKey {
public:
    LocatorKey() noexcept = default;

    static Result<LocatorKey> create(
        LocatorKind kind,
        const std::array<std::uint8_t, 16>& address,
        std::uint32_t port,
        std::int32_t opaque_kind = 0);

    bool valid() const noexcept;

    LocatorKind kind() const noexcept;

    const std::array<std::uint8_t, 16>& address() const noexcept;

    std::uint32_t port() const noexcept;

    std::int32_t opaque_kind() const noexcept;

    friend DMW_PUBLIC bool operator==(const LocatorKey& lhs, const LocatorKey& rhs) noexcept;

    friend bool operator!=(const LocatorKey& lhs, const LocatorKey& rhs) noexcept {
        return !(lhs == rhs);
    }

private:
    LocatorKey(
        LocatorKind kind,
        std::array<std::uint8_t, 16> address,
        std::uint32_t port,
        std::int32_t opaque_kind) noexcept
    : kind_(kind), address_(address), port_(port), opaque_kind_(opaque_kind), valid_(true) {}

    LocatorKind kind_{LocatorKind::Other};
    std::array<std::uint8_t, 16> address_{};
    std::uint32_t port_{0};
    std::int32_t opaque_kind_{0};
    bool valid_{false};
};

enum class MetricTargetKind {
    Participant,
    Writer,
    Reader,
    EndpointPair,
    ParticipantLocator,
    DiscoveryPair
};

class DMW_PUBLIC MetricTarget {
public:
    MetricTarget() noexcept = default;

    static Result<MetricTarget> participant(const Gid& participant_gid);

    static Result<MetricTarget> writer(const Gid& writer_gid);

    static Result<MetricTarget> reader(const Gid& reader_gid);

    static Result<MetricTarget> endpoint_pair(
        const Gid& writer_gid, const Gid& reader_gid);

    static Result<MetricTarget> participant_locator(
        const Gid& participant_gid, const LocatorKey& locator);

    static Result<MetricTarget> discovery_pair(
        const Gid& discoverer_participant_gid, const Gid& discovered_entity_gid);

    bool valid() const noexcept;

    MetricTargetKind kind() const noexcept;

    const Gid& source() const noexcept;

    bool has_target() const noexcept;

    const Gid& target() const noexcept;

    bool has_locator() const noexcept;

    const LocatorKey& locator() const noexcept;

private:
    MetricTargetKind kind_{MetricTargetKind::Participant};
    Gid source_{};
    Gid target_{};
    LocatorKey locator_{};
    bool has_target_{false};
    bool has_locator_{false};
    bool valid_{false};
};

struct SteadyTimePoint {
    std::int64_t nanoseconds{0};
};

enum class MetricAvailability {
    Available,
    NotEnabled,
    Unsupported,
    InsufficientData,
    Stale
};

enum class MetricValueKind {
    Float64,
    UInt64
};

enum class MetricUnit {
    Nanoseconds,
    BytesPerSecond,
    Count,
    Bytes
};

enum class MetricAggregation {
    Raw,
    Latest,
    Count,
    Mean,
    Min,
    Max
};

class DMW_PUBLIC MetricValue {
public:
    MetricValue() noexcept = default;

    bool valid() const noexcept;

    MetricValueKind kind() const noexcept;

    MetricUnit unit() const noexcept;

    Result<double> as_float64() const;

    Result<std::uint64_t> as_uint64() const;

private:
    friend class detail::MetricValueAccess;

    MetricValueKind kind_{MetricValueKind::UInt64};
    MetricUnit unit_{MetricUnit::Count};
    double float64_{0.0};
    std::uint64_t uint64_{0};
    bool valid_{false};
};

struct MetricSample {
    MetricKind kind{MetricKind::HistoryLatency};
    MetricTarget target;
    MetricValue value;
    SteadyTimePoint observed_at;
};

struct MetricBin {
    SteadyTimePoint begin;
    SteadyTimePoint end;
    bool has_value{false};
    MetricValue value;
    std::uint64_t source_sample_count{0};
};

struct StatisticsSnapshot {
    MetricAvailability availability{MetricAvailability::InsufficientData};
    MetricKind kind{MetricKind::HistoryLatency};
    MetricTarget target;
    MetricAggregation aggregation{MetricAggregation::Raw};
    SteadyTimePoint window_begin;
    SteadyTimePoint window_end;
    std::vector<MetricSample> raw_samples;
    std::vector<MetricBin> bins;
    std::string diagnostic;
};

struct MetricQuery {
    MetricKind kind{MetricKind::HistoryLatency};
    MetricTarget target;
    std::chrono::nanoseconds window{std::chrono::seconds(1)};
    MetricAggregation aggregation{MetricAggregation::Raw};
    std::size_t bins{0};
};

struct ObservabilityOptions {
    bool collect_native_statistics{false};
    bool publish_local_statistics{false};
    MetricKindMask metrics{};
    std::chrono::nanoseconds history_duration{std::chrono::seconds(60)};
    std::chrono::nanoseconds stale_after{std::chrono::seconds(10)};
    std::size_t max_series{256};
    std::size_t max_samples_per_series{256};
    std::size_t max_query_bins{1024};
    std::size_t max_query_workspace_bytes{16777216};
};

}  // namespace dmw

#endif  // DMW_OBSERVABILITY_HPP_
