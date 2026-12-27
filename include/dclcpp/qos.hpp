#pragma once

#include <dclcpp/visibility.hpp>

#include <chrono>
#include <cstdint>

namespace dclcpp {

using Duration = std::chrono::nanoseconds;

enum class Reliability { BestEffort, Reliable };
enum class Durability { Volatile, TransientLocal };

struct DCLCPP_PUBLIC QoS {
    Reliability reliability = Reliability::Reliable;
    Durability durability = Durability::Volatile;
    int32_t depth = 10;
    int32_t max_samples = 0;
    int32_t max_instances = 0;
    int32_t max_samples_per_instance = 0;
    Duration max_blocking_time = Duration::zero();

    static QoS reliable(int32_t depth = 10) {
        QoS qos;
        qos.reliability = Reliability::Reliable;
        qos.durability = Durability::Volatile;
        qos.depth = depth;
        return qos;
    }
    static QoS best_effort(int32_t depth = 10) {
        QoS qos;
        qos.reliability = Reliability::BestEffort;
        qos.durability = Durability::Volatile;
        qos.depth = depth;
        return qos;
    }
};

}  // namespace dclcpp
