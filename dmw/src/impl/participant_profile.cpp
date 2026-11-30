#include "impl/participant_profile.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <mutex>
#include <vector>

#include <openssl/sha.h>
#include <tinyxml2.h>
#include <fastrtps/config.h>
#include <fastrtps/xmlparser/XMLParser.h>
#include <fastrtps/xmlparser/XMLTree.h>
#include <fastdds/rtps/transport/UDPv4TransportDescriptor.h>
#include <fastdds/rtps/transport/UDPv6TransportDescriptor.h>
#include <fastdds/rtps/transport/TCPv4TransportDescriptor.h>
#include <fastdds/rtps/transport/TCPv6TransportDescriptor.h>
#include <fastdds/rtps/transport/shared_mem/SharedMemTransportDescriptor.h>

namespace dmw::impl {
namespace {

namespace xml = eprosima::fastrtps::xmlparser;
namespace rtps = eprosima::fastdds::rtps;
using Transport = std::shared_ptr<rtps::TransportDescriptorInterface>;
using Element = tinyxml2::XMLElement;

Error invalid_profile(const char* message) { return Error(ErrorCode::InvalidArgument, message); }

// Only the descriptor-filling exported parser functions are used here. The
// upstream parseXMLTransportData function also inserts into a global registry.
class DescriptorParser : private xml::XMLParser {
public:
    static Result<Transport> parse(Element& element) {
#if FASTRTPS_VERSION_MINOR >= 14
        if (validateXMLTransportElements(element) != xml::XMLP_ret::XML_OK) {
            return Result<Transport>::failure(invalid_profile("Invalid XML transport element"));
        }
#endif
        auto* type = element.FirstChildElement("type");
        if (type == nullptr || type->GetText() == nullptr) {
            return Result<Transport>::failure(invalid_profile("Missing XML transport type"));
        }

        const std::string kind(type->GetText());
        Transport descriptor;
        xml::XMLP_ret result = xml::XMLP_ret::XML_OK;
        if (kind == "UDPv4" || kind == "UDPv6") {
            std::shared_ptr<rtps::UDPTransportDescriptor> udp;
            if (kind == "UDPv4")
                udp = std::make_shared<rtps::UDPv4TransportDescriptor>();
            else
                udp = std::make_shared<rtps::UDPv6TransportDescriptor>();
            descriptor = udp;
            if (auto* port = element.FirstChildElement("output_port")) {
                int value = 0;
                if (getXMLInt(port, &value, 0) != xml::XMLP_ret::XML_OK || value < 0 ||
                    value > 65535) {
                    return Result<Transport>::failure(
                        invalid_profile("Invalid XML UDP output port"));
                }
                udp->m_output_udp_socket = static_cast<std::uint16_t>(value);
            }
            if (auto* nonblocking = element.FirstChildElement("non_blocking_send")) {
                result = getXMLBool(nonblocking, &udp->non_blocking_send, 0);
            }
        } else if (kind == "SHM") {
            descriptor = std::make_shared<rtps::SharedMemTransportDescriptor>();
            result = parseXMLCommonSharedMemTransportData(&element, descriptor);
        } else if (kind == "TCPv4" || kind == "TCPv6") {
            if (kind == "TCPv4")
                descriptor = std::make_shared<rtps::TCPv4TransportDescriptor>();
            else
                descriptor = std::make_shared<rtps::TCPv6TransportDescriptor>();
            result = parseXMLCommonTCPTransportData(&element, descriptor);
            if (result == xml::XMLP_ret::XML_OK && kind == "TCPv4") {
                if (auto* wan = element.FirstChildElement("wan_addr")) {
                    std::string address;
                    result = getXMLString(wan, &address, 0);
                    if (result == xml::XMLP_ret::XML_OK) {
                        std::static_pointer_cast<rtps::TCPv4TransportDescriptor>(descriptor)
                            ->set_WAN_address(address);
                    }
                }
            }
        } else {
            return Result<Transport>::failure(invalid_profile("Unknown XML transport type"));
        }
#if FASTRTPS_VERSION_MINOR >= 14
        if (result == xml::XMLP_ret::XML_OK) {
            result = parseXMLCommonTransportData(&element, descriptor);
        }
        if (result == xml::XMLP_ret::XML_OK) {
            result = parseXMLPortBasedTransportData(
                &element,
                std::dynamic_pointer_cast<rtps::PortBasedTransportDescriptor>(descriptor));
        }
        if (result == xml::XMLP_ret::XML_OK && kind != "SHM") {
            result = parseXMLSocketTransportData(
                &element, std::dynamic_pointer_cast<rtps::SocketTransportDescriptor>(descriptor));
        }
#else
        if (result == xml::XMLP_ret::XML_OK && kind != "SHM") {
            result = parseXMLCommonTransportData(&element, descriptor);
        }
#endif
        if (result != xml::XMLP_ret::XML_OK) {
            return Result<Transport>::failure(invalid_profile("Invalid XML transport descriptor"));
        }
        return Result<Transport>::success(std::move(descriptor));
    }
};

std::vector<Element*> profile_groups(tinyxml2::XMLDocument& document) {
    std::vector<Element*> groups;
    auto* root = document.RootElement();
    if (root == nullptr) return groups;
    if (std::string_view(root->Name()) == "profiles")
        groups.push_back(root);
    else if (std::string_view(root->Name()) == "dds") {
        for (auto* group = root->FirstChildElement("profiles"); group;
             group = group->NextSiblingElement("profiles"))
            groups.push_back(group);
    }
    return groups;
}

Result<Element*> select_participant(const std::vector<Element*>& groups, const std::string& name) {
    Element* selected = nullptr;
    for (auto* group : groups) {
        for (auto* participant = group->FirstChildElement("participant"); participant;
             participant = participant->NextSiblingElement("participant")) {
            const auto* candidate = participant->Attribute("profile_name");
            if (candidate == nullptr || name != candidate) continue;
            if (selected)
                return Result<Element*>::failure(invalid_profile("Ambiguous participant profile"));
            selected = participant;
        }
    }
    if (!selected)
        return Result<Element*>::failure(invalid_profile("Participant profile was not found"));
    return Result<Element*>::success(selected);
}

Result<std::vector<Transport>> load_transports(
    const std::vector<Element*>& groups, Element& selected) {
    std::vector<Transport> transports;
    auto* rtps = selected.FirstChildElement("rtps");
    auto* references = rtps ? rtps->FirstChildElement("userTransports") : nullptr;
    if (!references) return Result<std::vector<Transport>>::success(std::move(transports));
    for (auto* reference = references->FirstChildElement("transport_id"); reference;
         reference = reference->NextSiblingElement("transport_id")) {
        const auto* id = reference->GetText();
        if (!id)
            return Result<std::vector<Transport>>::failure(
                invalid_profile("Empty transport reference"));
        Element* selected_descriptor = nullptr;
        for (auto* group : groups) {
            for (auto* list = group->FirstChildElement("transport_descriptors"); list;
                 list = list->NextSiblingElement("transport_descriptors")) {
                for (auto* entry = list->FirstChildElement("transport_descriptor"); entry;
                     entry = entry->NextSiblingElement("transport_descriptor")) {
                    auto* entry_id = entry->FirstChildElement("transport_id");
                    if (!entry_id || !entry_id->GetText() ||
                        std::string_view(id) != entry_id->GetText())
                        continue;
                    if (selected_descriptor) {
                        return Result<std::vector<Transport>>::failure(
                            invalid_profile("Ambiguous transport reference"));
                    }
                    selected_descriptor = entry;
                }
            }
        }
        if (!selected_descriptor) {
            return Result<std::vector<Transport>>::failure(
                invalid_profile("Transport reference was not found in this file"));
        }
        auto transport = DescriptorParser::parse(*selected_descriptor);
        if (!transport)
            return Result<std::vector<Transport>>::failure(std::move(transport.error()));
        transports.push_back(std::move(transport.value()));
    }
    return Result<std::vector<Transport>>::success(std::move(transports));
}

eprosima::fastdds::dds::DomainParticipantQos project_attributes(
    const eprosima::fastrtps::rtps::RTPSParticipantAttributes& source) {
    eprosima::fastdds::dds::DomainParticipantQos qos;
    qos.user_data().setValue(source.userData);
    qos.allocation() = source.allocation;
    auto& wire = qos.wire_protocol();
    wire.prefix = source.prefix;
    wire.participant_id = source.participantID;
    wire.builtin = source.builtin;
    wire.port = source.port;
    wire.throughput_controller = source.throughputController;
    wire.default_unicast_locator_list = source.defaultUnicastLocatorList;
    wire.default_multicast_locator_list = source.defaultMulticastLocatorList;
    auto& transport = qos.transport();
    transport.user_transports = source.userTransports;
    transport.use_builtin_transports = source.useBuiltinTransports;
    transport.send_socket_buffer_size = source.sendSocketBufferSize;
    transport.listen_socket_buffer_size = source.listenSocketBufferSize;
    qos.name() = source.getName();
    qos.flow_controllers() = source.flow_controllers;
    // Preserve native constructor defaults (including Statistics physical-data
    // properties) while applying explicit profile property values.
    auto& properties = qos.properties().properties();
    for (const auto& property : source.properties.properties()) {
        const auto found = std::find_if(
            properties.begin(), properties.end(),
            [&](const auto& item) { return item.name() == property.name(); });
        if (found == properties.end())
            properties.push_back(property);
        else
            found->value() = property.value();
    }
    qos.properties().binary_properties() = source.properties.binary_properties();
#if FASTRTPS_VERSION_MINOR >= 14
    wire.default_external_unicast_locators = source.default_external_unicast_locators;
    wire.ignore_non_matching_locators = source.ignore_non_matching_locators;
    transport.max_msg_size_no_frag = source.max_msg_size_no_frag;
    transport.netmask_filter = source.netmaskFilter;
    qos.builtin_controllers_sender_thread() = source.builtin_controllers_sender_thread;
    qos.timed_events_thread() = source.timed_events_thread;
    qos.discovery_server_thread() = source.discovery_server_thread;
#if HAVE_SECURITY
    qos.security_log_thread() = source.security_log_thread;
#endif
#endif
    return qos;
}

Result<std::string> content_digest(const std::string& content) {
    unsigned char digest[SHA256_DIGEST_LENGTH];
    if (!SHA256(reinterpret_cast<const unsigned char*>(content.data()), content.size(), digest)) {
        return Result<std::string>::failure(
            Error(ErrorCode::InvalidState, "Cannot compute profile digest"));
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(SHA256_DIGEST_LENGTH * 2);
    for (auto byte : digest) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 15]);
    }
    return Result<std::string>::success(std::move(result));
}

}  // namespace

