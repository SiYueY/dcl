#include "impl/native_deployment.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <memory>
#include <netinet/in.h>

#include <fastdds/rtps/common/Locator.h>
#include <fastdds/rtps/attributes/ServerAttributes.h>
#include <fastdds/rtps/transport/UDPv4TransportDescriptor.h>
#include <fastdds/rtps/transport/shared_mem/SharedMemTransportDescriptor.h>
#include <fastrtps/utils/IPLocator.h>

#include "impl/deployment.hpp"
#include "impl/participant_profile.hpp"

namespace dmw::impl {
namespace {

namespace rtps = eprosima::fastdds::rtps;
using eprosima::fastrtps::rtps::DiscoveryProtocol_t;
using eprosima::fastrtps::rtps::IPLocator;
using eprosima::fastrtps::rtps::Locator_t;

Error invalid(const char* message) { return Error(ErrorCode::InvalidArgument, message); }

Result<std::vector<std::string>> resolve_interfaces(const std::vector<std::string>& requested) {
    if (requested.empty()) return Result<std::vector<std::string>>::success({});
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) {
        return Result<std::vector<std::string>>::failure(
            Error(ErrorCode::InvalidState, "Cannot enumerate local interfaces"));
    }

    const std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> owner(list, &freeifaddrs);
    std::vector<std::string> resolved;
    for (const auto& item : requested) {
        bool found = false;
        for (auto* interface = list; interface; interface = interface->ifa_next) {
            if (!interface->ifa_addr || interface->ifa_addr->sa_family != AF_INET) continue;
            char address[INET_ADDRSTRLEN];
            const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(interface->ifa_addr);
            if (!inet_ntop(AF_INET, &ipv4->sin_addr, address, sizeof(address))) continue;
            if (item != interface->ifa_name && item != address) continue;
            found = true;
            if (std::find(resolved.begin(), resolved.end(), address) == resolved.end())
                resolved.emplace_back(address);
        }
        if (!found)
            return Result<std::vector<std::string>>::failure(
                invalid("Allowlist entry is not a local IPv4 interface"));
    }
    return Result<std::vector<std::string>>::success(std::move(resolved));
}

void set_transport(eprosima::fastdds::dds::TransportConfigQos& transport, TransportPolicy policy) {
    transport.use_builtin_transports = false;
    transport.user_transports.clear();
    if (policy != TransportPolicy::SHM)
        transport.user_transports.push_back(std::make_shared<rtps::UDPv4TransportDescriptor>());
    if (policy != TransportPolicy::UDPv4)
        transport.user_transports.push_back(std::make_shared<rtps::SharedMemTransportDescriptor>());
}

Result<TransportPolicy> transport_policy(
    const eprosima::fastdds::dds::TransportConfigQos& transport) {
    bool udp = transport.use_builtin_transports;
    bool shm = transport.use_builtin_transports;
    for (const auto& descriptor : transport.user_transports) {
        if (std::dynamic_pointer_cast<rtps::UDPv4TransportDescriptor>(descriptor))
            udp = true;
        else if (std::dynamic_pointer_cast<rtps::SharedMemTransportDescriptor>(descriptor))
            shm = true;
        else
            return Result<TransportPolicy>::failure(Error(
                ErrorCode::Unsupported, "Profile transport has no portable transport policy"));
    }
    if (!udp && !shm) return Result<TransportPolicy>::failure(invalid("No transport is enabled"));
    return Result<TransportPolicy>::success(
        udp ? (shm ? TransportPolicy::UDPv4AndSHM : TransportPolicy::UDPv4) : TransportPolicy::SHM);
}

Result<NetworkEndpoint> network_endpoint(const Locator_t& locator) {
    if (locator.kind != LOCATOR_KIND_UDPv4 || locator.port == 0 || locator.port > 65535) {
        return Result<NetworkEndpoint>::failure(
            Error(ErrorCode::Unsupported, "Locator has no portable IPv4 endpoint"));
    }
    return Result<NetworkEndpoint>::success(
        {IPLocator::toIPv4string(locator), static_cast<std::uint16_t>(locator.port)});
}

Locator_t locator(const NetworkEndpoint& endpoint) {
    Locator_t result;
    result.kind = LOCATOR_KIND_UDPv4;
    result.port = endpoint.port;
    IPLocator::setIPv4(result, endpoint.ipv4);
    return result;
}

Result<void> configure_transport(const DeploymentOptions& options, PreparedDeployment& result) {
    auto& transport = result.qos.transport();
    if (options.transport || !options.profile)
        set_transport(transport, options.transport.value_or(TransportPolicy::Default));
    if (transport.use_builtin_transports) {
        transport.use_builtin_transports = false;
        transport.user_transports.push_back(std::make_shared<rtps::UDPv4TransportDescriptor>());
        transport.user_transports.push_back(std::make_shared<rtps::SharedMemTransportDescriptor>());
    }
    // Factory QoS copies share descriptor pointers. Clone before applying any
    // local overrides so later Contexts still see the original snapshot.
    for (auto& descriptor : transport.user_transports) {
        if (auto udp = std::dynamic_pointer_cast<rtps::UDPv4TransportDescriptor>(descriptor)) {
            descriptor = std::make_shared<rtps::UDPv4TransportDescriptor>(*udp);
        }
    }
    if (options.interface_allowlist) {
        auto interfaces = resolve_interfaces(*options.interface_allowlist);
        if (!interfaces) return Result<void>::failure(std::move(interfaces.error()));
        for (const auto& descriptor : transport.user_transports) {
            if (auto udp = std::dynamic_pointer_cast<rtps::UDPv4TransportDescriptor>(descriptor)) {
                udp->interfaceWhiteList = interfaces.value();
            }
        }
    }
    auto policy = transport_policy(transport);
    if (!policy) return Result<void>::failure(std::move(policy.error()));
    result.effective.transport = policy.value();
    if (!transport.use_builtin_transports) {
        bool unrestricted = false;
        for (const auto& descriptor : transport.user_transports) {
            if (const auto udp =
                    std::dynamic_pointer_cast<rtps::UDPv4TransportDescriptor>(descriptor)) {
                auto resolved = resolve_interfaces(udp->interfaceWhiteList);
                if (!resolved) return Result<void>::failure(std::move(resolved.error()));
                udp->interfaceWhiteList = std::move(resolved.value());
                unrestricted |= udp->interfaceWhiteList.empty();
                for (const auto& address : udp->interfaceWhiteList) {
                    auto& entries = result.effective.interface_allowlist;
                    if (std::find(entries.begin(), entries.end(), address) == entries.end())
                        entries.push_back(address);
                }
            }
        }
        if (unrestricted) result.effective.interface_allowlist.clear();
    }
    return Result<void>::success();
}

Result<void> configure_discovery(const DeploymentOptions& options, PreparedDeployment& result) {
    auto& builtin = result.qos.wire_protocol().builtin;
    if (options.initial_peers) {
        builtin.initialPeersList.clear();
        for (const auto& endpoint : *options.initial_peers)
            builtin.initialPeersList.push_back(locator(endpoint));
    }
    for (const auto& peer : builtin.initialPeersList) {
        auto endpoint = network_endpoint(peer);
        if (!endpoint) return Result<void>::failure(std::move(endpoint.error()));
        result.effective.initial_peers.push_back(std::move(endpoint.value()));
    }
    auto& discovery = builtin.discovery_config;
    if (options.discovery)
        discovery.discoveryProtocol = *options.discovery == DiscoveryMode::Simple
                                          ? DiscoveryProtocol_t::SIMPLE
                                          : DiscoveryProtocol_t::CLIENT;
    if (options.discovery_servers) {
        auto inherited = discovery.m_DiscoveryServers;
        discovery.m_DiscoveryServers.clear();
        std::size_t server_id = 0;
        for (const auto& endpoint : *options.discovery_servers) {
            const auto address = locator(endpoint);
            const auto found =
                std::find_if(inherited.begin(), inherited.end(), [&](const auto& server) {
                    const auto& addresses = server.metatrafficUnicastLocatorList;
                    return std::find(addresses.begin(), addresses.end(), address) !=
                           addresses.end();
                });
            rtps::RemoteServerAttributes server;
            if (found != inherited.end()) {
                server = *found;
            } else if (
                server_id >= 256 || !rtps::get_server_client_default_guidPrefix(
                                        static_cast<int>(server_id), server.guidPrefix)) {
                return Result<void>::failure(
                    invalid("Discovery server index exceeds the native server ID range"));
            }
            // Endpoint-only entries use the Fast DDS CLI / ROS_DISCOVERY_SERVER
            // list-position convention. A matching profile keeps its explicit GUID.
            ++server_id;
            server.metatrafficUnicastLocatorList.clear();
            server.metatrafficUnicastLocatorList.push_back(address);
            server.metatrafficMulticastLocatorList.clear();
            discovery.m_DiscoveryServers.push_back(std::move(server));
        }
    }
    if (discovery.discoveryProtocol == DiscoveryProtocol_t::SIMPLE)
        result.effective.discovery = DiscoveryMode::Simple;
    else if (discovery.discoveryProtocol == DiscoveryProtocol_t::CLIENT)
        result.effective.discovery = DiscoveryMode::DiscoveryServer;
    else
        return Result<void>::failure(
            Error(ErrorCode::Unsupported, "Profile discovery role has no portable discovery mode"));
    for (const auto& server : discovery.m_DiscoveryServers) {
        for (const auto& address : server.metatrafficUnicastLocatorList) {
            auto endpoint = network_endpoint(address);
            if (!endpoint) return Result<void>::failure(std::move(endpoint.error()));
            result.effective.discovery_servers.push_back(std::move(endpoint.value()));
        }
    }
    return Result<void>::success();
}

}  // namespace

