#ifndef DMW_IMPL__DISCOVERY_GRAPH_HPP_
#define DMW_IMPL__DISCOVERY_GRAPH_HPP_

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <fastdds/dds/domain/DomainParticipantListener.hpp>

#include "dmw/qos.hpp"
#include "dmw/type_identity.hpp"
#include "impl/graph_metadata.hpp"
#include "impl/lock_rank.hpp"
#include "impl/native_type_identity.hpp"
#include "impl/qos.hpp"
#include "impl/type_identity.hpp"

namespace dmw::impl {

enum class DiscoveryChange { Added, Removed };
enum class DiscoveryHealth { Healthy, Unavailable };
enum class EndpointKind { Reader, Writer };
enum class EndpointState { Unknown, Active, Removed, Unavailable };
enum class ServiceState { Unknown, Complete, Incomplete, Unavailable };

enum class GraphMutation { Changed, Unchanged, Invalid };

/// Authoritative classification of one remote participant's graph metadata.
///
/// Absent means no valid metadata snapshot has been observed for the current
/// participant generation; PresentEmpty means an explicit empty snapshot was
/// received (and MUST NOT trigger absent-metadata fallback); Conflict means
/// duplicate Node identities or conflicting endpoint ownership were observed.
enum class RemoteMetadataStatus { Absent, PresentEmpty, PresentValid, Conflict };

struct ParticipantRecord {
    eprosima::fastrtps::rtps::GuidPrefix_t prefix;
    DiscoveryChange lifecycle{DiscoveryChange::Added};
    std::uint64_t generation{0};
};

struct EndpointRecord {
    eprosima::fastrtps::rtps::GUID_t guid;
    EndpointKind kind;
    std::string topic;
    std::string type;
    Qos qos;
    std::shared_ptr<const ParticipantRecord> participant;
    DiscoveryChange lifecycle{DiscoveryChange::Added};
    TypeIdentity type_identity;
    std::vector<std::string> partitions;
};

/// Local Node identity owned by one Context.
///
/// `references` counts the owning Node facade plus every local endpoint that
/// still carries this Node association, so endpoints outliving their Node
/// facade keep the name/namespace visible in the graph.
struct LocalNodeRecord {
    std::uint64_t id{0};
    std::string name;
    std::string node_namespace;
    std::size_t references{0};
};

struct LocalEndpointRecord {
    eprosima::fastrtps::rtps::GUID_t guid;
    EndpointKind kind{EndpointKind::Writer};
    std::string topic;
    std::string type;
    Qos qos;
    std::uint64_t node_id{0};
    TypeIdentity type_identity;
    std::vector<std::string> partitions;
};

/// Node identity learned from another participant's graph metadata.
struct RemoteNodeRecord {
    std::string node_namespace;
    std::string node_name;
    std::vector<std::array<std::uint8_t, 16>> reader_gids;
    std::vector<std::array<std::uint8_t, 16>> writer_gids;
};

struct RemoteParticipantNodes {
    eprosima::fastrtps::rtps::GuidPrefix_t prefix{};
    std::uint64_t generation{0};
    RemoteMetadataStatus status{RemoteMetadataStatus::Absent};
    std::vector<RemoteNodeRecord> nodes;
};

/// One internally consistent copy of the whole discovered graph state.
struct GraphView {
    std::uint64_t revision{0};
    std::uint64_t local_revision{0};
    std::vector<ParticipantRecord> participants;
    std::vector<EndpointRecord> endpoints;
    std::vector<LocalNodeRecord> local_nodes;
    std::vector<LocalEndpointRecord> local_endpoints;
    std::vector<RemoteParticipantNodes> remote_nodes;
};

class DiscoveryGraph : public std::enable_shared_from_this<DiscoveryGraph> {
public:
    class Subscription {
    public:
        Subscription() = default;
        ~Subscription() { reset(); }
        Subscription(const Subscription&) = delete;
        Subscription& operator=(const Subscription&) = delete;
        Subscription(Subscription&& other) noexcept
        : graph_(std::move(other.graph_)), id_(std::exchange(other.id_, 0)) {}

        /// False for a default-constructed subscription.
        explicit operator bool() const noexcept { return id_ != 0; }
        Subscription& operator=(Subscription&& other) noexcept {
            if (this != &other) {
                reset();
                graph_ = std::move(other.graph_);
                id_ = std::exchange(other.id_, 0);
            }
            return *this;
        }
        void close_and_drain() noexcept { reset(true); }

    private:
        friend class DiscoveryGraph;
        Subscription(std::weak_ptr<DiscoveryGraph> graph, std::uint64_t id)
        : graph_(std::move(graph)), id_(id) {}
        void reset(bool drain = false) noexcept {
            if (id_ != 0) {
                if (auto graph = graph_.lock()) graph->unsubscribe(id_, drain);
                id_ = 0;
            }
        }
        std::weak_ptr<DiscoveryGraph> graph_;
        std::uint64_t id_{0};
    };

