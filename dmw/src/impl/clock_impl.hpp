#ifndef DMW_IMPL__CLOCK_IMPL_HPP_
#define DMW_IMPL__CLOCK_IMPL_HPP_

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "dmw/clock.hpp"
#include "dmw/time_jump_event.hpp"
#include "impl/context.hpp"
#include "impl/guard_condition_impl.hpp"
#include "impl/realtime_monitor.hpp"

namespace dmw {

namespace impl {

/// Language-neutral clock runtime shared by every Clock facade of one Context.
///
/// The state owns no public Clock/Timer object.  Dependents (Timer, WaitSet)
/// register a wake callback and are notified outside the clock lock whenever a
/// committed clock update changes logical readiness.
class ClockState : public std::enable_shared_from_this<ClockState> {
public:
    using WakeHandle = std::uint64_t;

    struct Snapshot {
        std::int64_t now;
        bool ros_override;
        bool initialized;
        std::uint64_t rebase_generation;
        std::int64_t rebase_time;
    };

    struct JumpSnapshot {
        TimeJumpKind kind{TimeJumpKind::Forward};
        TimePoint previous{};
        TimePoint current{};
        std::uint64_t revision{0};
    };

    struct JumpRegistration {
        std::uint64_t id{0};
        std::uint64_t initial_revision{0};
    };

    /// Notifications captured under ClockState::mutex_ to be dispatched after
    /// releasing every lock (ParameterStoreState::mutex_ and ClockState::mutex_).
    struct PreparedOverrideCommit {
        std::vector<std::function<void()>> wake_targets;
        std::vector<std::shared_ptr<GuardConditionState>> jump_targets;
    };

    ClockState(
        std::shared_ptr<impl::Context> context, ClockType type,
        bool node_owned_ros = false) noexcept;

    ~ClockState() noexcept;
    Result<void> initialize_realtime_monitor();
    void on_realtime_change(bool backward, bool failed) noexcept;
    bool realtime_available() const noexcept {
        return !realtime_failed_.load(std::memory_order_acquire);
    }

    ClockType type() const noexcept { return type_; }
    std::uint64_t clock_id() const noexcept { return clock_id_; }
    bool node_owned_ros() const noexcept { return node_owned_ros_; }
    bool node_closed() const noexcept { return node_closed_.load(std::memory_order_acquire); }
    bool jump_exhausted() const noexcept {
        return jump_exhausted_.load(std::memory_order_acquire);
    }

    const std::shared_ptr<impl::Context>& context() const noexcept { return context_; }

    Result<TimePoint> now() const;

    /// Current clock value in nanoseconds for this clock's own time domain.
    ///
    /// Unlike now() this performs no Context operation-guard check, so it is
    /// safe for readiness evaluation inside a WaitSet loop.
    std::int64_t current_nanoseconds() const noexcept;
    Snapshot snapshot() const noexcept;

    /// True when this is a ROS clock whose value is driven by override only.
    bool ros_override_active() const noexcept;

    Result<bool> ros_time_override_enabled() const;

    Result<void> enable_ros_time_override(bool enabled);

    Result<void> set_ros_time(TimePoint time);

    /// Internal ROS override activation used by Node-owned TimeSource / use_sim_time.
    Result<void> set_ros_time_override_internal(bool enabled);

    /// Two-phase atomic commit invoked under ParameterStoreState::mutex_ (fixed
    /// lock order ParameterStore -> ClockState). Preallocates notification
    /// targets, commits ClockState override and invokes `noexcept_store_commit`
    /// while holding both locks so no observer can see a half-committed state.
    /// Caller MUST call notify_override_commit() after releasing all locks.
    Result<PreparedOverrideCommit> prepare_and_commit_ros_time_override_with(
        bool enabled, const std::function<void()>& noexcept_store_commit);

    static void notify_override_commit(PreparedOverrideCommit& commit) noexcept;

    /// Capture clock identity + activation generation for a Node ROS time update.
    Result<std::pair<std::uint64_t, std::uint64_t>> prepare_ros_time_update() const;

