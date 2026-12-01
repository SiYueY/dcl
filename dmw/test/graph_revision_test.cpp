#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "impl/discovery_graph.hpp"
#include "impl/graph_candidates.hpp"
#include "impl/graph_metadata.hpp"
#include "impl/identity.hpp"

// DiscoveryGraph & MetadataPublishOwner unit tests (no DDS):
// - GraphRevision only advances on real public-observable state changes
// - RemoteMetadataStatus distinguishes Absent / PresentEmpty / PresentValid / Conflict
// - Participant removal invalidates discovery generation and drops late metadata
// - Reordered metadata/GIDs and absent-endpoint removal are no-ops
// - GraphRevision UINT64_MAX overflow transitions to Unavailable without wrap
// - MetadataPublishOwner serializes writes, backs off on failure without new
//   traffic, lets newer revisions preempt backoff, clears degraded on recovery,
//   and joins cleanly on stop().

namespace dmw::impl {

struct DiscoveryGraphTestAccess {
    static void set_revision(DiscoveryGraph& graph, std::uint64_t value) {
        std::lock_guard lock(graph.mutex_);
        graph.revision_ = value;
    }
};

}  // namespace dmw::impl

namespace {

using namespace std::chrono_literals;
using dmw::impl::DiscoveryChange;
using dmw::impl::DiscoveryGraph;
using dmw::impl::DiscoveryHealth;
using dmw::impl::EndpointKind;
using dmw::impl::MetadataPublishOwner;
using dmw::impl::RemoteMetadataStatus;
using dmw::impl::RemoteNodeRecord;

eprosima::fastrtps::rtps::GUID_t make_guid(std::uint8_t participant, std::uint8_t entity) {
    eprosima::fastrtps::rtps::GUID_t guid;
    for (std::size_t index = 0; index < 12; ++index) guid.guidPrefix.value[index] = participant;
    guid.entityId.value[3] = entity;
    return guid;
}

std::array<std::uint8_t, 16> guid_array(const eprosima::fastrtps::rtps::GUID_t& guid) {
    std::array<std::uint8_t, 16> bytes{};
    for (std::size_t index = 0; index < 12; ++index) bytes[index] = guid.guidPrefix.value[index];
    for (std::size_t index = 0; index < 4; ++index) bytes[12 + index] = guid.entityId.value[index];
    return bytes;
}

void test_metadata_publish_owner() {
    // 1. Failure triggers steady backoff retries without new traffic; recovery
    //    clears degraded and commits the revision.
    {
        std::mutex mu;
        std::condition_variable cv;
        std::vector<std::chrono::steady_clock::time_point> attempts;
        std::vector<std::uint64_t> attempted_revisions;
        std::atomic<int> failures_remaining{3};

        MetadataPublishOwner owner(
            [&](std::uint64_t rev) -> std::optional<std::uint64_t> {
                const auto now = std::chrono::steady_clock::now();
                {
                    std::lock_guard lock(mu);
                    attempts.push_back(now);
                    attempted_revisions.push_back(rev);
                }
                if (failures_remaining.fetch_sub(1) > 0) {
                    cv.notify_all();
                    return std::nullopt;
                }
                cv.notify_all();
                return rev;
            },
            10ms, 40ms);
        assert(owner.start());
        owner.notify_revision(1);
        {
            std::unique_lock lock(mu);
            const bool done = cv.wait_for(lock, 2s, [&] {
                return attempts.size() >= 4 && !owner.degraded() &&
                       owner.published_revision() == 1;
            });
            assert(done);
            assert(attempted_revisions.size() == 4);
            for (const auto r : attempted_revisions) assert(r == 1);
            // Exponential backoff intervals: >= ~10ms then >= ~20ms then >= ~40ms (allow jitter).
            const auto d1 =
                std::chrono::duration_cast<std::chrono::milliseconds>(attempts[1] - attempts[0]);
            const auto d2 =
                std::chrono::duration_cast<std::chrono::milliseconds>(attempts[2] - attempts[1]);
            const auto d3 =
                std::chrono::duration_cast<std::chrono::milliseconds>(attempts[3] - attempts[2]);
            assert(d1.count() >= 5);
            assert(d2.count() >= 12);
            assert(d3.count() >= 25);
        }
        assert(!owner.degraded());
        assert(owner.published_revision() == 1);
        owner.stop();
    }

    // 2. Newer revision preempts long backoff immediately and dominates older
    //    revisions (an older revision is never republished after a newer one succeeds).
    {
        std::mutex mu;
        std::condition_variable cv;
        std::vector<std::uint64_t> seen;
        bool fail_rev_1 = true;

        MetadataPublishOwner owner(
            [&](std::uint64_t rev) -> std::optional<std::uint64_t> {
                std::lock_guard lock(mu);
                seen.push_back(rev);
                cv.notify_all();
                if (rev == 1 && fail_rev_1) return std::nullopt;
                return rev;
            },
            500ms, 1000ms);
        assert(owner.start());
        owner.notify_revision(1);
        {
            std::unique_lock lock(mu);
            assert(cv.wait_for(lock, 1s, [&] { return !seen.empty(); }));
        }
        // Wait briefly so owner enters the 500ms backoff wait.
        std::this_thread::sleep_for(20ms);
        assert(owner.degraded());
        const auto before_preempt = std::chrono::steady_clock::now();
        owner.notify_revision(2);
        {
            std::unique_lock lock(mu);
            assert(cv.wait_for(lock, 200ms, [&] {
                return owner.published_revision() == 2 && !owner.degraded();
            }));
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - before_preempt);
        assert(elapsed.count() < 250);
        // Submitting an older revision is a strict no-op.
        owner.notify_revision(1);
        std::this_thread::sleep_for(20ms);
        {
            std::lock_guard lock(mu);
            assert(seen.size() == 2);
            assert(seen[0] == 1 && seen[1] == 2);
        }
        owner.stop();
    }

    // 3. stop() joins promptly even during a long backoff wait.
    {
        std::mutex mu;
        std::condition_variable cv;
        bool attempted = false;
        MetadataPublishOwner owner(
            [&](std::uint64_t) -> std::optional<std::uint64_t> {
                {
                    std::lock_guard lock(mu);
                    attempted = true;
                }
                cv.notify_all();
                return std::nullopt;
            },
            5000ms, 5000ms);
        assert(owner.start());
        owner.notify_revision(1);
        {
            std::unique_lock lock(mu);
            assert(cv.wait_for(lock, 1s, [&] { return attempted; }));
        }
        const auto start_stop = std::chrono::steady_clock::now();
        owner.stop();
        const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start_stop);
        assert(stop_ms.count() < 500);
    }
}

}  // namespace

