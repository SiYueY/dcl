#ifndef DMW_IMPL__GRAPH_METADATA_HPP_
#define DMW_IMPL__GRAPH_METADATA_HPP_

#include "impl/entity_reservation.hpp"

#include <atomic>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/rtps/common/Guid.h>

#include "dmw/result.hpp"
#include "dmw/message_type.hpp"
#include "impl/topic.hpp"
#include "impl/logical_wait_observer.hpp"

namespace dmw::impl {

class Context;
class DiscoveryGraph;
class GraphMetadataListener;

/// DDS topic and type of the ROS 2 graph metadata transport.
///
/// DMW implements the wire contract itself so it never links a ROS 2 runtime
/// package; the names are frozen because interoperability depends on them.
inline constexpr const char* kGraphMetadataTopicName = "ros_discovery_info";
inline constexpr const char* kGraphMetadataTypeName =
    "rmw_dds_common::msg::dds_::ParticipantEntitiesInfo_";

/// `rmw_gid_t` as carried by rmw_dds_common.
///
/// The wire layout changed between ROS 2 generations: Humble uses `char[24]`
/// while Rolling/Jazzy use `char[16]`.  DMW cannot link a ROS 2 runtime package
/// to detect the peer, so the size is selected at build time from the Fast DDS
/// generation that ships with the target ROS 2 distribution (see
/// `DMW_RMW_GID_SIZE` in CMakeLists.txt).  The leading 16 octets always hold the
/// DDS GUID for a Fast DDS implementation, so GUID extraction is layout-neutral.
#ifndef DMW_RMW_GID_SIZE
#define DMW_RMW_GID_SIZE 16
#endif
inline constexpr std::size_t kRmwGidSize = DMW_RMW_GID_SIZE;
inline constexpr std::size_t kDdsGuidSize = 16;

struct RmwGid {
    std::array<std::uint8_t, kRmwGidSize> data{};
};

struct RmwNodeEntitiesInfo {
    std::string node_namespace;
    std::string node_name;
    std::vector<RmwGid> reader_gids;
    std::vector<RmwGid> writer_gids;
};

struct RmwParticipantEntitiesInfo {
    RmwGid gid;
    std::vector<RmwNodeEntitiesInfo> node_entities_info_seq;
};

/// Extract the leading DDS GUID bytes of one rmw Gid.
inline std::array<std::uint8_t, kDdsGuidSize> rmw_gid_to_guid(const RmwGid& gid) noexcept {
    std::array<std::uint8_t, kDdsGuidSize> guid{};
    for (std::size_t index = 0; index < kDdsGuidSize; ++index) guid[index] = gid.data[index];
    return guid;
}

/// True while the calling thread is folding remote metadata into the graph.
///
/// A remote snapshot never changes this participant's own Node/endpoint set, so
/// the transport must not republish because of it; this also keeps the metadata
/// writer out of the Fast DDS listener thread.
bool graph_metadata_remote_update_in_progress() noexcept;

/// Single-owner metadata publisher scheduler with steady exponential backoff.
///
/// Serializes all metadata publication onto one dedicated worker thread, wakes
/// immediately on newer local revisions, retries failed publishes on a steady
/// clock (`initial_backoff` doubling up to `max_backoff`) without requiring new
/// DDS traffic, never republishes an older revision after a newer one succeeds,
/// clears `degraded` on recovery, and joins cleanly on `stop()`.
class MetadataPublishOwner {
public:
    /// Callback receives the target revision and returns the revision actually
    /// published on success, or `std::nullopt` on failure.
    using PublishFn = std::function<std::optional<std::uint64_t>(std::uint64_t)>;

    explicit MetadataPublishOwner(
        PublishFn publish_fn,
        std::chrono::milliseconds initial_backoff = std::chrono::milliseconds(10),
        std::chrono::milliseconds max_backoff = std::chrono::milliseconds(1000))
    : publish_fn_(std::move(publish_fn)),
      initial_backoff_(initial_backoff),
      max_backoff_(max_backoff) {}

    ~MetadataPublishOwner() noexcept { stop(); }

    MetadataPublishOwner(const MetadataPublishOwner&) = delete;
    MetadataPublishOwner& operator=(const MetadataPublishOwner&) = delete;

    Result<void> start() {
        std::lock_guard lock(mutex_);
        if (started_ || stopped_) return Result<void>::success();
        try {
            worker_ = std::thread([this] { run(); });
        } catch (...) {
            return Result<void>::failure(Error(
                ErrorCode::ResourceExhausted,
                "Failed to start graph metadata publish worker thread"));
        }
        started_ = true;
        return Result<void>::success();
    }

    void notify_revision(std::uint64_t revision) noexcept {
        {
            std::lock_guard lock(mutex_);
            if (stopped_ || revision <= target_revision_) return;
            target_revision_ = revision;
            preempt_backoff_ = true;
        }
        cv_.notify_one();
    }

    void stop() noexcept {
        std::thread worker;
        {
            std::lock_guard lock(mutex_);
            stopped_ = true;
            if (worker_.joinable()) worker = std::move(worker_);
        }
        cv_.notify_all();
        if (worker.joinable()) worker.join();
    }

    bool degraded() const noexcept { return degraded_.load(std::memory_order_acquire); }

