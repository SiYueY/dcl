#include "impl/deployment.hpp"

#include <arpa/inet.h>
#include <cstdint>
#include <limits>

namespace dmw::impl {

namespace {

bool valid_endpoint(const NetworkEndpoint& endpoint) noexcept {
    in_addr address{};
    return endpoint.port != 0 && endpoint.ipv4.find('\0') == std::string::npos &&
           inet_pton(AF_INET, endpoint.ipv4.c_str(), &address) == 1;
}

Result<void> invalid(const char* message) {
    return Result<void>::failure(Error(ErrorCode::InvalidArgument, message));
}

}  // namespace

Result<void> validate_deployment_options(const DeploymentOptions& options) {
    if (options.transport) {
        switch (*options.transport) {
            case TransportPolicy::Default:
            case TransportPolicy::UDPv4:
            case TransportPolicy::SHM:
            case TransportPolicy::UDPv4AndSHM:
                break;
            default:
                return invalid("Invalid transport policy");
        }
    }
    if (options.discovery && *options.discovery != DiscoveryMode::Simple &&
        *options.discovery != DiscoveryMode::DiscoveryServer) {
        return invalid("Invalid discovery mode");
    }
    if (options.profile &&
        (options.profile->xml_path.empty() || options.profile->participant_profile.empty())) {
        return invalid("An explicit XML file and participant profile are required");
    }
    for (const auto* endpoints : {&options.initial_peers, &options.discovery_servers}) {
        if (!*endpoints) continue;
        for (const auto& endpoint : **endpoints) {
            if (!valid_endpoint(endpoint)) return invalid("Invalid IPv4 endpoint or port");
        }
    }
    if (options.interface_allowlist) {
        for (const auto& interface : *options.interface_allowlist) {
            if (interface.empty() || interface.find('\0') != std::string::npos) {
                return invalid("Invalid interface allowlist entry");
            }
        }
    }

    const bool has_peers = options.initial_peers && !options.initial_peers->empty();
    const bool has_servers = options.discovery_servers && !options.discovery_servers->empty();
    if (options.discovery == DiscoveryMode::Simple && has_servers) {
        return invalid("Simple discovery cannot use discovery servers");
    }
    if (options.discovery == DiscoveryMode::DiscoveryServer && !has_servers &&
        (!options.profile || options.discovery_servers)) {
        return invalid("DiscoveryServer mode requires at least one server");
    }
    if (options.transport == TransportPolicy::SHM && (has_peers || has_servers)) {
        return invalid("SHM-only transport cannot use network peers or servers");
    }
    return Result<void>::success();
}

Result<void> validate_native_limits(const NativeResourceLimits& limits) {
    constexpr auto maximum = static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max());
    for (const auto count :
         {limits.max_samples, limits.max_instances, limits.max_samples_per_instance,
          limits.extra_samples}) {
        if (count == 0 || count > maximum) return invalid("Invalid native history count limit");
    }
    if (limits.allocated_samples > limits.max_samples ||
        limits.extra_samples > maximum - limits.max_samples) {
        return invalid("Native history slot count exceeds its limit");
    }
    for (const auto count :
         {limits.max_serialized_bytes, limits.max_nodes, limits.max_endpoints,
          limits.max_discovered_participants, limits.max_discovered_endpoints,
          limits.max_metadata_bytes}) {
        if (count == 0) return invalid("Native resource limits must be positive");
    }
    if (limits.max_live_serialized_payload_bytes < limits.max_serialized_bytes) {
        return invalid("Live serialized payload budget must cover the single payload limit");
    }
    if (limits.max_serialized_bytes > std::numeric_limits<std::uint32_t>::max()) {
        return invalid("Serialized payload limit exceeds the native representation");
    }
    if (limits.max_blocking_time < std::chrono::nanoseconds::zero() ||
        std::chrono::duration_cast<std::chrono::seconds>(limits.max_blocking_time).count() >=
            std::numeric_limits<std::int32_t>::max()) {
        return invalid("Invalid native maximum blocking time");
    }
    return Result<void>::success();
}

}  // namespace dmw::impl
