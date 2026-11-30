#include <cassert>
#include <fstream>
#include <future>
#include <string>
#include <cstdlib>
#include <unistd.h>

#include <fastrtps/xmlparser/XMLProfileManager.h>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/rtps/transport/UDPv4TransportDescriptor.h>

#include "impl/participant_profile.hpp"
#include "impl/native_deployment.hpp"
#include "dmw/context.hpp"

namespace {

class ProfileFile {
public:
    explicit ProfileFile(const std::string& content) {
        char pattern[] = "/tmp/dmw-profile-XXXXXX";
        const int descriptor = mkstemp(pattern);
        assert(descriptor >= 0);
        path = pattern;
        assert(close(descriptor) == 0);
        std::ofstream output(path, std::ios::binary);
        output << content;
        assert(output.good());
    }

    ~ProfileFile() { unlink(path.c_str()); }

    std::string path;
};

std::string profile(const char* name, unsigned ttl) {
    return std::string(R"(<dds><profiles>
<transport_descriptors><transport_descriptor>
<transport_id>dmw_private_profile_transport</transport_id><type>UDPv4</type>
<TTL>)") + std::to_string(ttl) +
           R"(</TTL><maxMessageSize>12000</maxMessageSize>
<interfaceWhiteList><address>127.0.0.1</address></interfaceWhiteList>
</transport_descriptor></transport_descriptors>
<participant profile_name="dmw_private_profile" is_default_profile="true"><rtps><name>)" +
           name + R"(</name>
<useBuiltinTransports>false</useBuiltinTransports>
<userTransports><transport_id>dmw_private_profile_transport</transport_id></userTransports>
<builtin><readerHistoryMemoryPolicy>PREALLOCATED_WITH_REALLOC</readerHistoryMemoryPolicy></builtin>
</rtps></participant></profiles></dds>)";
}

void expect_failure(const std::string& content) {
    ProfileFile file(content);
    auto result = dmw::impl::load_participant_profile({file.path, "dmw_private_profile"});
    assert(!result && result.error().code() == dmw::ErrorCode::InvalidArgument);
}

void compare_qos(
    eprosima::fastdds::dds::DomainParticipantQos actual,
    const eprosima::fastdds::dds::DomainParticipantQos& expected) {
    const auto& left = actual.transport().user_transports;
    const auto& right = expected.transport().user_transports;
    assert(left.size() == right.size());
    for (std::size_t i = 0; i < left.size(); ++i) {
        auto a =
            std::dynamic_pointer_cast<eprosima::fastdds::rtps::UDPv4TransportDescriptor>(left[i]);
        auto b =
            std::dynamic_pointer_cast<eprosima::fastdds::rtps::UDPv4TransportDescriptor>(right[i]);
        assert(a && b && *a == *b);
    }
    // Native QoS equality compares descriptor shared_ptr identities. Verify
    // descriptor values above, then compare every other QoS field unchanged.
    actual.transport().user_transports = right;
    assert(actual.user_data() == expected.user_data());
    assert(actual.entity_factory() == expected.entity_factory());
    assert(actual.allocation() == expected.allocation());
    assert(actual.properties() == expected.properties());
    assert(actual.wire_protocol() == expected.wire_protocol());
    assert(actual.transport() == expected.transport());
    assert(actual.name() == expected.name());
    assert(actual.flow_controllers() == expected.flow_controllers());
    assert(actual == expected);
}

}  // namespace