    void apply_participant(
        const eprosima::fastrtps::rtps::GuidPrefix_t& prefix, DiscoveryChange change) noexcept {
        try {
            mutate([&] {
                auto found = std::find_if(
                    participants_.begin(), participants_.end(),
                    [&](const auto& value) { return value->prefix == prefix; });
                if (found == participants_.end()) {
                    if (change == DiscoveryChange::Removed) {
                        auto participant = std::make_shared<ParticipantRecord>();
                        participant->prefix = prefix;
                        participant->lifecycle = DiscoveryChange::Removed;
                        participant->generation = 1;
                        participants_.push_back(std::move(participant));
                        erase_remote_nodes_locked(prefix);
                        return GraphMutation::Changed;
                    }
                    auto participant = std::make_shared<ParticipantRecord>();
                    participant->prefix = prefix;
                    participant->lifecycle = change;
                    participants_.push_back(std::move(participant));
                    return GraphMutation::Changed;
                }
                const auto& participant = *found;
                if (change == DiscoveryChange::Added &&
                    participant->lifecycle == DiscoveryChange::Removed)
                    return GraphMutation::Invalid;
                if (change == DiscoveryChange::Removed &&
                    participant->lifecycle != DiscoveryChange::Removed) {
                    if (participant->generation == UINT64_MAX) return GraphMutation::Invalid;
                    participant->lifecycle = change;
                    ++participant->generation;
                    // Participant removal invalidates its discovery generation so
                    // stale remote metadata can never survive or resurrect.
                    erase_remote_nodes_locked(prefix);
                    return GraphMutation::Changed;
                }
                return GraphMutation::Unchanged;
            });
        } catch (...) {
            unavailable();
        }
    }

    void apply_endpoint(
        const eprosima::fastrtps::rtps::GUID_t& guid, EndpointKind kind, std::string topic,
        std::string type, DiscoveryChange change, Qos qos = {}, TypeIdentity type_identity = {},
        std::vector<std::string> partitions = {}) noexcept {
        try {
            std::sort(partitions.begin(), partitions.end());
            partitions.erase(std::unique(partitions.begin(), partitions.end()), partitions.end());
            mutate([&] {
                auto found = std::find_if(
                    endpoints_.begin(), endpoints_.end(),
                    [&](const EndpointRecord& value) { return value.guid == guid; });
                if (found == endpoints_.end()) {
                    // Removing an absent endpoint must not advance GraphRevision.
                    if (change == DiscoveryChange::Removed) return GraphMutation::Unchanged;
                    auto participant = participant_for(guid.guidPrefix);
                    if (participant->lifecycle == DiscoveryChange::Removed)
                        return GraphMutation::Invalid;
                    endpoints_.push_back(
                        {guid, kind, std::move(topic), std::move(type), std::move(qos),
                         std::move(participant), change, std::move(type_identity),
                         std::move(partitions)});
                    return GraphMutation::Changed;
                }
                auto participant = participant_for(guid.guidPrefix);
                if (change == DiscoveryChange::Added &&
                    (participant->lifecycle == DiscoveryChange::Removed ||
                     found->lifecycle == DiscoveryChange::Removed)) {
                    return GraphMutation::Invalid;
                }
                if (found->kind == kind && found->topic == topic && found->type == type &&
                    found->lifecycle == change && found->partitions == partitions) {
                    return GraphMutation::Unchanged;
                }
                found->kind = kind;
                found->topic = std::move(topic);
                found->type = std::move(type);
                found->qos = std::move(qos);
                found->lifecycle = change;
                found->type_identity = std::move(type_identity);
                found->partitions = std::move(partitions);
                return GraphMutation::Changed;
            });
        } catch (...) {
            unavailable();
        }
    }

    DiscoveryHealth health() const noexcept { return health_.load(std::memory_order_acquire); }
    std::uint64_t revision() const noexcept {
        std::lock_guard lock(mutex_);
        return revision_;
    }
    std::uint64_t local_revision() const noexcept {
        std::lock_guard lock(mutex_);
        return local_revision_;
    }

    std::optional<ParticipantRecord> participant(
        const eprosima::fastrtps::rtps::GuidPrefix_t& prefix) const {
        std::lock_guard lock(mutex_);
        const auto found = std::find_if(
            participants_.begin(), participants_.end(),
            [&](const auto& value) { return value->prefix == prefix; });
        return found == participants_.end() ? std::nullopt
                                            : std::optional<ParticipantRecord>{**found};
    }

    RemoteMetadataStatus remote_metadata_status(
        const eprosima::fastrtps::rtps::GuidPrefix_t& prefix) const noexcept {
        std::lock_guard lock(mutex_);
        const auto participant = std::find_if(
            participants_.begin(), participants_.end(),
            [&](const auto& value) { return value->prefix == prefix; });
        if (participant != participants_.end() &&
            (*participant)->lifecycle == DiscoveryChange::Removed) {
            return RemoteMetadataStatus::Absent;
        }
        const auto found = std::find_if(
            remote_nodes_.begin(), remote_nodes_.end(),
            [&](const RemoteParticipantNodes& value) { return value.prefix == prefix; });
        if (found == remote_nodes_.end()) return RemoteMetadataStatus::Absent;
        if (participant != participants_.end() &&
            found->generation != (*participant)->generation) {
            return RemoteMetadataStatus::Absent;
        }
        return found->status;
    }

