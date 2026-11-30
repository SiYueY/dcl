#ifndef DMW_DEPLOYMENT_OPTIONS_HPP_
#define DMW_DEPLOYMENT_OPTIONS_HPP_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace dmw {

enum class TransportPolicy { Default, UDPv4, SHM, UDPv4AndSHM };
enum class DiscoveryMode { Simple, DiscoveryServer };

struct NetworkEndpoint {
    std::string ipv4;
    std::uint16_t port;
};

struct FastDdsProfileRef {
    std::string xml_path;
    std::string participant_profile;
};

struct DeploymentOptions {
    std::optional<FastDdsProfileRef> profile;
    std::optional<TransportPolicy> transport;
    std::optional<std::vector<std::string>> interface_allowlist;
    std::optional<std::vector<NetworkEndpoint>> initial_peers;
    std::optional<DiscoveryMode> discovery;
    std::optional<std::vector<NetworkEndpoint>> discovery_servers;
};

struct NativeResourceLimits {
    std::size_t max_samples{4096};
    std::size_t max_instances{1024};
    std::size_t max_samples_per_instance{4096};
    std::size_t allocated_samples{32};
    std::size_t extra_samples{1};
    std::chrono::nanoseconds max_blocking_time{std::chrono::milliseconds(100)};
    std::size_t max_serialized_bytes{16777216};
    std::size_t max_history_payload_bytes{134217728};
    std::size_t max_context_history_payload_bytes{536870912};
    std::size_t max_nodes{256};
    std::size_t max_endpoints{4096};
    std::size_t max_discovered_participants{1024};
    std::size_t max_discovered_endpoints{16384};
    std::size_t max_metadata_bytes{4194304};
};

struct EffectiveDeployment {
    TransportPolicy transport;
    DiscoveryMode discovery;
    std::vector<std::string> interface_allowlist;
    std::vector<NetworkEndpoint> initial_peers;
    std::vector<NetworkEndpoint> discovery_servers;
    std::string profile_digest;
    NativeResourceLimits native_limits;
};

}  // namespace dmw

#endif  // DMW_DEPLOYMENT_OPTIONS_HPP_
