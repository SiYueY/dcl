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

/// Load an explicit immutable snapshot through the official factory API.
/// Serializes DCL load/query calls and rejects observable name conflicts.
/// External users must avoid conflicting names/IDs and concurrent mutation;
/// native global side effects cannot be rolled back.
Result<ParticipantProfile> load_participant_profile(const FastDdsProfileRef& profile);

}  // namespace dmw::impl

#endif  // DMW_IMPL__PARTICIPANT_PROFILE_HPP_