    std::optional<EndpointRecord> endpoint_snapshot(
        const eprosima::fastrtps::rtps::GUID_t& guid) const {
        std::lock_guard lock(mutex_);
        const auto found = std::find_if(
            endpoints_.begin(), endpoints_.end(),
            [&](const EndpointRecord& value) { return value.guid == guid; });
        return found == endpoints_.end() ? std::nullopt : std::optional<EndpointRecord>{*found};
    }

    EndpointState endpoint(const eprosima::fastrtps::rtps::GUID_t& guid) const noexcept {
        if (health() != DiscoveryHealth::Healthy) return EndpointState::Unavailable;
        std::lock_guard lock(mutex_);
        auto found = std::find_if(
            endpoints_.begin(), endpoints_.end(),
            [&](const EndpointRecord& value) { return value.guid == guid; });
        return found == endpoints_.end() ? EndpointState::Unknown
               : found->lifecycle == DiscoveryChange::Removed ||
                       (found->participant &&
                        found->participant->lifecycle == DiscoveryChange::Removed)
                   ? EndpointState::Removed
                   : EndpointState::Active;
    }

    ServiceState service(
        const eprosima::fastrtps::rtps::GuidPrefix_t& prefix, const std::string& request_topic,
        const std::string& request_type, const std::string& response_topic,
        const std::string& response_type, bool require_node_association = false,
        const std::vector<eprosima::fastrtps::rtps::GUID_t>* matched_request_readers = nullptr,
        const std::vector<eprosima::fastrtps::rtps::GUID_t>* matched_response_writers = nullptr)
        const {
        if (health() != DiscoveryHealth::Healthy) return ServiceState::Unavailable;
        std::lock_guard lock(mutex_);

        const auto participant_it = std::find_if(
            participants_.begin(), participants_.end(),
            [&](const auto& value) { return value->prefix == prefix; });
        if (participant_it != participants_.end() &&
            (*participant_it)->lifecycle == DiscoveryChange::Removed) {
            return ServiceState::Unknown;
        }

        const auto is_matched = [](const std::vector<eprosima::fastrtps::rtps::GUID_t>* matched,
                                   const eprosima::fastrtps::rtps::GUID_t& guid) {
            if (matched == nullptr) return true;
            return std::find(matched->begin(), matched->end(), guid) != matched->end();
        };

        // Check if this prefix corresponds to our own local participant.
        bool is_local_participant = false;
        for (const auto& local : local_endpoints_) {
            if (local.guid.guidPrefix == prefix) {
                is_local_participant = true;
                break;
            }
        }

        bool relevant = false;
        std::vector<eprosima::fastrtps::rtps::GUID_t> all_request_readers;
        std::vector<eprosima::fastrtps::rtps::GUID_t> all_response_writers;
        std::vector<eprosima::fastrtps::rtps::GUID_t> compat_request_readers;
        std::vector<eprosima::fastrtps::rtps::GUID_t> compat_response_writers;

        auto record_endpoint = [&](const eprosima::fastrtps::rtps::GUID_t& guid, EndpointKind kind,
                                   const std::string& topic, const std::string& type) {
            if (topic == request_topic && type == request_type && kind == EndpointKind::Reader) {
                relevant = true;
                if (std::find(all_request_readers.begin(), all_request_readers.end(), guid) ==
                    all_request_readers.end()) {
                    all_request_readers.push_back(guid);
                    if (is_matched(matched_request_readers, guid)) {
                        compat_request_readers.push_back(guid);
                    }
                }
            }
            if (topic == response_topic && type == response_type && kind == EndpointKind::Writer) {
                relevant = true;
                if (std::find(all_response_writers.begin(), all_response_writers.end(), guid) ==
                    all_response_writers.end()) {
                    all_response_writers.push_back(guid);
                    if (is_matched(matched_response_writers, guid)) {
                        compat_response_writers.push_back(guid);
                    }
                }
            }
        };

        if (is_local_participant) {
            for (const auto& value : local_endpoints_) {
                if (value.guid.guidPrefix != prefix) continue;
                record_endpoint(value.guid, value.kind, value.topic, value.type);
            }
        }
        for (const auto& value : endpoints_) {
            if (value.guid.guidPrefix != prefix || value.lifecycle == DiscoveryChange::Removed ||
                !value.participant || value.participant->lifecycle == DiscoveryChange::Removed) {
                continue;
            }
            record_endpoint(value.guid, value.kind, value.topic, value.type);
        }

        if (compat_request_readers.empty() || compat_response_writers.empty()) {
            return relevant ? ServiceState::Incomplete : ServiceState::Unknown;
        }
        if (!require_node_association) return ServiceState::Complete;

        if (is_local_participant) {
            for (const auto& node : local_nodes_) {
                bool has_req = false;
                bool has_resp = false;
                for (const auto& ep : local_endpoints_) {
                    if (ep.node_id != node.id) continue;
                    if (!has_req &&
                        std::find(
                            compat_request_readers.begin(), compat_request_readers.end(),
                            ep.guid) != compat_request_readers.end()) {
                        has_req = true;
                    }
                    if (!has_resp &&
                        std::find(
                            compat_response_writers.begin(), compat_response_writers.end(),
                            ep.guid) != compat_response_writers.end()) {
                        has_resp = true;
                    }
                    if (has_req && has_resp) return ServiceState::Complete;
                }
            }
            return ServiceState::Incomplete;
        }

        // Remote participant in ROS 2 mode (§3.5.6):
        // Check metadata status for the current active participant generation.
        const std::uint64_t current_generation =
            participant_it != participants_.end() ? (*participant_it)->generation : 0;
        const auto meta = std::find_if(
            remote_nodes_.begin(), remote_nodes_.end(),
            [&prefix](const RemoteParticipantNodes& value) { return value.prefix == prefix; });

        RemoteMetadataStatus status = RemoteMetadataStatus::Absent;
        if (meta != remote_nodes_.end() && meta->generation == current_generation) {
            status = meta->status;
        }

        if (status == RemoteMetadataStatus::PresentEmpty ||
            status == RemoteMetadataStatus::Conflict) {
            // Explicit empty or conflicting metadata is a metadata-present fact
            // and MUST NOT trigger absent-metadata structural fallback.
            return ServiceState::Incomplete;
        }

        if (status == RemoteMetadataStatus::Absent) {
            // Availability-only structural fallback (§3.5.6): allowed ONLY when
            // each required role has strictly one active endpoint in this
            // active participant (zero role ambiguity) and both are compatible.
            if (all_request_readers.size() == 1 && all_response_writers.size() == 1 &&
                compat_request_readers.size() == 1 && compat_response_writers.size() == 1) {
                return ServiceState::Complete;
            }
            return ServiceState::Incomplete;
        }

        // PresentValid: must find one logical Node owning both a compatible
        // request reader and a compatible response writer.
        const auto wire_gid = [](const eprosima::fastrtps::rtps::GUID_t& guid) {
            std::array<std::uint8_t, 16> result{};
            std::copy_n(guid.guidPrefix.value, 12, result.begin());
            std::copy_n(guid.entityId.value, 4, result.begin() + 12);
            return result;
        };
        for (const auto& node : meta->nodes) {
            const bool has_request = std::any_of(
                compat_request_readers.begin(), compat_request_readers.end(),
                [&](const auto& guid) {
                    const auto gid = wire_gid(guid);
                    return std::find(node.reader_gids.begin(), node.reader_gids.end(), gid) !=
                           node.reader_gids.end();
                });
            if (!has_request) continue;
            const bool has_response = std::any_of(
                compat_response_writers.begin(), compat_response_writers.end(),
                [&](const auto& guid) {
                    const auto gid = wire_gid(guid);
                    return std::find(node.writer_gids.begin(), node.writer_gids.end(), gid) !=
                           node.writer_gids.end();
                });
            if (has_response) return ServiceState::Complete;
        }
        return ServiceState::Incomplete;
    }