int main() {
    DiscoveryGraph graph;
    std::uint64_t notifications = 0;
    std::uint64_t last_revision = 0;
    auto subscription = graph.subscribe([&](std::uint64_t revision) {
        ++notifications;
        last_revision = revision;
    });

    const auto participant = make_guid(1, 0).guidPrefix;
    const auto reader = make_guid(1, 4);
    const auto writer = make_guid(1, 3);
    const auto absent_endpoint = make_guid(1, 9);

    assert(graph.revision() == 0);
    assert(graph.remote_metadata_status(participant) == RemoteMetadataStatus::Absent);

    // Removing an absent endpoint must NOT advance GraphRevision.
    graph.apply_endpoint(
        absent_endpoint, EndpointKind::Reader, "rt/missing", "MissingType",
        DiscoveryChange::Removed);
    assert(graph.revision() == 0);
    assert(notifications == 0);

    graph.apply_participant(participant, DiscoveryChange::Added);
    assert(graph.revision() == 1);
    assert(notifications == 1 && last_revision == 1);

    // Duplicate participant Added must not move the revision.
    graph.apply_participant(participant, DiscoveryChange::Added);
    assert(graph.revision() == 1);
    assert(notifications == 1);

    graph.apply_endpoint(
        reader, EndpointKind::Reader, "rq/svcRequest", "RequestType", DiscoveryChange::Added, {},
        {}, {"b", "a", "a"});
    assert(graph.revision() == 2);
    // Duplicate endpoint Added with reordered/duplicated partitions must not move revision.
    graph.apply_endpoint(
        reader, EndpointKind::Reader, "rq/svcRequest", "RequestType", DiscoveryChange::Added, {},
        {}, {"a", "b"});
    assert(graph.revision() == 2);
    assert(notifications == 2);

    // A real change (topic/type) does move it.
    graph.apply_endpoint(
        reader, EndpointKind::Reader, "rq/svc2Request", "RequestType", DiscoveryChange::Added);
    assert(graph.revision() == 3);

    graph.apply_endpoint(
        writer, EndpointKind::Writer, "rr/svc2Reply", "ResponseType", DiscoveryChange::Added);
    assert(graph.revision() == 4);
    graph.apply_endpoint(
        writer, EndpointKind::Writer, "rr/svc2Reply", "ResponseType", DiscoveryChange::Removed);
    assert(graph.revision() == 5);
    // Removed again: state already reflects removal.
    graph.apply_endpoint(
        writer, EndpointKind::Writer, "rr/svc2Reply", "ResponseType", DiscoveryChange::Removed);
    assert(graph.revision() == 5);

    // Remote node metadata: identical or reordered snapshot is a no-op.
    const auto reader_gid = guid_array(reader);
    const auto writer_gid = guid_array(writer);
    RemoteNodeRecord node_a;
    node_a.node_name = "alpha";
    node_a.node_namespace = "/";
    node_a.reader_gids = {reader_gid, writer_gid};
    RemoteNodeRecord node_b;
    node_b.node_name = "beta";
    node_b.node_namespace = "/ns";
    graph.apply_remote_nodes(participant, {node_b, node_a});
    const auto after_metadata = graph.revision();
    assert(after_metadata == 6);
    assert(graph.remote_metadata_status(participant) == RemoteMetadataStatus::PresentValid);

    // Reordered nodes and reordered/duplicate GIDs must not move GraphRevision.
    node_a.reader_gids = {writer_gid, reader_gid, reader_gid};
    node_b.node_namespace = "/ns/";
    graph.apply_remote_nodes(participant, {node_a, node_b});
    assert(graph.revision() == after_metadata);
    assert(notifications == 6);

    // Conflict: duplicate node identity suppresses association.
    RemoteNodeRecord dup_a = node_a;
    dup_a.reader_gids.clear();
    graph.apply_remote_nodes(participant, {node_a, dup_a});
    assert(graph.remote_metadata_status(participant) == RemoteMetadataStatus::Conflict);
    assert(graph.revision() == after_metadata + 1);
    {
        const auto view = graph.view();
        const auto candidates = dmw::impl::collect_endpoint_candidates(dmw::RuntimeMode::ROS2, view);
        for (const auto& candidate : candidates) {
            assert(!candidate.has_node);
        }
    }

    // Conflict: two different nodes claiming the same endpoint GID.
    RemoteNodeRecord conflict_b = node_b;
    conflict_b.reader_gids = {reader_gid};
    graph.apply_remote_nodes(participant, {node_a, conflict_b});
    assert(graph.remote_metadata_status(participant) == RemoteMetadataStatus::Conflict);

    // Explicit PresentEmpty metadata is distinct from Absent and advances once.
    const auto before_empty = graph.revision();
    graph.apply_remote_nodes(participant, {});
    assert(graph.remote_metadata_status(participant) == RemoteMetadataStatus::PresentEmpty);
    assert(graph.revision() == before_empty + 1);
    graph.apply_remote_nodes(participant, {});
    assert(graph.revision() == before_empty + 1);

    // Expected generation mismatch drops stale snapshot.
    const auto stale_rev = graph.revision();
    graph.apply_remote_nodes(participant, {node_a}, /*expected_generation=*/99);
    assert(graph.revision() == stale_rev);
    assert(graph.remote_metadata_status(participant) == RemoteMetadataStatus::PresentEmpty);

    // Restore valid metadata before participant removal.
    graph.apply_remote_nodes(participant, {node_a}, /*expected_generation=*/0);
    assert(graph.remote_metadata_status(participant) == RemoteMetadataStatus::PresentValid);

    // Removing the participant invalidates generation and clears remote metadata.
    const auto before_removal = graph.revision();
    graph.apply_participant(participant, DiscoveryChange::Removed);
    const auto after_removal = graph.revision();
    assert(after_removal == before_removal + 1);
    assert(graph.remote_metadata_status(participant) == RemoteMetadataStatus::Absent);
    assert(graph.participant(participant)->generation == 1);
    // Repeating removal is a no-op.
    graph.apply_participant(participant, DiscoveryChange::Removed);
    assert(graph.revision() == after_removal);

    // Late metadata for a removed participant is dropped and never resurrects associations.
    graph.apply_remote_nodes(participant, {node_a});
    assert(graph.revision() == after_removal);
    assert(graph.remote_metadata_status(participant) == RemoteMetadataStatus::Absent);
    graph.apply_remote_nodes(participant, {});
    assert(graph.revision() == after_removal);

    // ROS 2 metadata makes Node identity part of Action composition.  A
    // participant may host several Nodes, so endpoint halves from different
    // Nodes must never become one public Action Server candidate.
    std::vector<dmw::impl::EndpointCandidate> action_candidates;
    const auto add_action_endpoint = [&](const char* logical_name,
                                         dmw::impl::GraphEndpointRole role,
                                         EndpointKind kind, const char* node_name,
                                         std::uint8_t entity) {
        dmw::impl::EndpointCandidate endpoint;
        endpoint.gid = dmw::impl::to_gid(make_guid(7, entity));
        endpoint.native_kind = kind;
        endpoint.role = role;
        endpoint.logical_name = logical_name;
        endpoint.participant_key = "one-participant";
        endpoint.node_name = node_name;
        endpoint.node_namespace = "/";
        endpoint.has_node = true;
        action_candidates.push_back(std::move(endpoint));
    };
    add_action_endpoint("/split/_action/send_goal", dmw::impl::GraphEndpointRole::ServiceRequest,
                        EndpointKind::Reader, "node_a", 1);
    add_action_endpoint("/split/_action/send_goal", dmw::impl::GraphEndpointRole::ServiceResponse,
                        EndpointKind::Writer, "node_b", 2);
    add_action_endpoint("/split/_action/cancel_goal", dmw::impl::GraphEndpointRole::ServiceRequest,
                        EndpointKind::Reader, "node_b", 3);
    add_action_endpoint("/split/_action/cancel_goal", dmw::impl::GraphEndpointRole::ServiceResponse,
                        EndpointKind::Writer, "node_b", 4);
    add_action_endpoint("/split/_action/get_result", dmw::impl::GraphEndpointRole::ServiceRequest,
                        EndpointKind::Reader, "node_b", 5);
    add_action_endpoint("/split/_action/get_result", dmw::impl::GraphEndpointRole::ServiceResponse,
                        EndpointKind::Writer, "node_b", 6);
    add_action_endpoint("/split/_action/feedback", dmw::impl::GraphEndpointRole::Topic,
                        EndpointKind::Writer, "node_b", 7);
    add_action_endpoint("/split/_action/status", dmw::impl::GraphEndpointRole::Topic,
                        EndpointKind::Writer, "node_b", 8);
    const auto split_actions =
        dmw::impl::compose_action_candidates(dmw::RuntimeMode::ROS2, action_candidates);
    assert(std::none_of(split_actions.begin(), split_actions.end(), [](const auto& candidate) {
        return candidate.has_server;
    }));

    action_candidates.front().node_name = "node_b";
    const auto complete_actions =
        dmw::impl::compose_action_candidates(dmw::RuntimeMode::ROS2, action_candidates);
    assert(std::any_of(complete_actions.begin(), complete_actions.end(), [](const auto& candidate) {
        return candidate.has_server;
    }));

    // GraphRevision UINT64_MAX overflow must transition to Unavailable without wrapping.
    {
        DiscoveryGraph overflow_graph;
        dmw::impl::DiscoveryGraphTestAccess::set_revision(overflow_graph, UINT64_MAX);
        assert(overflow_graph.health() == DiscoveryHealth::Healthy);
        overflow_graph.apply_participant(make_guid(9, 0).guidPrefix, DiscoveryChange::Added);
        assert(overflow_graph.health() == DiscoveryHealth::Unavailable);
        assert(overflow_graph.revision() == UINT64_MAX);
    }

    // MetadataPublishOwner retry/backoff/preemption/stop contract.
    test_metadata_publish_owner();

    subscription.close_and_drain();
    return 0;
}