Result<ParticipantProfile> load_participant_profile(const FastDdsProfileRef& profile) {
    if (profile.xml_path.empty() || profile.participant_profile.empty() ||
        profile.xml_path.find('\0') != std::string::npos ||
        profile.participant_profile.find('\0') != std::string::npos) {
        return Result<ParticipantProfile>::failure(
            invalid_profile("Invalid explicit participant profile reference"));
    }
    std::ifstream stream(profile.xml_path, std::ios::binary);
    if (!stream)
        return Result<ParticipantProfile>::failure(
            invalid_profile("Cannot read participant profile file"));
    const std::string content{
        std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    if (stream.bad() || content.find('\0') != std::string::npos) {
        return Result<ParticipantProfile>::failure(
            invalid_profile("Invalid participant profile file content"));
    }
    tinyxml2::XMLDocument document;
    if (document.Parse(content.data(), content.size()) != tinyxml2::XML_SUCCESS) {
        return Result<ParticipantProfile>::failure(
            invalid_profile("Malformed participant profile XML"));
    }

    const auto groups = profile_groups(document);
    auto selected = select_participant(groups, profile.participant_profile);
    if (!selected) return Result<ParticipantProfile>::failure(std::move(selected.error()));
    // Serialize exported parser helpers, without native entity creation or
    // global profile loading. All returned descriptors are privately owned.
    static std::mutex parser_mutex;
    std::lock_guard lock(parser_mutex);
    auto transports = load_transports(groups, *selected.value());
    if (!transports) return Result<ParticipantProfile>::failure(std::move(transports.error()));
    tinyxml2::XMLDocument isolated;
    auto* group = isolated.NewElement("profiles");
    isolated.InsertEndChild(group);
    auto* participant = selected.value()->DeepClone(&isolated)->ToElement();
    group->InsertEndChild(participant);
    ParticipantProfile result;
    if (auto* rtps = participant->FirstChildElement("rtps")) {
        if (auto* references = rtps->FirstChildElement("userTransports"))
            rtps->DeleteChild(references);
        if (auto* builtin = rtps->FirstChildElement("builtin")) {
            result.explicit_reader_history =
                builtin->FirstChildElement("readerHistoryMemoryPolicy") != nullptr;
            result.explicit_writer_history =
                builtin->FirstChildElement("writerHistoryMemoryPolicy") != nullptr;
        }
    }
    xml::up_base_node_t parsed;
    if (xml::XMLParser::loadXML(isolated, parsed) != xml::XMLP_ret::XML_OK || !parsed ||
        parsed->getChildren().size() != 1) {
        return Result<ParticipantProfile>::failure(invalid_profile("Invalid participant profile"));
    }
    auto* node = dynamic_cast<xml::DataNode<eprosima::fastrtps::ParticipantAttributes>*>(
        parsed->getChildren().front().get());
    if (!node)
        return Result<ParticipantProfile>::failure(
            invalid_profile("Invalid participant profile node"));
    auto attributes = node->getData();
    result.qos = project_attributes(attributes->rtps);
    result.qos.transport().user_transports = std::move(transports.value());
    auto digest = content_digest(content);
    if (!digest) return Result<ParticipantProfile>::failure(std::move(digest.error()));
    result.digest = std::move(digest.value());
    return Result<ParticipantProfile>::success(std::move(result));
}

}  // namespace dmw::impl