    Subscription subscribe(std::function<void(std::uint64_t)> callback) {
        std::lock_guard lock(mutex_);
        if (next_subscription_ == UINT64_MAX) {
            health_.store(DiscoveryHealth::Unavailable, std::memory_order_release);
            return {};
        }
        const auto id = ++next_subscription_;
        subscriptions_.push_back(std::make_shared<Subscriber>(id, std::move(callback)));
        return Subscription(weak_from_this(), id);
    }

    void unavailable() noexcept {
        health_.store(DiscoveryHealth::Unavailable, std::memory_order_release);
        notify();
    }

    /// Register one local Node identity and return its stable id, or 0 when the
    /// graph cannot admit more local state.
    std::uint64_t add_local_node(std::string name, std::string node_namespace) {
        std::uint64_t id = 0;
        mutate(
            [&] {
                if (next_local_node_id_ == UINT64_MAX) return GraphMutation::Invalid;
                const auto candidate = ++next_local_node_id_;
                local_nodes_.push_back(
                    {candidate, std::move(name), std::move(node_namespace), 1});
                id = candidate;
                return GraphMutation::Changed;
            },
            /*local_change=*/true);
        return id;
    }

    /// Drop the Node facade's reference; the record survives while endpoints
    /// still reference it.
    void release_local_node(std::uint64_t id) noexcept {
        if (id == 0) return;
        try {
            mutate(
                [&] {
                    const auto found = std::find_if(
                        local_nodes_.begin(), local_nodes_.end(),
                        [&](const LocalNodeRecord& value) { return value.id == id; });
                    if (found == local_nodes_.end()) return GraphMutation::Unchanged;
                    if (found->references > 0) --found->references;
                    if (found->references == 0) {
                        local_nodes_.erase(found);
                        return GraphMutation::Changed;
                    }
                    return GraphMutation::Unchanged;
                },
                /*local_change=*/true);
        } catch (...) {
            unavailable();
        }
    }

