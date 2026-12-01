#ifndef DMW_GRAPH_HPP_
#define DMW_GRAPH_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "dmw/gid.hpp"
#include "dmw/qos.hpp"
#include "dmw/type_identity.hpp"

namespace dmw {

/// Monotonic revision of the public-observable graph state.
using GraphRevision = std::uint64_t;

struct NodeGraphInfo {
    std::string node_name;
    std::string node_namespace;
};

enum class EndpointKind { Publisher, Subscriber };

/// One discovered topic endpoint.  `node_name`/`node_namespace` stay empty when
/// DMW cannot prove a Node association; Participant names are never guessed.
struct TopicEndpointInfo {
    Gid endpoint_gid{};
    EndpointKind kind{EndpointKind::Publisher};
    std::string node_name;
    std::string node_namespace;
    std::string topic_name;
    std::string wire_type;
    Qos qos;
    Gid participant_gid{};
    TypeIdentity type_identity;
    std::vector<std::string> partitions;
};

enum class ServiceEndpointKind { Client, Server };

/// One participant-consistent Client/Server candidate composition.
struct ServiceEndpointInfo {
    ServiceEndpointKind kind;
    std::string node_name;
    std::string node_namespace;
    std::string service_name;
    Gid request_endpoint_gid;
    Gid response_endpoint_gid;
    std::string request_wire_type;
    std::string response_wire_type;
};

enum class ActionEndpointKind { Client, Server };

/// Constituent endpoint identities of one composed logical Action candidate.
struct ActionEndpointInfo {
    ActionEndpointKind kind;
    std::string node_name;
    std::string node_namespace;
    std::string action_name;
    std::vector<Gid> endpoint_gids;
};

/// Revision delta carried by one GraphEvent::take().
struct GraphChangeInfo {
    GraphRevision previous;
    GraphRevision current;
};

struct TopicGraphInfo {
    std::string topic_name;
    std::vector<TopicEndpointInfo> endpoints;
};

struct ServiceGraphInfo {
    std::string service_name;
    std::vector<ServiceEndpointInfo> endpoints;
};

struct ActionGraphInfo {
    std::string action_name;
    std::vector<ActionEndpointInfo> endpoints;
};

/// One internally consistent snapshot of the whole graph at `revision`.
struct GraphSnapshot {
    GraphRevision revision;
    bool degraded;
    std::vector<NodeGraphInfo> nodes;
    std::vector<TopicGraphInfo> topics;
    std::vector<ServiceGraphInfo> services;
    std::vector<ActionGraphInfo> actions;
};

}  // namespace dmw

#endif  // DMW_GRAPH_HPP_
