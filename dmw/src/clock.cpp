#include "dmw/clock.hpp"

#include <chrono>
#include <functional>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

#include "dmw/error.hpp"
#include "impl/clock_impl.hpp"

namespace dmw {

namespace impl {

namespace {

std::int64_t system_nanoseconds() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::int64_t steady_nanoseconds() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

ClockState::~ClockState() noexcept {
    if (realtime_monitor_) realtime_monitor_->unregister_clock(realtime_handle_);
}

Result<void> ClockState::initialize_realtime_monitor() {
    if (type_ == ClockType::Steady) return Result<void>::success();
    auto monitor = context_->realtime_monitor();
    if (!monitor) return Result<void>::failure(std::move(monitor.error()));
    auto registered = monitor.value()->register_clock(shared_from_this());
    if (!registered) return Result<void>::failure(std::move(registered.error()));
    realtime_handle_ = registered.value();
    realtime_monitor_ = std::move(monitor.value());
    return Result<void>::success();
}

void ClockState::on_realtime_change(bool backward, bool failed) noexcept {
    WakeHandle last = 0;
    {
        std::lock_guard lock(mutex_);
        if (failed) realtime_failed_.store(true, std::memory_order_release);
        if (ros_override_ && !failed) return;
        if (generation_ == std::numeric_limits<std::uint64_t>::max()) {
            realtime_failed_.store(true, std::memory_order_release);
        } else {
            ++generation_;
            if (backward) {
                rebase_generation_ = generation_;
                rebase_time_ = system_nanoseconds();
            }
        }
        if (!wake_targets_.empty()) last = wake_targets_.rbegin()->first;
    }
    // Acquire immutable callback ownership one record at a time. Neither
    // copying closures nor allocating a notification vector is allowed on the
    // native monitor thread, and invocation always occurs outside mutex_.
    WakeHandle cursor = 0;
    while (cursor < last) {
        std::shared_ptr<const std::function<void()>> target;
        {
            std::lock_guard lock(mutex_);
            const auto next = wake_targets_.upper_bound(cursor);
            if (next == wake_targets_.end() || next->first > last) break;
            cursor = next->first;
            target = next->second;
        }
        if (target && *target) (*target)();
    }
}

Result<TimePoint> ClockState::now() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<TimePoint>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    if (!realtime_available())
        return Result<TimePoint>::failure(
            Error(ErrorCode::InvalidState, "Realtime clock wake adapter failed"));
    return Result<TimePoint>::success({current_nanoseconds(), type_});
}

std::int64_t ClockState::current_nanoseconds() const noexcept { return snapshot().now; }

ClockState::Snapshot ClockState::snapshot() const noexcept {
    std::lock_guard lock(mutex_);
    if (type_ == ClockType::Ros && ros_override_) {
        return {ros_time_, true, ros_initialized_, rebase_generation_, rebase_time_};
    }
    return {
        type_ == ClockType::Steady ? steady_nanoseconds() : system_nanoseconds(), false, true,
        rebase_generation_, rebase_time_};
}

bool ClockState::ros_override_active() const noexcept {
    std::lock_guard lock(mutex_);
    return type_ == ClockType::Ros && ros_override_;
}

Result<bool> ClockState::ros_time_override_enabled() const {
    if (type_ != ClockType::Ros) {
        return Result<bool>::failure(Error(ErrorCode::InvalidState, "Clock is not a ROS clock"));
    }
    std::lock_guard lock(mutex_);
    return Result<bool>::success(ros_override_);
}

Result<void> ClockState::enable_ros_time_override(bool enabled) {
    if (type_ != ClockType::Ros) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Clock is not a ROS clock"));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    std::vector<std::function<void()>> targets;
    {
        std::lock_guard lock(mutex_);
        if (ros_override_ == enabled) return Result<void>::success();
        if (generation_ == std::numeric_limits<std::uint64_t>::max())
            return Result<void>::failure(
                Error(ErrorCode::ResourceExhausted, "Clock generation exhausted"));
        // Prepare every allocating notification before committing state.
        targets = collect_wake_targets_locked();
        ros_override_ = enabled;
        ros_initialized_ = false;
        ros_time_ = 0;
        ++generation_;
        rebase_generation_ = generation_;
        rebase_time_ = enabled ? 0 : system_nanoseconds();
    }
    for (auto& target : targets) target();
    return Result<void>::success();
}

Result<void> ClockState::set_ros_time(TimePoint time) {
    if (type_ != ClockType::Ros || time.clock_type != ClockType::Ros) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "ROS time requires a ROS clock"));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    std::vector<std::function<void()>> targets;
    {
        std::lock_guard lock(mutex_);
        if (ros_initialized_ && ros_time_ == time.nanoseconds) return Result<void>::success();
        if (generation_ == std::numeric_limits<std::uint64_t>::max())
            return Result<void>::failure(
                Error(ErrorCode::ResourceExhausted, "Clock generation exhausted"));
        if (ros_override_) targets = collect_wake_targets_locked();
        const bool rebase = !ros_initialized_ || time.nanoseconds < ros_time_;
        ros_time_ = time.nanoseconds;
        ros_initialized_ = true;
        ++generation_;
        if (ros_override_ && rebase) {
            rebase_generation_ = generation_;
            rebase_time_ = ros_time_;
        }
    }
    for (auto& target : targets) target();
    return Result<void>::success();
}

Result<ClockState::WakeHandle> ClockState::register_wake_target(std::function<void()> callback) {
    std::lock_guard lock(mutex_);
    if (next_wake_handle_ == 0)
        return Result<WakeHandle>::failure(
            Error(ErrorCode::ResourceExhausted, "Clock wake handle exhausted"));
    const auto handle = next_wake_handle_;
    wake_targets_.emplace(
        handle, std::make_shared<const std::function<void()>>(std::move(callback)));
    next_wake_handle_ = handle == std::numeric_limits<WakeHandle>::max() ? 0 : handle + 1;
    return Result<WakeHandle>::success(handle);
}

void ClockState::unregister_wake_target(WakeHandle handle) noexcept {
    std::lock_guard lock(mutex_);
    wake_targets_.erase(handle);
}

std::vector<std::function<void()>> ClockState::collect_wake_targets_locked() const {
    std::vector<std::function<void()>> targets;
    targets.reserve(wake_targets_.size());
    for (const auto& entry : wake_targets_) {
        if (entry.second && *entry.second) targets.push_back(*entry.second);
    }
    return targets;
}

}  // namespace impl

Clock::Clock(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
Clock::~Clock() noexcept = default;
ClockType Clock::type() const noexcept { return impl_->type(); }
Result<TimePoint> Clock::now() const { return impl_->now(); }
Result<bool> Clock::ros_time_override_enabled() const { return impl_->ros_time_override_enabled(); }
Result<void> Clock::enable_ros_time_override(bool enabled) {
    return impl_->enable_ros_time_override(enabled);
}
Result<void> Clock::set_ros_time(TimePoint time) { return impl_->set_ros_time(time); }

}  // namespace dmw