    /// Associate one local endpoint with the Node that created it.
    void add_local_endpoint(
        const eprosima::fastrtps::rtps::GUID_t& guid, EndpointKind kind, std::string topic,
        std::string type, std::uint64_t node_id, Qos qos = {}, TypeIdentity type_identity = {},
        std::vector<std::string> partitions = {}) {
        if (node_id == 0) return;
        std::sort(partitions.begin(), partitions.end());
        partitions.erase(std::unique(partitions.begin(), partitions.end()), partitions.end());
        mutate(
            [&] {
                const auto node = std::find_if(
                    local_nodes_.begin(), local_nodes_.end(),
                    [&](const LocalNodeRecord& value) { return value.id == node_id; });
                if (node == local_nodes_.end()) return GraphMutation::Invalid;
                const auto found = std::find_if(
                    local_endpoints_.begin(), local_endpoints_.end(),
                    [&](const LocalEndpointRecord& value) { return value.guid == guid; });
                if (found != local_endpoints_.end()) {
                    if (found->kind == kind && found->topic == topic && found->type == type &&
                        found->node_id == node_id && found->partitions == partitions) {
                        return GraphMutation::Unchanged;
                    }
                    found->kind = kind;
                    found->topic = std::move(topic);
                    found->type = std::move(type);
                    found->qos = std::move(qos);
                    found->node_id = node_id;
                    found->type_identity = std::move(type_identity);
                    found->partitions = std::move(partitions);
                    return GraphMutation::Changed;
                }
                ++node->references;
                local_endpoints_.push_back(
                    {guid, kind, std::move(topic), std::move(type), std::move(qos), node_id,
                     std::move(type_identity), std::move(partitions)});
                return GraphMutation::Changed;
            },
            /*local_change=*/true);
    }

    void remove_local_endpoint(const eprosima::fastrtps::rtps::GUID_t& guid) noexcept {
        try {
            mutate(
                [&] {
                    const auto found = std::find_if(
                        local_endpoints_.begin(), local_endpoints_.end(),
                        [&](const LocalEndpointRecord& value) { return value.guid == guid; });
                    if (found == local_endpoints_.end()) return GraphMutation::Unchanged;
                    const auto node_id = found->node_id;
                    local_endpoints_.erase(found);
                    const auto node = std::find_if(
                        local_nodes_.begin(), local_nodes_.end(),
                        [&](const LocalNodeRecord& value) { return value.id == node_id; });
                    if (node != local_nodes_.end() && node->references > 0) --node->references;
                    if (node != local_nodes_.end() && node->references == 0) {
                        local_nodes_.erase(node);
                    }
                    return GraphMutation::Changed;
                },
                /*local_change=*/true);
        } catch (...) {
            unavailable();
        }
    }

    /// Replace one participant's Node/endpoint association snapshot.
    ///
    /// Preserves explicit PresentEmpty and Conflict states, rejects stale
    /// snapshots for removed participants or mismatched generations, and
    /// normalizes ordering so identical visible state never advances revision.
    void apply_remote_nodes(
        const eprosima::fastrtps::rtps::GuidPrefix_t& prefix,
        std::vector<RemoteNodeRecord> nodes,
        std::optional<std::uint64_t> expected_generation = std::nullopt) noexcept {
        try {
            auto [status, normalized] = normalize_and_validate_remote_nodes(std::move(nodes));
            mutate([&] {
                const auto participant = std::find_if(
                    participants_.begin(), participants_.end(),
                    [&](const auto& value) { return value->prefix == prefix; });
                if (participant != participants_.end() &&
                    (*participant)->lifecycle == DiscoveryChange::Removed) {
                    // Late metadata for a removed participant must be dropped
                    // and never resurrect Node associations.
                    return GraphMutation::Unchanged;
                }
                const std::uint64_t generation =
                    participant != participants_.end() ? (*participant)->generation : 0;
                if (expected_generation && generation != *expected_generation) {
                    return GraphMutation::Unchanged;
                }
                const auto found = std::find_if(
                    remote_nodes_.begin(), remote_nodes_.end(),
                    [&](const RemoteParticipantNodes& value) { return value.prefix == prefix; });
                if (found == remote_nodes_.end()) {
                    remote_nodes_.push_back(
                        RemoteParticipantNodes{prefix, generation, status, std::move(normalized)});
                    return GraphMutation::Changed;
                }
                if (found->generation == generation && found->status == status &&
                    remote_nodes_equal(found->nodes, normalized)) {
                    return GraphMutation::Unchanged;
                }
                found->generation = generation;
                found->status = status;
                found->nodes = std::move(normalized);
                return GraphMutation::Changed;
            });
        } catch (...) {
            unavailable();
        }
    }

    /// Copy one consistent view of remote discovery state plus local metadata.
    GraphView view() const {
        GraphView result;
        std::lock_guard lock(mutex_);
        result.revision = revision_;
        result.local_revision = local_revision_;
        result.participants.reserve(participants_.size());
        for (const auto& participant : participants_) result.participants.push_back(*participant);
        result.endpoints = endpoints_;
        result.local_nodes = local_nodes_;
        result.local_endpoints = local_endpoints_;
        result.remote_nodes = remote_nodes_;
        return result;
    }

private:
    friend struct DiscoveryGraphTestAccess;

    static std::string normalize_remote_namespace(std::string value) {
        if (value.empty()) return "/";
        if (value.front() != '/') value.insert(value.begin(), '/');
        while (value.size() > 1 && value.back() == '/') value.pop_back();
        return value;
    }

