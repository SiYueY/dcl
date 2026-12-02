#pragma once
#include <dclcpp/visibility_control.hpp>
#include <dclcpp/entity.hpp>

namespace dclcpp {
class DCLCPP_PUBLIC Timer : public Entity {
public:
    Result<std::chrono::nanoseconds> period() const;
    Result<bool> is_canceled() const;
    Result<bool> is_ready() const;
    Result<std::chrono::nanoseconds> time_until_next_call() const;
    Result<void> cancel();
    Result<void> reset();
    Result<std::chrono::nanoseconds> exchange_period(std::chrono::nanoseconds);


private:
    Timer() = default;
    friend class Node;
};
}
