#pragma once

#include <dclcpp/dds.hpp>

#include <chrono>
#include <cstdint>
#include <string>

namespace dds {

class QosProfile {
public:
    static QosProfile from_qos(const dclcpp::QoS& qos);

    int32_t depth() const noexcept { return depth_; }
    int32_t max_samples() const noexcept { return max_samples_; }
    int32_t max_instances() const noexcept { return max_instances_; }
    int32_t max_samples_per_instance() const noexcept { return max_samples_per_instance_; }
    dclcpp::Duration max_blocking_time() const noexcept { return max_blocking_time_; }
    bool reliable() const noexcept { return reliable_; }
    bool transient_local() const noexcept { return transient_local_; }

    dclcpp::QoS to_qos() const;

private:
    QosProfile() = default;

    int32_t depth_ = 10;
    int32_t max_samples_ = 128;
    int32_t max_instances_ = 1;
    int32_t max_samples_per_instance_ = 128;
    dclcpp::Duration max_blocking_time_ = std::chrono::milliseconds(100);
    bool reliable_ = true;
    bool transient_local_ = false;
};

}  // namespace dds