    static std::pair<RemoteMetadataStatus, std::vector<RemoteNodeRecord>>
    normalize_and_validate_remote_nodes(std::vector<RemoteNodeRecord> nodes) {
        if (nodes.empty()) return {RemoteMetadataStatus::PresentEmpty, {}};
        std::set<std::pair<std::string, std::string>> seen_nodes;
        std::map<std::array<std::uint8_t, 16>, std::pair<std::string, std::string>> endpoint_owner;
        for (auto& node : nodes) {
            if (node.node_name.empty()) {
                return {RemoteMetadataStatus::Conflict, {}};
            }
            node.node_namespace = normalize_remote_namespace(std::move(node.node_namespace));
            const auto identity = std::make_pair(node.node_namespace, node.node_name);
            if (!seen_nodes.insert(identity).second) {
                return {RemoteMetadataStatus::Conflict, {}};
            }
            std::sort(node.reader_gids.begin(), node.reader_gids.end());
            node.reader_gids.erase(
                std::unique(node.reader_gids.begin(), node.reader_gids.end()),
                node.reader_gids.end());
            std::sort(node.writer_gids.begin(), node.writer_gids.end());
            node.writer_gids.erase(
                std::unique(node.writer_gids.begin(), node.writer_gids.end()),
                node.writer_gids.end());
            for (const auto& gid : node.reader_gids) {
                const auto [it, inserted] = endpoint_owner.emplace(gid, identity);
                if (!inserted && it->second != identity) {
                    return {RemoteMetadataStatus::Conflict, {}};
                }
            }
            for (const auto& gid : node.writer_gids) {
                const auto [it, inserted] = endpoint_owner.emplace(gid, identity);
                if (!inserted && it->second != identity) {
                    return {RemoteMetadataStatus::Conflict, {}};
                }
            }
        }
        std::sort(
            nodes.begin(), nodes.end(),
            [](const RemoteNodeRecord& lhs, const RemoteNodeRecord& rhs) {
                return std::tie(lhs.node_namespace, lhs.node_name) <
                       std::tie(rhs.node_namespace, rhs.node_name);
            });
        return {RemoteMetadataStatus::PresentValid, std::move(nodes)};
    }

    void erase_remote_nodes_locked(const eprosima::fastrtps::rtps::GuidPrefix_t& prefix) noexcept {
        const auto found = std::find_if(
            remote_nodes_.begin(), remote_nodes_.end(),
            [&](const RemoteParticipantNodes& value) { return value.prefix == prefix; });
        if (found != remote_nodes_.end()) remote_nodes_.erase(found);
    }

    static bool remote_nodes_equal(
        const std::vector<RemoteNodeRecord>& lhs,
        const std::vector<RemoteNodeRecord>& rhs) noexcept {
        if (lhs.size() != rhs.size()) return false;
        for (std::size_t index = 0; index < lhs.size(); ++index) {
            if (lhs[index].node_namespace != rhs[index].node_namespace ||
                lhs[index].node_name != rhs[index].node_name ||
                lhs[index].reader_gids != rhs[index].reader_gids ||
                lhs[index].writer_gids != rhs[index].writer_gids) {
                return false;
            }
        }
        return true;
    }

    struct Subscriber {
        Subscriber(std::uint64_t value, std::function<void(std::uint64_t)> fn)
        : id(value), callback(std::move(fn)) {}
        std::uint64_t id;
        std::function<void(std::uint64_t)> callback;
        std::mutex mutex;
        std::condition_variable cv;
        bool accepting{true};
        std::size_t in_flight{0};
    };

    std::shared_ptr<ParticipantRecord> participant_for(
        const eprosima::fastrtps::rtps::GuidPrefix_t& prefix) {
        auto found = std::find_if(
            participants_.begin(), participants_.end(),
            [&](const auto& value) { return value->prefix == prefix; });
        if (found != participants_.end()) return *found;
        auto value = std::make_shared<ParticipantRecord>();
        value->prefix = prefix;
        participants_.push_back(value);
        return value;
    }

    template <class F>
    void mutate(F&& change, bool local_change = false) {
        bool should_notify = false;
        {
            std::lock_guard lock(mutex_);
            if (health() != DiscoveryHealth::Healthy) {
                return;
            } else if (const auto mutation = change(); mutation == GraphMutation::Invalid) {
                health_.store(DiscoveryHealth::Unavailable, std::memory_order_release);
                should_notify = true;
            } else if (mutation == GraphMutation::Changed) {
                if (revision_ == UINT64_MAX || (local_change && local_revision_ == UINT64_MAX))
                    health_.store(DiscoveryHealth::Unavailable, std::memory_order_release);
                else {
                    ++revision_;
                    if (local_change) ++local_revision_;
                }
                should_notify = true;
            }
        }
        if (should_notify) notify();
    }

