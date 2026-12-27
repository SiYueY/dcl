#include "qos_profile.hpp"

#include <fastdds/dds/publisher/qos/DataWriterQos.hpp>
#include <fastdds/dds/subscriber/qos/DataReaderQos.hpp>

#include <algorithm>

namespace dds {
namespace {

int32_t resolve_limit_value(int32_t value, int32_t fallback, const char* name) {
    if (value < 0) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter, std::string(name) + " must be non-negative");
    }
    return value == 0 ? fallback : value;
}

}  // namespace

QosProfile QosProfile::from_qos(const dclcpp::QoS& qos) {
    if (qos.depth <= 0) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "QoS depth must be positive");
    }
    QosProfile qos_profile;
    qos_profile.depth_ = qos.depth;
    const int32_t default_samples = std::max<int32_t>(qos.depth, 128);
    qos_profile.max_samples_ = resolve_limit_value(qos.max_samples, default_samples, "max_samples");
    qos_profile.max_instances_ = resolve_limit_value(qos.max_instances, 1, "max_instances");
    qos_profile.max_samples_per_instance_ = resolve_limit_value(
        qos.max_samples_per_instance, default_samples, "max_samples_per_instance");
    if (qos_profile.max_samples_per_instance_ > qos_profile.max_samples_ ||
        qos_profile.max_instances_ < 1 || qos_profile.max_samples_ < qos_profile.max_instances_ ||
        qos_profile.max_samples_ < qos_profile.depth_ ||
        qos_profile.max_samples_per_instance_ < qos_profile.depth_) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::InconsistentPolicy, "QoS resource limits are inconsistent");
    }
    if (qos.max_blocking_time < dclcpp::Duration::zero()) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter, "max_blocking_time must be non-negative");
    }
    const dclcpp::Duration effective_block = qos.max_blocking_time == dclcpp::Duration::zero()
                                                 ? std::chrono::milliseconds(100)
                                                 : qos.max_blocking_time;
    qos_profile.max_blocking_time_ = effective_block;
    qos_profile.reliable_ = qos.reliability == dclcpp::Reliability::Reliable;
    qos_profile.transient_local_ = qos.durability == dclcpp::Durability::TransientLocal;
    return qos_profile;
}

dclcpp::QoS QosProfile::to_qos() const {
    dclcpp::QoS qos;
    qos.reliability = reliable_ ? dclcpp::Reliability::Reliable : dclcpp::Reliability::BestEffort;
    qos.durability =
        transient_local_ ? dclcpp::Durability::TransientLocal : dclcpp::Durability::Volatile;
    qos.depth = depth_;
    qos.max_samples = max_samples_;
    qos.max_instances = max_instances_;
    qos.max_samples_per_instance = max_samples_per_instance_;
    qos.max_blocking_time = max_blocking_time_;
    return qos;
}

}  // namespace dds