int main() {
    ProfileFile server_profile(R"(<dds><profiles>
<participant profile_name="custom_server"><rtps><builtin><discovery_config>
<discoveryProtocol>CLIENT</discoveryProtocol><discoveryServersList>
<RemoteServer prefix="4d.49.47.55.45.4c.5f.42.41.52.52.4f">
<metatrafficUnicastLocatorList><locator><udpv4>
<address>127.0.0.1</address><port>11811</port>
</udpv4></locator></metatrafficUnicastLocatorList></RemoteServer>
</discoveryServersList></discovery_config></builtin></rtps></participant>
</profiles></dds>)");
    dmw::DeploymentOptions server_options;
    server_options.profile = dmw::FastDdsProfileRef{server_profile.path, "custom_server"};
    server_options.discovery_servers =
        std::vector<dmw::NetworkEndpoint>{{"127.0.0.1", 11811}, {"127.0.0.1", 11812}};
    auto custom_servers = dmw::impl::prepare_deployment(server_options, {}, dmw::RuntimeMode::DDS);
    assert(custom_servers);
    const auto& servers =
        custom_servers.value().qos.wire_protocol().builtin.discovery_config.m_DiscoveryServers;
    assert(servers.size() == 2);
    auto server = servers.begin();
    assert(server->guidPrefix.value[0] == 0x4d && server->guidPrefix.value[2] == 0x47);
    ++server;
    assert(server->guidPrefix.value[0] == 0x44 && server->guidPrefix.value[2] == 1);

    ProfileFile first(profile("alpha", 21)), second(profile("beta", 42));
    auto left = std::async(std::launch::async, [&] {
        return dmw::impl::load_participant_profile({first.path, "dmw_private_profile"});
    });
    auto right = std::async(std::launch::async, [&] {
        return dmw::impl::load_participant_profile({second.path, "dmw_private_profile"});
    });
    auto a = left.get();
    auto b = right.get();
    assert(a && b);
    assert(a.value().qos.name() == "alpha" && b.value().qos.name() == "beta");
    assert(a.value().explicit_reader_history && !a.value().explicit_writer_history);
    assert(!a.value().qos.transport().use_builtin_transports);
    assert(a.value().qos.transport().user_transports.size() == 1);
    auto udp_a = std::dynamic_pointer_cast<eprosima::fastdds::rtps::UDPv4TransportDescriptor>(
        a.value().qos.transport().user_transports.front());
    auto udp_b = std::dynamic_pointer_cast<eprosima::fastdds::rtps::UDPv4TransportDescriptor>(
        b.value().qos.transport().user_transports.front());
    assert(udp_a && udp_b && udp_a != udp_b);
    assert(udp_a->TTL == 21 && udp_b->TTL == 42);
    assert(udp_a->maxMessageSize == 12000);
    assert(udp_a->interfaceWhiteList == std::vector<std::string>{"127.0.0.1"});
    assert(a.value().digest.size() == 64 && a.value().digest != b.value().digest);
    ProfileFile duplicate(profile("alpha", 21));
    auto same_content =
        dmw::impl::load_participant_profile({duplicate.path, "dmw_private_profile"});
    assert(same_content && same_content.value().digest == a.value().digest);
    dmw::ContextOptions options;
    options.domain_id = 144;
    options.deployment.profile = dmw::FastDdsProfileRef{first.path, "dmw_private_profile"};
    auto context = dmw::Context::create(options);
    assert(context);
    auto captured = context.value()->effective_deployment();
    assert(captured && captured.value().profile_digest == a.value().digest);
    assert(captured.value().transport == dmw::TransportPolicy::UDPv4);
    assert(captured.value().interface_allowlist == std::vector<std::string>{"127.0.0.1"});
    assert(context.value()->shutdown());
    assert(context.value()->finalize());
    options.deployment.transport = dmw::TransportPolicy::SHM;
    auto overridden = dmw::impl::prepare_deployment(options.deployment, {}, dmw::RuntimeMode::DDS);
    assert(overridden && overridden.value().effective.transport == dmw::TransportPolicy::SHM);
    assert(overridden.value().effective.profile_digest == a.value().digest);
    std::string conflict = profile("conflict", 21);
    const auto position = conflict.find("PREALLOCATED_WITH_REALLOC");
    conflict.replace(position, std::string("PREALLOCATED_WITH_REALLOC").size(), "PREALLOCATED");
    ProfileFile incompatible(conflict);
    options.deployment.profile->xml_path = incompatible.path;
    auto rejected = dmw::impl::prepare_deployment(options.deployment, {}, dmw::RuntimeMode::ROS2);
    assert(!rejected && rejected.error().code() == dmw::ErrorCode::InvalidArgument);
    namespace xml = eprosima::fastrtps::xmlparser;
    eprosima::fastrtps::ParticipantAttributes global;
    assert(
        xml::XMLProfileManager::fillParticipantAttributes("dmw_private_profile", global) !=
        xml::XMLP_ret::XML_OK);
    assert(!xml::XMLProfileManager::getTransportById("dmw_private_profile_transport"));
    // Test-only oracle: after proving private loading left global state alone,
    // compare with this installed version's full native loader and conversion.
    auto* factory = eprosima::fastdds::dds::DomainParticipantFactory::get_instance();
    using ReturnCode = eprosima::fastrtps::types::ReturnCode_t;
    assert(factory->load_XML_profiles_file(first.path) == ReturnCode::RETCODE_OK);
    eprosima::fastdds::dds::DomainParticipantQos native;
    assert(
        factory->get_participant_qos_from_profile("dmw_private_profile", native) ==
        ReturnCode::RETCODE_OK);
    compare_qos(native, a.value().qos);
    auto after_global_load =
        dmw::impl::load_participant_profile({second.path, "dmw_private_profile"});
    assert(after_global_load);
    compare_qos(after_global_load.value().qos, b.value().qos);
    expect_failure("not xml");
    expect_failure(R"(<profiles><participant profile_name="other"/></profiles>)");
    expect_failure(R"(<profiles><participant profile_name="dmw_private_profile"/>
<participant profile_name="dmw_private_profile"/></profiles>)");
    expect_failure(R"(<profiles><participant profile_name="dmw_private_profile"><rtps>
<userTransports><transport_id>external</transport_id></userTransports>
</rtps></participant></profiles>)");
    expect_failure(std::string("<profiles/>\0junk", 16));
    auto missing =
        dmw::impl::load_participant_profile({first.path + ".missing", "dmw_private_profile"});
    assert(!missing);
}