    void unsubscribe(std::uint64_t id, bool drain) noexcept {
        std::shared_ptr<Subscriber> subscriber;
        {
            std::lock_guard lock(mutex_);
            const auto found = std::find_if(
                subscriptions_.begin(), subscriptions_.end(),
                [&](const auto& value) { return value->id == id; });
            if (found == subscriptions_.end()) return;
            subscriber = *found;
            subscriptions_.erase(found);
        }
        std::unique_lock lock(subscriber->mutex);
        subscriber->accepting = false;
        if (drain) subscriber->cv.wait(lock, [&] { return subscriber->in_flight == 0; });
    }

    void notify() noexcept {
        std::vector<std::shared_ptr<Subscriber>> subscribers;
        std::uint64_t revision = 0;
        try {
            {
                std::lock_guard lock(mutex_);
                subscribers = subscriptions_;
                revision = revision_;
            }
            for (const auto& subscriber : subscribers) {
                {
                    std::lock_guard lock(subscriber->mutex);
                    if (!subscriber->accepting) continue;
                    ++subscriber->in_flight;
                }
                try {
                    subscriber->callback(revision);
                } catch (...) {
                    // Do not recursively notify here: a permanently throwing
                    // subscriber must not turn the noexcept failure path into
                    // unbounded recursion.
                    health_.store(DiscoveryHealth::Unavailable, std::memory_order_release);
                }
                {
                    std::lock_guard lock(subscriber->mutex);
                    if (--subscriber->in_flight == 0) subscriber->cv.notify_all();
                }
            }
        } catch (...) {
            health_.store(DiscoveryHealth::Unavailable, std::memory_order_release);
        }
    }

    mutable RankedMutex<LockRank::DiscoveryGraph> mutex_;
    std::atomic<DiscoveryHealth> health_{DiscoveryHealth::Healthy};
    std::uint64_t revision_{0}, local_revision_{0}, next_subscription_{0};
    std::uint64_t next_local_node_id_{0};
    std::vector<LocalNodeRecord> local_nodes_;
    std::vector<LocalEndpointRecord> local_endpoints_;
    std::vector<RemoteParticipantNodes> remote_nodes_;
    std::vector<std::shared_ptr<ParticipantRecord>> participants_;
    std::vector<EndpointRecord> endpoints_;
    std::vector<std::shared_ptr<Subscriber>> subscriptions_;
};

class DiscoveryListener final : public eprosima::fastdds::dds::DomainParticipantListener {
public:
    using TypeObserver = std::function<void(
        const TypeIdentity&, const eprosima::fastrtps::types::TypeInformation*)>;
    using ParticipantLocatorObserver = std::function<void(
        const eprosima::fastrtps::rtps::GUID_t&,
        const eprosima::fastrtps::ResourceLimitedVector<eprosima::fastrtps::rtps::Locator_t>&,
        const eprosima::fastrtps::ResourceLimitedVector<eprosima::fastrtps::rtps::Locator_t>&,
        bool)>;

