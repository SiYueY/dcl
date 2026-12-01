#ifndef DMW_TIME_JUMP_EVENT_HPP_
#define DMW_TIME_JUMP_EVENT_HPP_

#include <cstdint>
#include <memory>

#include "dmw/clock.hpp"
#include "dmw/result.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {

class Node;
class WaitSet;

enum class TimeJumpKind {
    Activated,
    Deactivated,
    Forward,
    Backward
};

struct TimeJumpInfo {
    TimeJumpKind kind{TimeJumpKind::Forward};
    TimePoint previous{};
    TimePoint current{};
    std::uint64_t revision{0};
    std::uint64_t skipped{0};
};

/// Opaque identity + activation generation token for Node ROS time updates.
class DMW_PUBLIC ClockUpdateToken {
public:
    ClockUpdateToken() noexcept = default;

private:
    friend class Node;

    ClockUpdateToken(std::uint64_t clock_identity, std::uint64_t generation) noexcept
    : clock_identity_(clock_identity), generation_(generation) {}

    std::uint64_t clock_identity_{0};
    std::uint64_t generation_{0};
};

/// Independent cursor observing bounded latest-state jumps on a Node's ROS clock.
class DMW_PUBLIC TimeJumpEvent {
public:
    ~TimeJumpEvent() noexcept;

    TimeJumpEvent(const TimeJumpEvent&) = delete;
    TimeJumpEvent& operator=(const TimeJumpEvent&) = delete;
    TimeJumpEvent(TimeJumpEvent&&) = delete;
    TimeJumpEvent& operator=(TimeJumpEvent&&) = delete;

    Result<bool> take(TimeJumpInfo& info);

private:
    friend class Node;
    friend class WaitSet;

    class Impl;

    explicit TimeJumpEvent(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> impl_;
};

}  // namespace dmw

#endif  // DMW_TIME_JUMP_EVENT_HPP_