    /// Commit a validated ROS time sample against a previously captured token.
    Result<void> update_ros_time(
        std::uint64_t token_clock_id, std::uint64_t token_generation, TimePoint time);

    /// Register an independent TimeJumpEvent cursor.
    Result<JumpRegistration> register_jump_event(
        const std::shared_ptr<GuardConditionState>& wait_state);
    void unregister_jump_event(std::uint64_t registration_id) noexcept;
    JumpSnapshot snapshot_jump() const noexcept;
    void clear_jump_pending_if_current(
        std::uint64_t observed_revision, GuardConditionState& wait_state) noexcept;

    /// Logical close for a Node-owned ROS clock: invalidates update tokens,
    /// closes TimeJumpEvents, and wakes observers.
    void close_node_clock() noexcept;

    /// Monotonic counter advanced by every committed ROS-time update.
    std::uint64_t generation() const noexcept {
        std::lock_guard lock(mutex_);
        return generation_;
    }

    /// Register a wake target invoked after each committed clock update.
    Result<WakeHandle> register_wake_target(std::function<void()> callback);

    void unregister_wake_target(WakeHandle handle) noexcept;

private:
    friend struct ClockStateTestAccess;
    struct JumpEventRecord {
        std::uint64_t registration_id;
        std::weak_ptr<GuardConditionState> wait_state;
    };

    Result<void> commit_ros_time_override(bool enabled);
    Result<void> commit_ros_time(
        TimePoint time, bool from_token, std::uint64_t token_generation);
    std::vector<std::function<void()>> collect_wake_targets_locked() const;
    std::vector<std::shared_ptr<GuardConditionState>> collect_jump_targets_locked() const;
    void notify_wake_targets_noexcept(WakeHandle last) noexcept;
    void notify_jump_events_noexcept(std::uint64_t limit) noexcept;

    std::shared_ptr<impl::Context> context_;
    const ClockType type_;
    const std::uint64_t clock_id_;
    const bool node_owned_ros_{false};
    mutable std::mutex mutex_;
    bool ros_override_{false};
    bool ros_initialized_{false};
    std::int64_t ros_time_{0};
    std::int64_t last_realtime_ns_{0};
    std::uint64_t generation_{0};
    std::uint64_t activation_generation_{0};
    std::uint64_t rebase_generation_{0};
    std::int64_t rebase_time_{0};
    std::uint64_t jump_revision_{0};
    TimeJumpKind last_jump_kind_{TimeJumpKind::Forward};
    TimePoint last_jump_previous_{0, ClockType::Ros};
    TimePoint last_jump_current_{0, ClockType::Ros};
    std::uint64_t next_wake_handle_{1};
    std::map<WakeHandle, std::shared_ptr<const std::function<void()>>> wake_targets_;
    std::uint64_t next_jump_registration_id_{1};
    std::vector<JumpEventRecord> jump_events_;
    std::shared_ptr<RealtimeMonitor> realtime_monitor_;
    RealtimeMonitor::Handle realtime_handle_{0};
    std::atomic<bool> realtime_failed_{false};
    std::atomic<bool> node_closed_{false};
    std::atomic<bool> jump_exhausted_{false};
};

}  // namespace impl

class Clock::Impl {
public:
    Impl(std::shared_ptr<impl::Context> context, ClockType type)
    : state_(std::make_shared<impl::ClockState>(std::move(context), type)) {}

    explicit Impl(std::shared_ptr<impl::ClockState> state) noexcept : state_(std::move(state)) {}

    ClockType type() const noexcept { return state_->type(); }
    Result<TimePoint> now() const { return state_->now(); }
    Result<bool> ros_time_override_enabled() const { return state_->ros_time_override_enabled(); }
    Result<void> enable_ros_time_override(bool enabled) {
        return state_->enable_ros_time_override(enabled);
    }
    Result<void> set_ros_time(TimePoint time) { return state_->set_ros_time(time); }

    const std::shared_ptr<impl::ClockState>& state() const noexcept { return state_; }

private:
    std::shared_ptr<impl::ClockState> state_;
};

}  // namespace dmw

#endif  // DMW_IMPL__CLOCK_IMPL_HPP_