    explicit DiscoveryListener(
        std::weak_ptr<DiscoveryGraph> graph, TypeObserver type_observer = {},
        ParticipantLocatorObserver locator_observer = {}) noexcept
    : graph_(std::move(graph)),
      type_observer_(std::move(type_observer)),
      locator_observer_(std::move(locator_observer)) {}
    // Publish construction before giving this pointer to Fast DDS, whose
    // listener callback thread is outside DMW's mutex/condition-variable
    // synchronization domain.
    void activate() noexcept { active_.store(true, std::memory_order_release); }
    void close_and_drain() noexcept {
        active_.store(false, std::memory_order_release);
        std::unique_lock lock(mutex_);
        accepting_ = false;
        cv_.wait(lock, [&] { return in_flight_ == 0; });
    }
    void on_participant_discovery(
        eprosima::fastdds::dds::DomainParticipant*,
        eprosima::fastrtps::rtps::ParticipantDiscoveryInfo&& info) override {
        const bool removed =
            (info.status ==
                 eprosima::fastrtps::rtps::ParticipantDiscoveryInfo::REMOVED_PARTICIPANT ||
             info.status ==
                 eprosima::fastrtps::rtps::ParticipantDiscoveryInfo::DROPPED_PARTICIPANT);
        guard([&](DiscoveryGraph& graph) {
            if (locator_observer_) {
                locator_observer_(
                    info.info.m_guid, info.info.default_locators.unicast,
                    info.info.metatraffic_locators.unicast, removed);
            }
            graph.apply_participant(
                info.info.m_guid.guidPrefix,
                removed ? DiscoveryChange::Removed : DiscoveryChange::Added);
        });
    }
    void on_subscriber_discovery(
        eprosima::fastdds::dds::DomainParticipant*,
        eprosima::fastrtps::rtps::ReaderDiscoveryInfo&& info) override {
        const auto type_name = info.info.typeName().to_string();
        TypeIdentity identity;
        const eprosima::fastrtps::types::TypeInformation* raw_info = nullptr;
        if (info.info.has_type_information()) {
            raw_info = &info.info.type_information().type_information;
            identity = capture_discovered_type_identity(*raw_info, type_name);
        } else if (!type_name.empty()) {
            identity = TypeIdentityAccess::create(type_name, {}, {});
        }
        auto partitions = info.info.m_qos.m_partition.names();
        endpoint(
            info.info.guid(), EndpointKind::Reader, info.info.topicName().to_string(), type_name,
            discovery_qos_or_unknown(info.info.m_qos),
            info.status == eprosima::fastrtps::rtps::ReaderDiscoveryInfo::REMOVED_READER,
            std::move(identity), raw_info, std::move(partitions));
    }
    void on_publisher_discovery(
        eprosima::fastdds::dds::DomainParticipant*,
        eprosima::fastrtps::rtps::WriterDiscoveryInfo&& info) override {
        const auto type_name = info.info.typeName().to_string();
        TypeIdentity identity;
        const eprosima::fastrtps::types::TypeInformation* raw_info = nullptr;
        if (info.info.has_type_information()) {
            raw_info = &info.info.type_information().type_information;
            identity = capture_discovered_type_identity(*raw_info, type_name);
        } else if (!type_name.empty()) {
            identity = TypeIdentityAccess::create(type_name, {}, {});
        }
        auto partitions = info.info.m_qos.m_partition.names();
        endpoint(
            info.info.guid(), EndpointKind::Writer, info.info.topicName().to_string(), type_name,
            discovery_qos_or_unknown(info.info.m_qos),
            info.status == eprosima::fastrtps::rtps::WriterDiscoveryInfo::REMOVED_WRITER,
            std::move(identity), raw_info, std::move(partitions));
    }

private:
    template <class F>
    void guard(F&& callback) noexcept {
        if (!active_.load(std::memory_order_acquire)) return;
        {
            std::lock_guard lock(mutex_);
            if (!accepting_) return;
            ++in_flight_;
        }
        if (auto graph = graph_.lock()) callback(*graph);
        {
            std::lock_guard lock(mutex_);
            if (--in_flight_ == 0) cv_.notify_all();
        }
    }
    void endpoint(
        const eprosima::fastrtps::rtps::GUID_t& guid, EndpointKind kind, std::string topic,
        std::string type, Qos qos, bool removed, TypeIdentity identity,
        const eprosima::fastrtps::types::TypeInformation* raw_info,
        std::vector<std::string> partitions) noexcept {
        guard([&](DiscoveryGraph& graph) {
            if (!removed && type_observer_ && identity.valid()) {
                type_observer_(identity, raw_info);
            }
            graph.apply_endpoint(
                guid, kind, std::move(topic), std::move(type),
                removed ? DiscoveryChange::Removed : DiscoveryChange::Added, std::move(qos),
                std::move(identity), std::move(partitions));
        });
    }
    std::weak_ptr<DiscoveryGraph> graph_;
    TypeObserver type_observer_;
    ParticipantLocatorObserver locator_observer_;
    std::atomic<bool> active_{false};
    RankedMutex<LockRank::ListenerState> mutex_;
    std::condition_variable_any cv_;
    bool accepting_{true};
    std::size_t in_flight_{0};
};

/// Move-only RAII handle that removes one local endpoint association when the
/// owning public endpoint is destroyed.
class LocalEndpointRegistration {
public:
    LocalEndpointRegistration() noexcept = default;

    LocalEndpointRegistration(
        std::shared_ptr<DiscoveryGraph> graph, eprosima::fastrtps::rtps::GUID_t guid) noexcept
    : graph_(std::move(graph)), guid_(guid), armed_(graph_ != nullptr) {}

    ~LocalEndpointRegistration() noexcept { reset(); }

    LocalEndpointRegistration(const LocalEndpointRegistration&) = delete;
    LocalEndpointRegistration& operator=(const LocalEndpointRegistration&) = delete;

    LocalEndpointRegistration(LocalEndpointRegistration&& other) noexcept
    : graph_(std::move(other.graph_)),
      guid_(other.guid_),
      armed_(std::exchange(other.armed_, false)) {}

    LocalEndpointRegistration& operator=(LocalEndpointRegistration&& other) noexcept {
        if (this != &other) {
            reset();
            graph_ = std::move(other.graph_);
            guid_ = other.guid_;
            armed_ = std::exchange(other.armed_, false);
        }
        return *this;
    }

    void reset() noexcept {
        if (armed_ && graph_) graph_->remove_local_endpoint(guid_);
        armed_ = false;
        graph_.reset();
    }

private:
    std::shared_ptr<DiscoveryGraph> graph_;
    eprosima::fastrtps::rtps::GUID_t guid_{};
    bool armed_{false};
};

/// Publish one local endpoint association and return its teardown handle.
inline LocalEndpointRegistration register_local_endpoint(
    const std::shared_ptr<DiscoveryGraph>& graph,
    const eprosima::fastrtps::rtps::GUID_t& guid, EndpointKind kind, std::string topic,
    std::string type, Qos qos, std::uint64_t node_id, TypeIdentity type_identity = {},
    std::vector<std::string> partitions = {}) {
    graph->add_local_endpoint(
        guid, kind, std::move(topic), std::move(type), node_id, std::move(qos),
        std::move(type_identity), std::move(partitions));
    return LocalEndpointRegistration(graph, guid);
}

}  // namespace dmw::impl

#endif  // DMW_IMPL__DISCOVERY_GRAPH_HPP_
