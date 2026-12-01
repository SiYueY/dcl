#include "dmw/clock.hpp"

#include <algorithm>
#include <atomic>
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

std::uint64_t allocate_clock_id() noexcept {
    static std::atomic<std::uint64_t> next_id{1};
    auto current = next_id.load(std::memory_order_relaxed);
    while (true) {
        if (current == 0) return 0;
        const auto next = current == std::numeric_limits<std::uint64_t>::max() ? 0 : current + 1;
        if (next_id.compare_exchange_weak(
                current, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            return current;
        }
    }
}

}  // namespace

ClockState::ClockState(
    std::shared_ptr<impl::Context> context, ClockType type, bool node_owned_ros) noexcept
: context_(std::move(context)),
  type_(type),
  clock_id_(allocate_clock_id()),
  node_owned_ros_(node_owned_ros),
  last_realtime_ns_(type == ClockType::Steady ? 0 : system_nanoseconds()),
  last_jump_previous_{0, type},
  last_jump_current_{0, type} {}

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
    WakeHandle last_wake = 0;
    std::uint64_t jump_limit = 0;
    {
        std::lock_guard lock(mutex_);
        if (failed) realtime_failed_.store(true, std::memory_order_release);
        if (ros_override_ && !failed) return;
        const auto now_ns = system_nanoseconds();
        const auto previous_ns = last_realtime_ns_;
        last_realtime_ns_ = now_ns;
        if (generation_ == std::numeric_limits<std::uint64_t>::max()) {
            realtime_failed_.store(true, std::memory_order_release);
        } else {
            ++generation_;
            if (backward) {
                rebase_generation_ = generation_;
                rebase_time_ = now_ns;
            }
        }
        if (!failed && !node_closed_.load(std::memory_order_acquire) &&
            !jump_exhausted_.load(std::memory_order_acquire)) {
            if (jump_revision_ == std::numeric_limits<std::uint64_t>::max()) {
                jump_exhausted_.store(true, std::memory_order_release);
            } else if (now_ns != previous_ns || backward) {
                ++jump_revision_;
                last_jump_kind_ = backward ? TimeJumpKind::Backward : TimeJumpKind::Forward;
                last_jump_previous_ = TimePoint{previous_ns, type_};
                last_jump_current_ = TimePoint{now_ns, type_};
            }
            if (!jump_events_.empty() && next_jump_registration_id_ > 1) {
                jump_limit = next_jump_registration_id_ - 1;
                for (const auto& record : jump_events_) {
                    if (const auto target = record.wait_state.lock()) target->set_pending();
                }
            }
        }
        if (!wake_targets_.empty()) last_wake = wake_targets_.rbegin()->first;
    }
    notify_wake_targets_noexcept(last_wake);
    notify_jump_events_noexcept(jump_limit);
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
    if (node_owned_ros_) {
        return Result<void>::failure(Error(
            ErrorCode::Unsupported, "ROS2 Node-owned clock cannot be enabled or disabled manually"));
    }
    return commit_ros_time_override(enabled);
}

Result<void> ClockState::set_ros_time_override_internal(bool enabled) {
    if (type_ != ClockType::Ros) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Clock is not a ROS clock"));
    }
    return commit_ros_time_override(enabled);
}