Result<PreparedDeployment> prepare_deployment(
    const DeploymentOptions& options, const NativeResourceLimits& limits, RuntimeMode mode) {
    if (mode != RuntimeMode::DDS && mode != RuntimeMode::ROS2) {
        return Result<PreparedDeployment>::failure(invalid("Invalid RuntimeMode"));
    }

    auto valid = validate_deployment_options(options);
    if (!valid) return Result<PreparedDeployment>::failure(std::move(valid.error()));
    valid = validate_native_limits(limits);
    if (!valid) return Result<PreparedDeployment>::failure(std::move(valid.error()));

    PreparedDeployment result;
    result.effective.native_limits = limits;

    if (options.profile) {
        auto profile = load_participant_profile(*options.profile);
        if (!profile) return Result<PreparedDeployment>::failure(std::move(profile.error()));
        const auto& builtin = profile.value().qos.wire_protocol().builtin;
        if (builtin.typelookup_config.use_client || builtin.typelookup_config.use_server) {
            return Result<PreparedDeployment>::failure(
                invalid("Profile requests unsupported active TypeLookup"));
        }
        const auto memory = eprosima::fastrtps::rtps::PREALLOCATED_WITH_REALLOC_MEMORY_MODE;
        if (mode == RuntimeMode::ROS2 && ((profile.value().explicit_reader_history &&
                                           builtin.readerHistoryMemoryPolicy != memory) ||
                                          (profile.value().explicit_writer_history &&
                                           builtin.writerHistoryMemoryPolicy != memory))) {
            return Result<PreparedDeployment>::failure(
                invalid("Profile conflicts with ROS 2 discovery history policy"));
        }
        result.qos = std::move(profile.value().qos);
        result.effective.profile_digest = std::move(profile.value().digest);
    }

    valid = configure_transport(options, result);
    if (!valid) return Result<PreparedDeployment>::failure(std::move(valid.error()));

    auto& builtin = result.qos.wire_protocol().builtin;
    if (mode == RuntimeMode::ROS2) {
        builtin.readerHistoryMemoryPolicy =
            eprosima::fastrtps::rtps::PREALLOCATED_WITH_REALLOC_MEMORY_MODE;
        builtin.writerHistoryMemoryPolicy =
            eprosima::fastrtps::rtps::PREALLOCATED_WITH_REALLOC_MEMORY_MODE;
    }

    valid = configure_discovery(options, result);
    if (!valid) return Result<PreparedDeployment>::failure(std::move(valid.error()));

    DeploymentOptions effective;
    effective.transport = result.effective.transport;
    effective.discovery = result.effective.discovery;
    effective.initial_peers = result.effective.initial_peers;
    effective.discovery_servers = result.effective.discovery_servers;
    valid = validate_deployment_options(effective);
    if (!valid) return Result<PreparedDeployment>::failure(std::move(valid.error()));

    return Result<PreparedDeployment>::success(std::move(result));
}

}  // namespace dmw::impl
