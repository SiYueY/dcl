#pragma once
#include <dclcpp/visibility_control.hpp>
#include <dclcpp/entity.hpp>

namespace dclcpp {
class DCLCPP_PUBLIC Clock : public Entity {
public:
    Result<dmw::TimePoint> now() const;
    Result<bool> ros_time_override_enabled() const;
    Result<void> enable_ros_time_override(bool);
    Result<void> set_ros_time(dmw::TimePoint);


private:
    Clock() = default;
    friend class Node;
    friend struct ClockAccess;
};
}
