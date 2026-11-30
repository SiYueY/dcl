#include <cassert>
#include <chrono>
#include <condition_variable>
#include <mutex>

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/domain/DomainParticipantListener.hpp>
#include <fastdds/rtps/attributes/ServerAttributes.h>
#include <fastdds/rtps/transport/UDPv4TransportDescriptor.h>
#include <fastrtps/utils/IPLocator.h>

#include "dmw/context.hpp"

namespace {

namespace native_dds = eprosima::fastdds::dds;
namespace native_rtps = eprosima::fastrtps::rtps;

class ServerListener final : public native_dds::DomainParticipantListener {
public:
    void on_participant_discovery(
        native_dds::DomainParticipant*, native_rtps::ParticipantDiscoveryInfo&& info) override {
        if (info.status != native_rtps::ParticipantDiscoveryInfo::DISCOVERED_PARTICIPANT) return;
        std::lock_guard<std::mutex> lock(mutex_);
        ++discovered_;
        changed_.notify_all();
    }

    bool wait() {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(8), [&] { return discovered_ != 0; });
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    unsigned discovered_{0};
};

}  // namespace

int main() {
    ServerListener listener;
    native_dds::DomainParticipantQos qos;
    qos.name("dmw_deployment_server");
    qos.transport().use_builtin_transports = false;
    auto udp = std::make_shared<eprosima::fastdds::rtps::UDPv4TransportDescriptor>();
    udp->interfaceWhiteList = {"127.0.0.1"};
    qos.transport().user_transports.push_back(udp);
    auto& wire = qos.wire_protocol();
    assert(native_rtps::get_server_client_default_guidPrefix(0, wire.prefix));
    wire.builtin.discovery_config.discoveryProtocol = native_rtps::DiscoveryProtocol_t::SERVER;
    wire.builtin.metatrafficMulticastLocatorList.clear();
    native_rtps::Locator_t address;
    address.kind = LOCATOR_KIND_UDPv4;
    address.port = 11949;
    eprosima::fastrtps::rtps::IPLocator::setIPv4(address, "127.0.0.1");
    wire.builtin.metatrafficUnicastLocatorList.push_back(address);
    auto* factory = native_dds::DomainParticipantFactory::get_instance();
    auto* server = factory->create_participant(149, qos, &listener);
    assert(server);

    dmw::ContextOptions options;
    options.domain_id = 149;
    options.participant_name = "dmw_deployment_client";
    options.deployment.transport = dmw::TransportPolicy::UDPv4;
    options.deployment.interface_allowlist = std::vector<std::string>{"lo"};
    options.deployment.discovery = dmw::DiscoveryMode::DiscoveryServer;
    options.deployment.discovery_servers = std::vector<dmw::NetworkEndpoint>{{"127.0.0.1", 11949}};
    auto client = dmw::Context::create(options);
    assert(client);
    const auto effective = client.value()->effective_deployment();
    assert(effective && effective.value().discovery == dmw::DiscoveryMode::DiscoveryServer);
    assert(effective.value().discovery_servers.front().port == 11949);
    assert(listener.wait());
    assert(client.value()->shutdown());
    assert(client.value()->finalize());
    assert(server->set_listener(nullptr) == eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK);
    assert(
        factory->delete_participant(server) == eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK);
}
