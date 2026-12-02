#ifndef DMW_IMPL__OBSERVABILITY_RUNTIME_HPP_
#define DMW_IMPL__OBSERVABILITY_RUNTIME_HPP_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/domain/qos/DomainParticipantQos.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/DataReaderListener.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/topic/Topic.hpp>
#include <fastdds/rtps/common/Locator.h>

#include "dmw/observability.hpp"
#include "dmw/result.hpp"
#include "dmw/runtime_mode.hpp"
#include "impl/discovery_graph.hpp"
#include "impl/extension_runtime.hpp"

namespace dmw::impl {

inline constexpr std::size_t kMaxTotalRetainedStatisticsSamples = 65536;

/// Returns true iff the linked Fast DDS build has FASTDDS_STATISTICS enabled.
bool native_statistics_supported() noexcept;

/// Validate ObservabilityOptions before Context creation.
Result<void> validate_observability_options(const ObservabilityOptions& options);

/// Apply Participant PropertyPolicy "fastdds.statistics" before participant enable
/// when publish_local_statistics is requested and native statistics are supported.
void apply_local_statistics_qos(
    eprosima::fastdds::dds::DomainParticipantQos& qos,
    const ObservabilityOptions& options);

/// Convert a Fast DDS RTPS Locator_t into a canonical DMW LocatorKey.
Result<LocatorKey> locator_key_from_rtps(const eprosima::fastrtps::rtps::Locator_t& locator);

class ObservabilityRuntime : public std::enable_shared_from_this<ObservabilityRuntime> {
public:
    ObservabilityRuntime(
        std::uint64_t context_id,
        const ObservabilityOptions& options,
        RuntimeMode runtime_mode,
        std::shared_ptr<ExtensionRuntime> extension_runtime,
        std::shared_ptr<DiscoveryGraph> discovery_graph);

    ~ObservabilityRuntime() noexcept;

    ObservabilityRuntime(const ObservabilityRuntime&) = delete;
    ObservabilityRuntime& operator=(const ObservabilityRuntime&) = delete;

    const ObservabilityOptions& options() const noexcept { return options_; }

    /// Start internal Fast DDS statistics DataReaders if requested and supported.
    /// Failure to start collection never fails ordinary Context communication.
    void start_collector(
        eprosima::fastdds::dds::DomainParticipantFactory* factory,
        std::uint32_t domain_id,
        const eprosima::fastdds::dds::DomainParticipantQos& base_qos,
        const Gid& local_participant_gid,
        const std::vector<LocatorKey>& local_locators) noexcept;

    /// Stop and drain internal statistics listeners and delete monitor entities.
    /// Retains the materialized BoundedMetricStore for post-shutdown queries.
    void stop_and_drain() noexcept;

    /// Update locator->participant mapping from participant discovery.
    void observe_participant_locators(
        const Gid& participant_gid,
        const std::vector<LocatorKey>& locators,
        bool removed) noexcept;

    /// Return known queryable targets for `kind` in deterministic sorted order.
    Result<std::vector<MetricTarget>> metric_targets(MetricKind kind) const;

    /// Query bounded local statistics snapshot for `query`.
    Result<StatisticsSnapshot> query_statistics(const MetricQuery& query) const;

    /// Ingest a normalized metric sample into the BoundedMetricStore.
    /// Returns true if stored, false if dropped due to validation or capacity.
    bool ingest_sample(
        MetricKind kind,
        const MetricTarget& target,
        const MetricValue& value,
        SteadyTimePoint observed_at) noexcept;

    /// Ingest raw CDR payload bytes received from a Fast DDS statistics topic.
    void ingest_raw_statistics_payload(
        std::string_view topic_name,
        const std::uint8_t* bytes,
        std::size_t size,
        std::uint16_t encapsulation,
        SteadyTimePoint observed_at) noexcept;

private:
    class StatsReaderListener;

    struct LocatorOrderKey {
        LocatorKind kind{LocatorKind::Other};
        std::array<std::uint8_t, 16> address{};
        std::uint32_t port{0};
        std::int32_t opaque_kind{0};

        static LocatorOrderKey from(const LocatorKey& key) noexcept;
        bool operator<(const LocatorOrderKey& other) const noexcept;
        bool operator==(const LocatorOrderKey& other) const noexcept;
    };

    struct TargetOrderKey {
        MetricTargetKind kind{MetricTargetKind::Participant};
        std::array<std::uint8_t, 16> source{};
        bool has_target{false};
        std::array<std::uint8_t, 16> target{};
        bool has_locator{false};
        LocatorOrderKey locator{};

        static TargetOrderKey from(const MetricTarget& t) noexcept;
        bool operator<(const TargetOrderKey& other) const noexcept;
    };

    struct SeriesKey {
        MetricKind kind{MetricKind::HistoryLatency};
        TargetOrderKey target;

        bool operator<(const SeriesKey& other) const noexcept;
    };

    struct SeriesEntry {
        MetricTarget target;
        std::deque<MetricSample> samples;
        SteadyTimePoint last_observed_at{0};
        bool ever_had_sample{false};
    };

    struct ReaderSlot {
        std::string topic_name;
        eprosima::fastdds::dds::Topic* topic{nullptr};
        eprosima::fastdds::dds::DataReader* reader{nullptr};
        std::unique_ptr<StatsReaderListener> listener;
    };

    std::optional<Gid> resolve_participant_for_locator(const LocatorKey& locator) const noexcept;
    void trim_series_locked(SeriesEntry& entry, SteadyTimePoint now) noexcept;

    const std::uint64_t context_id_;
    const ObservabilityOptions options_;
    const RuntimeMode runtime_mode_;
    const std::shared_ptr<ExtensionRuntime> extension_runtime_;
    const std::shared_ptr<DiscoveryGraph> discovery_graph_;

    mutable std::mutex locator_mutex_;
    std::map<LocatorOrderKey, Gid> locator_to_participant_;

    mutable std::mutex store_mutex_;
    std::map<SeriesKey, SeriesEntry> series_;
    mutable std::size_t active_queries_{0};

    std::mutex collector_mutex_;
    bool collector_started_{false};
    bool collector_stopped_{false};
    bool collector_active_{false};
    eprosima::fastdds::dds::DomainParticipantFactory* factory_{nullptr};
    eprosima::fastdds::dds::DomainParticipant* monitor_participant_{nullptr};
    eprosima::fastdds::dds::Subscriber* monitor_subscriber_{nullptr};
    std::vector<ReaderSlot> reader_slots_;
};

}  // namespace dmw::impl

#endif  // DMW_IMPL__OBSERVABILITY_RUNTIME_HPP_
