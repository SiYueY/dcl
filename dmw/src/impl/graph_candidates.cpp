#include "impl/graph_candidates.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "impl/identity.hpp"

namespace dmw::impl {

namespace {

struct ActionRoleKey {
    ActionEndpointRole role{ActionEndpointRole::Feedback};
    EndpointKind kind{EndpointKind::Writer};

    bool operator<(const ActionRoleKey& other) const noexcept {
        return std::tie(role, kind) < std::tie(other.role, other.kind);
    }
};

struct ActionGroup {
    std::string action_name;
    std::map<ActionRoleKey, EndpointCandidate> endpoints;

    const EndpointCandidate* find(ActionEndpointRole role, EndpointKind kind) const {
        const auto found = endpoints.find(ActionRoleKey{role, kind});
        return found == endpoints.end() ? nullptr : &found->second;
    }
};

}  // namespace

bool candidate_is_publisher(const EndpointCandidate& candidate) noexcept {
    return candidate.native_kind == EndpointKind::Writer;
}

std::string participant_key(const eprosima::fastrtps::rtps::GuidPrefix_t& prefix) {
    return std::string(reinterpret_cast<const char*>(prefix.value), sizeof(prefix.value));
}

std::string candidate_composition_key(RuntimeMode mode, const EndpointCandidate& candidate) {
    if (candidate.has_node) {
        return candidate.node_namespace + std::string(1, '\0') + candidate.node_name;
    }
    // Metadata is authoritative in ROS 2 mode.  Keep an unassociated endpoint
    // isolated rather than allowing it to compose with a different Node.
    if (mode == RuntimeMode::ROS2) {
        return std::string("?") + std::string(
                                      reinterpret_cast<const char*>(candidate.gid.data.data()),
                                      candidate.gid.data.size());
    }
    return {};
}

std::vector<EndpointCandidate> collect_endpoint_candidates(
    RuntimeMode mode, const GraphView& view) {
    std::unordered_map<std::uint64_t, const LocalNodeRecord*> nodes_by_id;
    for (const auto& node : view.local_nodes) nodes_by_id.emplace(node.id, &node);

    // Node association published by remote peers, keyed by endpoint GUID.
    // Only PresentValid snapshots contribute associations; PresentEmpty and
    // Conflict explicitly carry no Node association.
    std::map<std::array<std::uint8_t, kDdsGuidSize>, const RemoteNodeRecord*> remote_by_gid;
    for (const auto& participant : view.remote_nodes) {
        if (participant.status != RemoteMetadataStatus::PresentValid) continue;
        for (const auto& node : participant.nodes) {
            for (const auto& gid : node.reader_gids) {
                remote_by_gid.emplace(gid, &node);
            }
            for (const auto& gid : node.writer_gids) {
                remote_by_gid.emplace(gid, &node);
            }
        }
    }

    const auto make_participant_gid = [](const eprosima::fastrtps::rtps::GuidPrefix_t& prefix) {
        return to_gid(eprosima::fastrtps::rtps::GUID_t(
            prefix, eprosima::fastrtps::rtps::c_EntityId_RTPSParticipant));
    };

    std::vector<EndpointCandidate> candidates;
    std::unordered_set<Gid, GidHash> local_gids;

    for (const auto& local : view.local_endpoints) {
        if (local.topic == kGraphMetadataTopicName || is_internal_statistics_topic(local.topic)) {
            continue;  // internal transport
        }
        const auto normalized = normalize_endpoint_name(mode, local.topic);
        if (!normalized) continue;
        EndpointCandidate candidate;
        candidate.gid = to_gid(local.guid);
        candidate.participant_gid = make_participant_gid(local.guid.guidPrefix);
        candidate.native_kind = local.kind;
        candidate.role = normalized->role;
        candidate.logical_name = normalized->logical_name;
        candidate.wire_type = local.type;
        candidate.qos = local.qos;
        candidate.type_identity = local.type_identity;
        candidate.partitions = local.partitions;
        candidate.participant_key = participant_key(local.guid.guidPrefix);
        if (const auto node = nodes_by_id.find(local.node_id); node != nodes_by_id.end()) {
            candidate.node_name = node->second->name;
            candidate.node_namespace = node->second->node_namespace;
            candidate.has_node = true;
        }
        local_gids.insert(candidate.gid);
        candidates.push_back(std::move(candidate));
    }

    for (const auto& remote : view.endpoints) {
        if (remote.lifecycle == DiscoveryChange::Removed) continue;
        if (remote.participant && remote.participant->lifecycle == DiscoveryChange::Removed) {
            continue;
        }
        // The graph metadata and Fast DDS statistics transports are internal
        // channels and are never part of the user-visible graph.
        if (remote.topic == kGraphMetadataTopicName ||
            is_internal_statistics_topic(remote.topic)) {
            continue;
        }
        const auto gid = to_gid(remote.guid);
        if (local_gids.count(gid) != 0) continue;  // local metadata wins
        const auto normalized = normalize_endpoint_name(mode, remote.topic);
        if (!normalized) continue;
        EndpointCandidate candidate;
        candidate.gid = gid;
        candidate.participant_gid = make_participant_gid(remote.guid.guidPrefix);
        candidate.native_kind = remote.kind;
        candidate.role = normalized->role;
        candidate.logical_name = normalized->logical_name;
        candidate.wire_type = remote.type;
        candidate.qos = remote.qos;
        candidate.type_identity = remote.type_identity;
        candidate.partitions = remote.partitions;
        candidate.participant_key = participant_key(remote.guid.guidPrefix);
        const auto association = remote_by_gid.find(candidate.gid.data);
        if (association != remote_by_gid.end()) {
            candidate.node_name = association->second->node_name;
            candidate.node_namespace = association->second->node_namespace;
            candidate.has_node = true;
        }
        candidates.push_back(std::move(candidate));
    }
    return candidates;
}

std::vector<ActionCandidate> compose_action_candidates(
    RuntimeMode mode, const std::vector<EndpointCandidate>& candidates) {
    // Action composition: all eight physical endpoints must live in the same
    // participant before DMW reports an Action candidate.
    std::map<std::string, ActionGroup> groups;
    for (const auto& candidate : candidates) {
        const NormalizedEndpointName normalized{candidate.logical_name, candidate.role};
        const auto classified = classify_action_endpoint(normalized);
        if (!classified) continue;
        auto& group = groups
            [candidate.participant_key + "|" + classified->action_name + "|" +
             candidate_composition_key(mode, candidate)];
        group.action_name = classified->action_name;
        group.endpoints.insert({ActionRoleKey{classified->role, candidate.native_kind}, candidate});
    }

    std::vector<ActionCandidate> result;
    for (const auto& entry : groups) {
        const ActionGroup& group = entry.second;
        ActionCandidate candidate;
        candidate.action_name = group.action_name;
        candidate.participant_key = entry.first.substr(0, entry.first.find('|'));

        const auto* send_goal_reader =
            group.find(ActionEndpointRole::SendGoalRequest, EndpointKind::Reader);
        const auto* send_goal_writer =
            group.find(ActionEndpointRole::SendGoalResponse, EndpointKind::Writer);
        const auto* cancel_goal_reader =
            group.find(ActionEndpointRole::CancelGoalRequest, EndpointKind::Reader);
        const auto* cancel_goal_writer =
            group.find(ActionEndpointRole::CancelGoalResponse, EndpointKind::Writer);
        const auto* get_result_reader =
            group.find(ActionEndpointRole::GetResultRequest, EndpointKind::Reader);
        const auto* get_result_writer =
            group.find(ActionEndpointRole::GetResultResponse, EndpointKind::Writer);
        const auto* feedback_writer =
            group.find(ActionEndpointRole::Feedback, EndpointKind::Writer);
        const auto* status_writer = group.find(ActionEndpointRole::Status, EndpointKind::Writer);
        if (send_goal_reader && send_goal_writer && cancel_goal_reader && cancel_goal_writer &&
            get_result_reader && get_result_writer && feedback_writer && status_writer) {
            candidate.has_server = true;
            candidate.server_gids = {send_goal_reader->gid,   send_goal_writer->gid,
                                     cancel_goal_reader->gid, cancel_goal_writer->gid,
                                     get_result_reader->gid,  get_result_writer->gid,
                                     feedback_writer->gid,    status_writer->gid};
            if (send_goal_reader->has_node) {
                candidate.server_node_name = send_goal_reader->node_name;
                candidate.server_node_namespace = send_goal_reader->node_namespace;
            }
        }

        const auto* send_goal_request_writer =
            group.find(ActionEndpointRole::SendGoalRequest, EndpointKind::Writer);
        const auto* send_goal_response_reader =
            group.find(ActionEndpointRole::SendGoalResponse, EndpointKind::Reader);
        const auto* cancel_goal_request_writer =
            group.find(ActionEndpointRole::CancelGoalRequest, EndpointKind::Writer);
        const auto* cancel_goal_response_reader =
            group.find(ActionEndpointRole::CancelGoalResponse, EndpointKind::Reader);
        const auto* get_result_request_writer =
            group.find(ActionEndpointRole::GetResultRequest, EndpointKind::Writer);
        const auto* get_result_response_reader =
            group.find(ActionEndpointRole::GetResultResponse, EndpointKind::Reader);
        const auto* feedback_reader =
            group.find(ActionEndpointRole::Feedback, EndpointKind::Reader);
        const auto* status_reader = group.find(ActionEndpointRole::Status, EndpointKind::Reader);
        if (send_goal_request_writer && send_goal_response_reader && cancel_goal_request_writer &&
            cancel_goal_response_reader && get_result_request_writer &&
            get_result_response_reader && feedback_reader && status_reader) {
            candidate.has_client = true;
            candidate.client_gids = {
                send_goal_request_writer->gid,
                send_goal_response_reader->gid,
                cancel_goal_request_writer->gid,
                cancel_goal_response_reader->gid,
                get_result_request_writer->gid,
                get_result_response_reader->gid,
                feedback_reader->gid,
                status_reader->gid};
            if (send_goal_request_writer->has_node) {
                candidate.client_node_name = send_goal_request_writer->node_name;
                candidate.client_node_namespace = send_goal_request_writer->node_namespace;
            }
        }
        result.push_back(std::move(candidate));
    }
    return result;
}

namespace {

const EndpointCandidate* find_endpoint(
    const std::vector<EndpointCandidate>& candidates, const std::string& participant,
    const std::string& logical_name, GraphEndpointRole role, EndpointKind kind,
    const std::string& wire_type, RuntimeMode mode, const std::string& composition_key) {
    for (const auto& candidate : candidates) {
        if (candidate.participant_key != participant) continue;
        if (candidate.native_kind != kind || candidate.role != role) continue;
        if (candidate.logical_name != logical_name) continue;
        if (candidate.wire_type != wire_type) continue;
        if (candidate_composition_key(mode, candidate) != composition_key) continue;
        return &candidate;
    }
    return nullptr;
}

bool qos_compatible(const Qos& publisher, const Qos& subscriber) {
    const auto compatibility = check_qos_compatibility(publisher, subscriber);
    return compatibility.compatibility != QosCompatibility::Incompatible;
}

bool action_server_composition_complete(
    const std::vector<EndpointCandidate>& candidates, const std::string& participant,
    const ActionEndpointNames& names, const ActionEndpointTypes& types, RuntimeMode mode,
    const std::string& composition_key, const ActionClientEndpointQos* client_qos) {
    const auto* send_goal_request = find_endpoint(
        candidates, participant, names.send_goal, GraphEndpointRole::ServiceRequest,
        EndpointKind::Reader, types.send_goal_request, mode, composition_key);
    const auto* send_goal_response = find_endpoint(
        candidates, participant, names.send_goal, GraphEndpointRole::ServiceResponse,
        EndpointKind::Writer, types.send_goal_response, mode, composition_key);
    const auto* cancel_goal_request = find_endpoint(
        candidates, participant, names.cancel_goal, GraphEndpointRole::ServiceRequest,
        EndpointKind::Reader, types.cancel_goal_request, mode, composition_key);
    const auto* cancel_goal_response = find_endpoint(
        candidates, participant, names.cancel_goal, GraphEndpointRole::ServiceResponse,
        EndpointKind::Writer, types.cancel_goal_response, mode, composition_key);
    const auto* get_result_request = find_endpoint(
        candidates, participant, names.get_result, GraphEndpointRole::ServiceRequest,
        EndpointKind::Reader, types.get_result_request, mode, composition_key);
    const auto* get_result_response = find_endpoint(
        candidates, participant, names.get_result, GraphEndpointRole::ServiceResponse,
        EndpointKind::Writer, types.get_result_response, mode, composition_key);
    const auto* feedback = find_endpoint(
        candidates, participant, names.feedback, GraphEndpointRole::Topic, EndpointKind::Writer,
        types.feedback, mode, composition_key);
    const auto* status = find_endpoint(
        candidates, participant, names.status, GraphEndpointRole::Topic, EndpointKind::Writer,
        types.status, mode, composition_key);
    if (!(send_goal_request && send_goal_response && cancel_goal_request && cancel_goal_response &&
          get_result_request && get_result_response && feedback && status))
        return false;
    if (!client_qos) return true;
    return qos_compatible(client_qos->send_goal_request_writer, send_goal_request->qos) &&
           qos_compatible(send_goal_response->qos, client_qos->send_goal_response_reader) &&
           qos_compatible(client_qos->cancel_goal_request_writer, cancel_goal_request->qos) &&
           qos_compatible(cancel_goal_response->qos, client_qos->cancel_goal_response_reader) &&
           qos_compatible(client_qos->get_result_request_writer, get_result_request->qos) &&
           qos_compatible(get_result_response->qos, client_qos->get_result_response_reader) &&
           qos_compatible(feedback->qos, client_qos->feedback_reader) &&
           qos_compatible(status->qos, client_qos->status_reader);
}

bool action_server_structural_unique(
    const std::vector<EndpointCandidate>& candidates, const std::string& participant,
    const ActionEndpointNames& names, const ActionEndpointTypes& types,
    const ActionClientEndpointQos* client_qos) {
    auto unique_role = [&](const std::string& logical_name, GraphEndpointRole role,
                           EndpointKind kind, const std::string& wire_type)
        -> const EndpointCandidate* {
        const EndpointCandidate* match = nullptr;
        std::size_t count = 0;
        for (const auto& candidate : candidates) {
            if (candidate.participant_key != participant) continue;
            if (candidate.native_kind != kind || candidate.role != role) continue;
            if (candidate.logical_name != logical_name) continue;
            if (candidate.wire_type != wire_type) continue;
            match = &candidate;
            ++count;
            if (count > 1) return nullptr;  // role ambiguity forbids structural fallback
        }
        return count == 1 ? match : nullptr;
    };

    const auto* send_goal_request = unique_role(
        names.send_goal, GraphEndpointRole::ServiceRequest, EndpointKind::Reader,
        types.send_goal_request);
    const auto* send_goal_response = unique_role(
        names.send_goal, GraphEndpointRole::ServiceResponse, EndpointKind::Writer,
        types.send_goal_response);
    const auto* cancel_goal_request = unique_role(
        names.cancel_goal, GraphEndpointRole::ServiceRequest, EndpointKind::Reader,
        types.cancel_goal_request);
    const auto* cancel_goal_response = unique_role(
        names.cancel_goal, GraphEndpointRole::ServiceResponse, EndpointKind::Writer,
        types.cancel_goal_response);
    const auto* get_result_request = unique_role(
        names.get_result, GraphEndpointRole::ServiceRequest, EndpointKind::Reader,
        types.get_result_request);
    const auto* get_result_response = unique_role(
        names.get_result, GraphEndpointRole::ServiceResponse, EndpointKind::Writer,
        types.get_result_response);
    const auto* feedback =
        unique_role(names.feedback, GraphEndpointRole::Topic, EndpointKind::Writer, types.feedback);
    const auto* status =
        unique_role(names.status, GraphEndpointRole::Topic, EndpointKind::Writer, types.status);

    if (!(send_goal_request && send_goal_response && cancel_goal_request && cancel_goal_response &&
          get_result_request && get_result_response && feedback && status)) {
        return false;
    }
    if (!client_qos) return true;
    return qos_compatible(client_qos->send_goal_request_writer, send_goal_request->qos) &&
           qos_compatible(send_goal_response->qos, client_qos->send_goal_response_reader) &&
           qos_compatible(client_qos->cancel_goal_request_writer, cancel_goal_request->qos) &&
           qos_compatible(cancel_goal_response->qos, client_qos->cancel_goal_response_reader) &&
           qos_compatible(client_qos->get_result_request_writer, get_result_request->qos) &&
           qos_compatible(get_result_response->qos, client_qos->get_result_response_reader) &&
           qos_compatible(feedback->qos, client_qos->feedback_reader) &&
           qos_compatible(status->qos, client_qos->status_reader);
}

bool participant_has_action_server(
    const std::vector<EndpointCandidate>& candidates, const std::string& participant,
    const ActionEndpointNames& names, const ActionEndpointTypes& types, RuntimeMode mode,
    const ActionClientEndpointQos* client_qos, const GraphView* view) {
    if (mode == RuntimeMode::ROS2 && view != nullptr) {
        // Check if this participant is our local participant.
        bool is_local = false;
        for (const auto& local : view->local_endpoints) {
            if (participant_key(local.guid.guidPrefix) == participant) {
                is_local = true;
                break;
            }
        }
        if (!is_local) {
            std::uint64_t current_generation = 0;
            for (const auto& p : view->participants) {
                if (participant_key(p.prefix) == participant) {
                    if (p.lifecycle == DiscoveryChange::Removed) return false;
                    current_generation = p.generation;
                    break;
                }
            }
            RemoteMetadataStatus status = RemoteMetadataStatus::Absent;
            for (const auto& rn : view->remote_nodes) {
                if (participant_key(rn.prefix) == participant &&
                    rn.generation == current_generation) {
                    status = rn.status;
                    break;
                }
            }
            if (status == RemoteMetadataStatus::PresentEmpty ||
                status == RemoteMetadataStatus::Conflict) {
                return false;
            }
            if (status == RemoteMetadataStatus::Absent) {
                return action_server_structural_unique(
                    candidates, participant, names, types, client_qos);
            }
        }
    }

    std::set<std::string> compositions;
    for (const auto& candidate : candidates) {
        if (candidate.participant_key == participant) {
            compositions.insert(candidate_composition_key(mode, candidate));
        }
    }
    return std::any_of(compositions.begin(), compositions.end(), [&](const auto& composition) {
        return action_server_composition_complete(
            candidates, participant, names, types, mode, composition, client_qos);
    });
}

}  // namespace

bool has_action_server(
    const std::vector<EndpointCandidate>& candidates, const ActionEndpointNames& names,
    const ActionEndpointTypes& types, RuntimeMode mode, const ActionClientEndpointQos* client_qos,
    const GraphView* view) {
    std::set<std::string> participants;
    for (const auto& candidate : candidates) participants.insert(candidate.participant_key);
    for (const auto& participant : participants) {
        if (participant_has_action_server(
                candidates, participant, names, types, mode, client_qos, view))
            return true;
    }
    return false;
}

}  // namespace dmw::impl