    std::uint64_t published_revision() const noexcept {
        std::lock_guard lock(mutex_);
        return published_revision_;
    }

private:
    void run() noexcept {
        auto current_backoff = initial_backoff_;
        std::unique_lock lock(mutex_);
        while (!stopped_) {
            if (target_revision_ <= published_revision_) {
                cv_.wait(lock, [this] {
                    return stopped_ || target_revision_ > published_revision_;
                });
                if (stopped_) break;
            }
            const auto attempt_revision = target_revision_;
            preempt_backoff_ = false;
            lock.unlock();

            std::optional<std::uint64_t> published;
            try {
                published = publish_fn_ ? publish_fn_(attempt_revision) : std::nullopt;
            } catch (...) {
                published = std::nullopt;
            }

            lock.lock();
            if (stopped_) break;
            if (published.has_value()) {
                const auto committed = std::max(attempt_revision, *published);
                if (committed > published_revision_) published_revision_ = committed;
                current_backoff = initial_backoff_;
                degraded_.store(false, std::memory_order_release);
                continue;
            }

            degraded_.store(true, std::memory_order_release);
            const auto delay = current_backoff;
            const auto doubled = current_backoff * 2;
            current_backoff = doubled > max_backoff_ ? max_backoff_ : doubled;
            if (preempt_backoff_ || target_revision_ > attempt_revision) {
                current_backoff = initial_backoff_;
                continue;
            }
            const auto deadline = std::chrono::steady_clock::now() + delay;
            cv_.wait_until(lock, deadline, [this, attempt_revision] {
                return stopped_ || preempt_backoff_ || target_revision_ > attempt_revision;
            });
            if (stopped_) break;
            if (preempt_backoff_ || target_revision_ > attempt_revision) {
                current_backoff = initial_backoff_;
            }
        }
    }

    PublishFn publish_fn_;
    std::chrono::milliseconds initial_backoff_;
    std::chrono::milliseconds max_backoff_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::thread worker_;
    bool started_{false};
    bool stopped_{false};
    bool preempt_backoff_{false};
    std::uint64_t target_revision_{0};
    std::uint64_t published_revision_{0};
    std::atomic<bool> degraded_{false};
};

/// Internal ROS 2 graph metadata transport.
///
/// Publishes the complete local participant snapshot on `ros_discovery_info`
/// and folds remote snapshots into the DiscoveryGraph.  The endpoints are
/// private: they are never exposed as user publishers/subscribers and never
/// appear in the public graph view.
class GraphMetadataTransport {
public:
    /// Create the transport, or return the Error of the failing step.
    static Result<std::shared_ptr<GraphMetadataTransport>> create(
        Context& context, const std::shared_ptr<DiscoveryGraph>& graph);

    ~GraphMetadataTransport() noexcept;

    /// Stop and join the single-owner publisher thread before teardown.
    void stop_publisher() noexcept;

    /// Synchronously detach and drain native access independently of shared
    /// wrapper references. Repeated calls join the same completed close.
    void close() noexcept;

    GraphMetadataTransport(const GraphMetadataTransport&) = delete;
    GraphMetadataTransport& operator=(const GraphMetadataTransport&) = delete;

    /// Schedule publication of the latest local Node/endpoint snapshot on the
    /// single-owner publisher thread.
    ///
    /// Failures mark the transport degraded, retry with steady exponential
    /// backoff, and never roll back committed local communication entities.
    void publish_local_snapshot() noexcept;

    /// Fold any pending remote metadata into the graph.
    ///
    /// Fast DDS delivers a TransientLocal peer snapshot as historical data at
    /// match time, which does not reliably raise DATA_AVAILABLE, so graph
    /// observers drain the reader before reading the graph.  Safe to call from
    /// any thread.
    void ingest_pending() noexcept;

    bool degraded() const noexcept {
        return ingest_degraded_.load(std::memory_order_acquire) ||
               (publish_owner_ && publish_owner_->degraded());
    }

    /// Wake one internal availability waiter when remote metadata arrives.
    ///
    /// Observers are weak and wake-only; registration never extends a Client
    /// lifetime and never changes the public graph revision.
    void observe_pending(const std::shared_ptr<LogicalWaitObserver>& observer);

    /// Record pending work and wake weak observers from the native listener.
    /// Taking samples remains on application threads.
    void ingest_from_listener() noexcept;

private:
    GraphMetadataTransport() = default;

    std::optional<std::uint64_t> publish_snapshot_once(std::uint64_t requested_revision) noexcept;

    Context* context_{nullptr};
    EntityReservation entities_;
    std::shared_ptr<DiscoveryGraph> graph_;
    Topic topic_;
    std::optional<MessageType> type_;
    eprosima::fastdds::dds::DataWriter* writer_{nullptr};
    eprosima::fastdds::dds::DataReader* reader_{nullptr};
    std::unique_ptr<GraphMetadataListener> listener_;
    std::unique_ptr<MetadataPublishOwner> publish_owner_;
    eprosima::fastrtps::rtps::GUID_t local_participant_guid_{};
    std::atomic<bool> ingest_degraded_{false};
    std::atomic<bool> closed_{false};
    std::mutex close_mutex_;
    std::mutex publish_mutex_;
    /// Separate from publish_mutex_: ingesting a remote snapshot can trigger
    /// the graph subscription, which schedules local publication.
    std::mutex ingest_mutex_;
    std::atomic<bool> data_pending_{false};
    std::mutex observer_mutex_;
    std::vector<std::weak_ptr<LogicalWaitObserver>> pending_observers_;
};

}  // namespace dmw::impl

#endif  // DMW_IMPL__GRAPH_METADATA_HPP_
