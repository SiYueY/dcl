#ifndef DMW_IMPL__DEPLOYMENT_HPP_
#define DMW_IMPL__DEPLOYMENT_HPP_

#include "dmw/deployment_options.hpp"
#include "dmw/result.hpp"

namespace dmw::impl {

/// Validate explicit values before loading a profile or mutating native state.
/// Relationships depending on inherited values are checked after merging.
Result<void> validate_deployment_options(const DeploymentOptions& options);
Result<void> validate_native_limits(const NativeResourceLimits& limits);

}  // namespace dmw::impl

#endif  // DMW_IMPL__DEPLOYMENT_HPP_