Result<ClockState::PreparedOverrideCommit>
ClockState::prepare_and_commit_ros_time_override_with(
    bool enabled, const std::function<void()>& noexcept_store_commit) {
    if (type_ != ClockType::Ros) {
        return Result<PreparedOverrideCommit>::failure(
            Error(ErrorCode::InvalidState, "Clock is not a ROS clock"));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<PreparedOverrideCommit>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    PreparedOverrideCommit prepared;
    {
        std::lock_guard lock(mutex_);
        if (node_closed_.load(std::memory_order_acquire)) {
            return Result<PreparedOverrideCommit>::failure(
                Error(ErrorCode::ParentDestroyed, "Owning Node is destroyed"));
        }
        if (ros_override_ != enabled) {
            if (generation_ == std::numeric_limits<std::uint64_t>::max() ||
                activation_generation_ == std::numeric_limits<std::uint64_t>::max() ||
                jump_revision_ == std::numeric_limits<std::uint64_t>::max()) {
                return Result<PreparedOverrideCommit>::failure(
                    Error(ErrorCode::ResourceExhausted, "Clock generation exhausted"));
            }
            // Prepare every allocating notification BEFORE mutating either
            // ClockState or ParameterStoreState.
            prepared.wake_targets = collect_wake_targets_locked();
            prepared.jump_targets = collect_jump_targets_locked();
            const auto sys_now = system_nanoseconds();
            const auto previous_point = enabled ? TimePoint{sys_now, ClockType::Ros}
                                                : TimePoint{ros_time_, ClockType::Ros};
            const auto current_point =
                enabled ? TimePoint{0, ClockType::Ros} : TimePoint{sys_now, ClockType::Ros};
            ros_override_ = enabled;
            ros_initialized_ = false;
            ros_time_ = 0;
            last_realtime_ns_ = sys_now;
            ++generation_;
            ++activation_generation_;
            rebase_generation_ = generation_;
            rebase_time_ = enabled ? 0 : sys_now;
            ++jump_revision_;
            last_jump_kind_ = enabled ? TimeJumpKind::Activated : TimeJumpKind::Deactivated;
            last_jump_previous_ = previous_point;
            last_jump_current_ = current_point;
            for (const auto& target : prepared.jump_targets) target->set_pending();
        }
        // Commit ParameterStoreState atomically while holding both locks.
        if (noexcept_store_commit) noexcept_store_commit();
    }
    return Result<PreparedOverrideCommit>::success(std::move(prepared));
}

void ClockState::notify_override_commit(PreparedOverrideCommit& commit) noexcept {
    for (auto& target : commit.wake_targets) {
        if (target) target();
    }
    for (const auto& target : commit.jump_targets) {
        if (target) target->notify_wait_set_noexcept();
    }
}

Result<void> ClockState::commit_ros_time_override(bool enabled) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    std::vector<std::function<void()>> targets;
    std::vector<std::shared_ptr<GuardConditionState>> jump_targets;
    {
        std::lock_guard lock(mutex_);
        if (node_closed_.load(std::memory_order_acquire)) {
            return Result<void>::failure(
                Error(ErrorCode::ParentDestroyed, "Owning Node is destroyed"));
        }
        if (ros_override_ == enabled) return Result<void>::success();
        if (generation_ == std::numeric_limits<std::uint64_t>::max() ||
            activation_generation_ == std::numeric_limits<std::uint64_t>::max() ||
            jump_revision_ == std::numeric_limits<std::uint64_t>::max()) {
            return Result<void>::failure(
                Error(ErrorCode::ResourceExhausted, "Clock generation exhausted"));
        }
        // Prepare every allocating notification before committing state.
        targets = collect_wake_targets_locked();
        jump_targets = collect_jump_targets_locked();
        const auto sys_now = system_nanoseconds();
        const auto previous_point = enabled ? TimePoint{sys_now, ClockType::Ros}
                                            : TimePoint{ros_time_, ClockType::Ros};
        const auto current_point =
            enabled ? TimePoint{0, ClockType::Ros} : TimePoint{sys_now, ClockType::Ros};
        ros_override_ = enabled;
        ros_initialized_ = false;
        ros_time_ = 0;
        last_realtime_ns_ = sys_now;
        ++generation_;
        ++activation_generation_;
        rebase_generation_ = generation_;
        rebase_time_ = enabled ? 0 : sys_now;
        ++jump_revision_;
        last_jump_kind_ = enabled ? TimeJumpKind::Activated : TimeJumpKind::Deactivated;
        last_jump_previous_ = previous_point;
        last_jump_current_ = current_point;
        for (const auto& target : jump_targets) target->set_pending();
    }
    for (auto& target : targets) target();
    for (const auto& target : jump_targets) target->notify_wait_set_noexcept();
    return Result<void>::success();
}

Result<void> ClockState::set_ros_time(TimePoint time) {
    if (type_ != ClockType::Ros || time.clock_type != ClockType::Ros) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "ROS time requires a ROS clock"));
    }
    if (node_owned_ros_) {
        return Result<void>::failure(
            Error(ErrorCode::Unsupported, "ROS2 Node-owned clock cannot be updated manually"));
    }
    return commit_ros_time(time, false, 0);
}

Result<std::pair<std::uint64_t, std::uint64_t>> ClockState::prepare_ros_time_update() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::pair<std::uint64_t, std::uint64_t>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    std::lock_guard lock(mutex_);
    if (node_closed_.load(std::memory_order_acquire) || !ros_override_ || clock_id_ == 0) {
        return Result<std::pair<std::uint64_t, std::uint64_t>>::failure(
            Error(ErrorCode::InvalidState, "Node ROS time override is not active"));
    }
    return Result<std::pair<std::uint64_t, std::uint64_t>>::success(
        std::make_pair(clock_id_, activation_generation_));
}

Result<void> ClockState::update_ros_time(
    std::uint64_t token_clock_id, std::uint64_t token_generation, TimePoint time) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    if (type_ != ClockType::Ros || time.clock_type != ClockType::Ros || time.nanoseconds < 0) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "ROS time update requires non-negative Ros time"));
    }
    if (token_clock_id == 0 || token_clock_id != clock_id_) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "ClockUpdateToken does not match this Node"));
    }
    return commit_ros_time(time, true, token_generation);
}

