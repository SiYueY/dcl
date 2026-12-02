#pragma once
#include <dclcpp/result.hpp>

namespace dclcpp {
struct ContextOptions {
    dmw::ContextOptions runtime;
    std::size_t max_pending_operations{4096};
    std::size_t max_pending_payload_bytes{134217728};
    std::size_t max_sample_bytes{16777216};
    std::size_t max_pending_operations_per_entity{1024};
    std::size_t reserved_control_operations{32};
    std::size_t reserved_cancel_operations{8};
    std::size_t max_goal_storage_bytes{134217728};
    std::size_t max_goal_storage_bytes_per_server{33554432};
    std::size_t reserved_control_payload_bytes{33554432};
    std::size_t max_control_sample_bytes{1048576};
    ContextOptions() { runtime.runtime_mode = RuntimeMode::ROS2; }
};
struct NodeOptions {
    dmw::NodeOptions runtime;
    bool enable_parameter_services{true};
    bool enable_parameter_events{true};
};
struct ExecutorOptions {
    std::size_t max_dispatch_per_spin{64};
    std::size_t max_protocol_work{256};
    std::size_t reserved_goal_cancel_work{32};
    std::size_t reserved_cancel_work{8};
};

}
