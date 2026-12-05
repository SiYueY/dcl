#include "impl/participant_profile.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <vector>

#include <openssl/sha.h>
#include <tinyxml2.h>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>

namespace dmw::impl {
namespace {

using Element = tinyxml2::XMLElement;
using eprosima::fastdds::dds::DomainParticipantFactory;
using eprosima::fastrtps::types::ReturnCode_t;

Error invalid_profile(const char* message) { return Error(ErrorCode::InvalidArgument, message); }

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

Result<ParticipantProfile> load_participant_profile(const FastDdsProfileRef& profile) try {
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
    auto digest = content_digest(content);
    if (!digest) return Result<ParticipantProfile>::failure(std::move(digest.error()));
    if (content.size() > std::numeric_limits<unsigned>::max()) {
        return Result<ParticipantProfile>::failure(
            invalid_profile("Profile snapshot is too large"));
    }

    ParticipantProfile result;
    if (auto* rtps = selected.value()->FirstChildElement("rtps")) {
        if (auto* builtin = rtps->FirstChildElement("builtin")) {
            result.explicit_reader_history =
                builtin->FirstChildElement("readerHistoryMemoryPolicy") != nullptr;
            result.explicit_writer_history =
                builtin->FirstChildElement("writerHistoryMemoryPolicy") != nullptr;
        }
    }

    // Only track DCL load provenance, never native QoS/transport semantics.
    // Failed loads remain poisoned: the factory offers no global rollback.
    struct LoadRecord {
        std::string digest;
        bool ready{false};
    };
    static std::mutex load_mutex;
    static std::map<std::string, LoadRecord> loads;
    std::lock_guard lock(load_mutex);
    auto* factory = DomainParticipantFactory::get_instance();
    std::vector<std::string> names;
    for (auto* group : groups) {
        for (auto* entry = group->FirstChildElement("participant"); entry;
             entry = entry->NextSiblingElement("participant")) {
            const auto* name = entry->Attribute("profile_name");
            if (!name || !*name || std::find(names.begin(), names.end(), name) != names.end()) {
                return Result<ParticipantProfile>::failure(
                    invalid_profile("Missing or duplicate participant profile name"));
            }
            names.emplace_back(name);
            const auto known = loads.find(name);
            if (known != loads.end()) {
                if (known->second.digest != digest.value()) {
                    return Result<ParticipantProfile>::failure(
                        invalid_profile("Participant profile name has a different snapshot"));
                }
                if (!known->second.ready) {
                    return Result<ParticipantProfile>::failure(Error(
                        ErrorCode::InvalidState,
                        "Previous native profile load failed; global side effects may remain"));
                }
            } else {
                eprosima::fastdds::dds::DomainParticipantQos existing;
                if (factory->get_participant_qos_from_profile(name, existing) ==
                    ReturnCode_t::RETCODE_OK) {
                    return Result<ParticipantProfile>::failure(
                        invalid_profile("Participant profile name is already externally loaded"));
                }
            }
        }
    }

    const bool reuse = loads.find(profile.participant_profile) != loads.end();
    if (!reuse) {
        // Reserve all provenance before the first call that can mutate native
        // global state. The caller must serialize external factory mutations.
        for (const auto& name : names) loads.emplace(name, LoadRecord{digest.value(), false});
        if (factory->load_XML_profiles_string(
                content.data(), static_cast<unsigned>(content.size())) !=
            ReturnCode_t::RETCODE_OK) {
            return Result<ParticipantProfile>::failure(
                invalid_profile("Native XML load failed; global side effects may remain; snapshot "
                                "will not be retried"));
        }
    }
    if (factory->get_participant_qos_from_profile(profile.participant_profile, result.qos) !=
        ReturnCode_t::RETCODE_OK) {
        for (const auto& name : names) loads.at(name).ready = false;
        return Result<ParticipantProfile>::failure(
            invalid_profile("Native profile query failed; global side effects may remain"));
    }
    for (const auto& name : names) loads.at(name).ready = true;
    result.digest = std::move(digest.value());
    return Result<ParticipantProfile>::success(std::move(result));
} catch (const std::bad_alloc&) {
    return Result<ParticipantProfile>::failure(
        Error(ErrorCode::ResourceExhausted, "Cannot allocate participant profile snapshot"));
} catch (...) {
    return Result<ParticipantProfile>::failure(Error(
        ErrorCode::InvalidState,
        "Unexpected profile failure; native global side effects may remain"));
}

}  // namespace dmw::impl