Result<void> ClockState::commit_ros_time(
    TimePoint time, bool from_token, std::uint64_t token_generation) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    std::vector<std::function<void()>> targets;
    std::vector<std::shared_ptr<GuardConditionState>> jump_targets;
    {
        std::lock_guard lock(mutex_);
        if (from_token) {
            if (node_closed_.load(std::memory_order_acquire) || !ros_override_ ||
                activation_generation_ != token_generation) {
                return Result<void>::failure(
                    Error(ErrorCode::Interrupted, "ClockUpdateToken is stale"));
            }
        }
        if (ros_initialized_ && ros_time_ == time.nanoseconds) return Result<void>::success();
        const bool record_jump = ros_override_ && time.nanoseconds != ros_time_;
        if (generation_ == std::numeric_limits<std::uint64_t>::max() ||
            (record_jump && jump_revision_ == std::numeric_limits<std::uint64_t>::max())) {
            return Result<void>::failure(
                Error(ErrorCode::ResourceExhausted, "Clock generation exhausted"));
        }
        if (ros_override_) {
            targets = collect_wake_targets_locked();
            if (record_jump) jump_targets = collect_jump_targets_locked();
        }
        const std::int64_t previous_ns = ros_time_;
        const bool rebase = !ros_initialized_ || time.nanoseconds < previous_ns;
        ros_time_ = time.nanoseconds;
        ros_initialized_ = true;
        ++generation_;
        if (ros_override_ && rebase) {
            rebase_generation_ = generation_;
            rebase_time_ = ros_time_;
        }
        if (record_jump) {
            ++jump_revision_;
            last_jump_kind_ =
                time.nanoseconds > previous_ns ? TimeJumpKind::Forward : TimeJumpKind::Backward;
            last_jump_previous_ = TimePoint{previous_ns, ClockType::Ros};
            last_jump_current_ = TimePoint{ros_time_, ClockType::Ros};
            for (const auto& target : jump_targets) target->set_pending();
        }
    }
    for (auto& target : targets) target();
    for (const auto& target : jump_targets) target->notify_wait_set_noexcept();
    return Result<void>::success();
}

Result<ClockState::JumpRegistration> ClockState::register_jump_event(
    const std::shared_ptr<GuardConditionState>& wait_state) {
    std::lock_guard lock(mutex_);
    if (node_closed_.load(std::memory_order_acquire)) {
        return Result<JumpRegistration>::failure(
            Error(ErrorCode::ParentDestroyed, "Owning Node is destroyed"));
    }
    if (jump_exhausted_.load(std::memory_order_acquire) || next_jump_registration_id_ == 0) {
        jump_exhausted_.store(true, std::memory_order_release);
        return Result<JumpRegistration>::failure(
            Error(ErrorCode::ResourceExhausted, "TimeJumpEvent registration ID exhausted"));
    }
    const auto id = next_jump_registration_id_;
    jump_events_.push_back(JumpEventRecord{id, wait_state});
    next_jump_registration_id_ = id == std::numeric_limits<std::uint64_t>::max() ? 0 : id + 1;
    return Result<JumpRegistration>::success(JumpRegistration{id, jump_revision_});
}

void ClockState::unregister_jump_event(std::uint64_t registration_id) noexcept {
    if (registration_id == 0) return;
    std::lock_guard lock(mutex_);
    const auto found = std::find_if(
        jump_events_.begin(), jump_events_.end(),
        [registration_id](const JumpEventRecord& record) {
            return record.registration_id == registration_id;
        });
    if (found != jump_events_.end()) jump_events_.erase(found);
}

ClockState::JumpSnapshot ClockState::snapshot_jump() const noexcept {
    std::lock_guard lock(mutex_);
    return JumpSnapshot{last_jump_kind_, last_jump_previous_, last_jump_current_, jump_revision_};
}

void ClockState::clear_jump_pending_if_current(
    std::uint64_t observed_revision, GuardConditionState& wait_state) noexcept {
    std::lock_guard lock(mutex_);
    if (jump_revision_ == observed_revision) wait_state.clear_pending();
}

void ClockState::close_node_clock() noexcept {
    std::vector<JumpEventRecord> records;
    WakeHandle last_wake = 0;
    {
        std::lock_guard lock(mutex_);
        node_closed_.store(true, std::memory_order_release);
        if (activation_generation_ != std::numeric_limits<std::uint64_t>::max()) {
            ++activation_generation_;
        }
        records.swap(jump_events_);
        if (!wake_targets_.empty()) last_wake = wake_targets_.rbegin()->first;
    }
    for (const auto& record : records) {
        if (const auto target = record.wait_state.lock()) target->close();
    }
    notify_wake_targets_noexcept(last_wake);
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

std::vector<std::shared_ptr<GuardConditionState>> ClockState::collect_jump_targets_locked() const {
    std::vector<std::shared_ptr<GuardConditionState>> targets;
    targets.reserve(jump_events_.size());
    for (const auto& record : jump_events_) {
        if (auto target = record.wait_state.lock()) targets.push_back(std::move(target));
    }
    return targets;
}

void ClockState::notify_wake_targets_noexcept(WakeHandle last) noexcept {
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

void ClockState::notify_jump_events_noexcept(std::uint64_t limit) noexcept {
    std::uint64_t previous_id = 0;
    while (previous_id < limit) {
        std::shared_ptr<GuardConditionState> target;
        {
            std::lock_guard lock(mutex_);
            const auto next = std::find_if(
                jump_events_.begin(), jump_events_.end(),
                [limit, previous_id](const JumpEventRecord& record) {
                    return record.registration_id > previous_id && record.registration_id <= limit;
                });
            if (next == jump_events_.end()) break;
            previous_id = next->registration_id;
            target = next->wait_state.lock();
        }
        if (target) target->notify_wait_set_noexcept();
    }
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
