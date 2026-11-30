#ifndef DMW_IMPL__NATIVE_DEPLOYMENT_HPP_
#define DMW_IMPL__NATIVE_DEPLOYMENT_HPP_

#include <fastdds/dds/domain/qos/DomainParticipantQos.hpp>

#include "dmw/deployment_options.hpp"
#include "dmw/runtime_mode.hpp"
#include "dmw/result.hpp"

namespace dmw::impl {

struct PreparedDeployment {
    eprosima::fastdds::dds::DomainParticipantQos qos;
    EffectiveDeployment effective;
};

Result<PreparedDeployment> prepare_deployment(
    const DeploymentOptions& options, const NativeResourceLimits& limits, RuntimeMode mode);

}  // namespace dmw::impl

#endif  // DMW_IMPL__NATIVE_DEPLOYMENT_HPP_
