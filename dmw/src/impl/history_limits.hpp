#ifndef DMW_IMPL_HISTORY_LIMITS_HPP_
#define DMW_IMPL_HISTORY_LIMITS_HPP_

#include <algorithm>
#include <cstdint>

#include "dmw/deployment_options.hpp"
#include "impl/deployment.hpp"
#include "impl/qos.hpp"

namespace dmw::impl {

// This derives count limits only. Fixed payload capacity and aggregate byte
// reservations are separate type/role-dependent obligations.
template <class NativeQos>
Result<void> apply_history_count_limits(
    NativeQos& qos, const NativeResourceLimits& limits, bool keyed,
    QosDuration requested_blocking = QosDuration::system_default()) {
    auto valid = validate_native_limits(limits);
    if (!valid) return valid;

    const bool keep_last = qos.history().kind == eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS;
    if (keep_last &&
        (qos.history().depth <= 0 ||
         static_cast<std::size_t>(qos.history().depth) > limits.max_samples ||
         static_cast<std::size_t>(qos.history().depth) > limits.max_samples_per_instance)) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Requested history depth exceeds native limits"));
    }
    const std::size_t per_instance =
        keep_last ? static_cast<std::size_t>(qos.history().depth)
                  : std::min(limits.max_samples_per_instance, limits.max_samples);
    const std::size_t instances =
        keyed ? std::min(limits.max_instances, limits.max_samples / per_instance) : 1;
    const std::size_t samples = instances * per_instance;
    auto& resource = qos.resource_limits();
    resource.max_samples = static_cast<std::int32_t>(samples);
    resource.max_instances = static_cast<std::int32_t>(instances);
    resource.max_samples_per_instance = static_cast<std::int32_t>(per_instance);
    resource.allocated_samples =
        static_cast<std::int32_t>(std::min(limits.allocated_samples, samples));
    resource.extra_samples = static_cast<std::int32_t>(limits.extra_samples);
    auto duration = QosDuration::finite(limits.max_blocking_time);
    auto native_duration = to_duration(duration.value());
    if (!native_duration) return Result<void>::failure(std::move(native_duration.error()));
    if (requested_blocking.kind() == QosDuration::Kind::SystemDefault) {
        qos.reliability().max_blocking_time = native_duration.value();
    } else if (qos.reliability().max_blocking_time > native_duration.value()) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Requested blocking time exceeds native limits"));
    }
    return Result<void>::success();
}

}  // namespace dmw::impl

#endif  // DMW_IMPL_HISTORY_LIMITS_HPP_
