#include <cassert>
#include <chrono>
#include <limits>

#include "dmw/context.hpp"
#include "impl/deployment.hpp"
#include "impl/native_deployment.hpp"

int main() {
    dmw::NativeResourceLimits limits;
    assert(dmw::impl::validate_native_limits(limits));
    // These are independent caps, not a request for 1024 * 4096 samples.
    assert(limits.max_instances * limits.max_samples_per_instance > limits.max_samples);
    limits.allocated_samples = 0;
    assert(dmw::impl::validate_native_limits(limits));
    limits.allocated_samples = limits.max_samples + 1;
    assert(!dmw::impl::validate_native_limits(limits));
    limits = {};
    limits.extra_samples = 0;
    assert(!dmw::impl::validate_native_limits(limits));
    limits = {};
    limits.max_samples = std::numeric_limits<std::size_t>::max();
    assert(!dmw::impl::validate_native_limits(limits));
    limits = {};
    limits.max_blocking_time = std::chrono::nanoseconds(-1);
    assert(!dmw::impl::validate_native_limits(limits));
    limits = {};
    limits.max_context_history_payload_bytes = 0;
    assert(!dmw::impl::validate_native_limits(limits));

    dmw::DeploymentOptions options;
    assert(dmw::impl::validate_deployment_options(options));
    options.discovery = dmw::DiscoveryMode::DiscoveryServer;
    assert(!dmw::impl::validate_deployment_options(options));
    options.discovery_servers = std::vector<dmw::NetworkEndpoint>{{"127.0.0.1", 11811}};
    assert(dmw::impl::validate_deployment_options(options));
    options.discovery = dmw::DiscoveryMode::Simple;
    assert(!dmw::impl::validate_deployment_options(options));
    options.discovery_servers->clear();
    assert(dmw::impl::validate_deployment_options(options));
    options.initial_peers = std::vector<dmw::NetworkEndpoint>{{"127.0.0.1", 7400}};
    options.transport = dmw::TransportPolicy::SHM;
    assert(!dmw::impl::validate_deployment_options(options));
    options.transport = dmw::TransportPolicy::UDPv4;
    assert(dmw::impl::validate_deployment_options(options));
    options.initial_peers->front().port = 0;
    assert(!dmw::impl::validate_deployment_options(options));
    options.initial_peers->front() = {"999.0.0.1", 7400};
    assert(!dmw::impl::validate_deployment_options(options));
    options.initial_peers->front().ipv4 = std::string("127.0.0.1\0suffix", 16);
    assert(!dmw::impl::validate_deployment_options(options));
    options = {};
    options.transport = static_cast<dmw::TransportPolicy>(99);
    assert(!dmw::impl::validate_deployment_options(options));
    options = {};
    options.profile = dmw::FastDdsProfileRef{"file.xml", "selected"};
    options.discovery = dmw::DiscoveryMode::DiscoveryServer;
    assert(dmw::impl::validate_deployment_options(options));  // Server list may be inherited.
    options.discovery_servers = std::vector<dmw::NetworkEndpoint>{};
    assert(!dmw::impl::validate_deployment_options(
        options));  // Explicitly cleared, even with a profile.

    auto prepared = dmw::impl::prepare_deployment({}, {}, dmw::RuntimeMode::DDS);
    assert(prepared);
    assert(prepared.value().effective.transport == dmw::TransportPolicy::UDPv4AndSHM);
    assert(prepared.value().effective.discovery == dmw::DiscoveryMode::Simple);
    assert(prepared.value().effective.profile_digest.empty());
    assert(!prepared.value().qos.transport().use_builtin_transports);
    assert(prepared.value().qos.transport().user_transports.size() == 2);
    options = {};
    options.discovery = dmw::DiscoveryMode::DiscoveryServer;
    options.discovery_servers =
        std::vector<dmw::NetworkEndpoint>{{"127.0.0.1", 11811}, {"127.0.0.1", 11812}};
    prepared = dmw::impl::prepare_deployment(options, {}, dmw::RuntimeMode::DDS);
    assert(prepared);
    const auto& servers =
        prepared.value().qos.wire_protocol().builtin.discovery_config.m_DiscoveryServers;
    assert(servers.size() == 2);
    auto server = servers.begin();
    assert(server->guidPrefix.value[2] == 0);
    ++server;
    assert(server->guidPrefix.value[2] == 1);
    options.discovery_servers->assign(257, {"127.0.0.1", 11811});
    auto too_many_servers = dmw::impl::prepare_deployment(options, {}, dmw::RuntimeMode::DDS);
    assert(!too_many_servers && too_many_servers.error().code() == dmw::ErrorCode::InvalidArgument);
    options = {};
    options.transport = dmw::TransportPolicy::UDPv4;
    options.interface_allowlist = std::vector<std::string>{"lo", "127.0.0.1"};
    options.initial_peers = std::vector<dmw::NetworkEndpoint>{{"127.0.0.1", 7410}};
    prepared = dmw::impl::prepare_deployment(options, {}, dmw::RuntimeMode::ROS2);
    assert(prepared);
    assert(prepared.value().effective.transport == dmw::TransportPolicy::UDPv4);
    assert(prepared.value().effective.interface_allowlist == std::vector<std::string>{"127.0.0.1"});
    assert(prepared.value().effective.initial_peers.size() == 1);
    assert(prepared.value().effective.initial_peers.front().port == 7410);
    assert(prepared.value().qos.wire_protocol().builtin.initialPeersList.size() == 1);
    options.interface_allowlist = std::vector<std::string>{"dmw-interface-does-not-exist"};
    auto unresolved = dmw::impl::prepare_deployment(options, {}, dmw::RuntimeMode::DDS);
    assert(!unresolved && unresolved.error().code() == dmw::ErrorCode::InvalidArgument);

    dmw::ContextOptions context_options;
    context_options.domain_id = 143;
    context_options.runtime_mode = dmw::RuntimeMode::ROS2;
    context_options.deployment.transport = dmw::TransportPolicy::UDPv4;
    context_options.deployment.interface_allowlist = std::vector<std::string>{"lo"};
    auto context = dmw::Context::create(context_options);
    assert(context);
    auto captured = context.value()->effective_deployment();
    assert(captured && captured.value().transport == dmw::TransportPolicy::UDPv4);
    assert(captured.value().interface_allowlist == std::vector<std::string>{"127.0.0.1"});
    captured.value().interface_allowlist.clear();
    context_options.deployment.transport = dmw::TransportPolicy::SHM;
    assert(
        context.value()->effective_deployment().value().transport == dmw::TransportPolicy::UDPv4);
    assert(context.value()->effective_deployment().value().interface_allowlist.size() == 1);
    assert(context.value()->shutdown());
    assert(context.value()->finalize());
    assert(
        context.value()->effective_deployment().value().transport == dmw::TransportPolicy::UDPv4);
}
