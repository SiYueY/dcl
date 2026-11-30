#ifndef DMW_IMPL__PARTICIPANT_PROFILE_HPP_
#define DMW_IMPL__PARTICIPANT_PROFILE_HPP_

#include <fastdds/dds/domain/qos/DomainParticipantQos.hpp>

#include "dmw/deployment_options.hpp"
#include "dmw/result.hpp"

namespace dmw::impl {

struct ParticipantProfile {
    eprosima::fastdds::dds::DomainParticipantQos qos;
    std::string digest;
    bool explicit_reader_history{false};
    bool explicit_writer_history{false};
};

/// Parse an explicitly selected profile into private owned state. Never calls
/// the global XMLProfileManager loader or changes native factory defaults.
Result<ParticipantProfile> load_participant_profile(const FastDdsProfileRef& profile);

}  // namespace dmw::impl

#endif  // DMW_IMPL__PARTICIPANT_PROFILE_HPP_
