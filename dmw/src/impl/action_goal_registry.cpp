#include "impl/action_goal_registry.hpp"

#include <algorithm>
#include <tuple>
#include <unordered_set>
#include <utility>

#include "dmw/error.hpp"
#include "impl/deadline.hpp"

namespace dmw::impl {

namespace {

/// Goal state machine. Any other transition is InvalidState.
std::optional<GoalState> next_goal_state(GoalState state, GoalEvent event) noexcept {
    switch (state) {
        case GoalState::Accepted:
            if (event == GoalEvent::Execute) return GoalState::Executing;
            if (event == GoalEvent::CancelGoal) return GoalState::Canceling;
            return std::nullopt;
        case GoalState::Executing:
            if (event == GoalEvent::CancelGoal) return GoalState::Canceling;
            if (event == GoalEvent::Succeed) return GoalState::Succeeded;
            if (event == GoalEvent::Abort) return GoalState::Aborted;
            return std::nullopt;
        case GoalState::Canceling:
            if (event == GoalEvent::Succeed) return GoalState::Succeeded;
            if (event == GoalEvent::Abort) return GoalState::Aborted;
            if (event == GoalEvent::Canceled) return GoalState::Canceled;
            return std::nullopt;
        default:
            return std::nullopt;
    }
}

bool goal_info_less(const GoalInfo& lhs, const GoalInfo& rhs) noexcept {
    return std::tie(lhs.accepted_stamp, lhs.goal_id.data) <
           std::tie(rhs.accepted_stamp, rhs.goal_id.data);
}

}  // namespace

Result<void> ActionGoalRegistry::reserve(const GoalId& goal_id) {
    std::lock_guard lock(mutex_);
    if (goals_.count(goal_id) != 0) {
        return Result<void>::failure(Error(ErrorCode::AlreadyExists, "Goal is already registered"));
    }
    const std::size_t occupied = goals_.size() + expired_notifications_.size();
    if (occupied >= max_goal_records_) {
        return Result<void>::failure(
            Error(ErrorCode::ResourceExhausted, "ActionServer max_goal_records capacity exhausted"));
    }
    // Preallocate expiry notification storage BEFORE inserting the goal so
    // expiry pruning never allocates and can never lose a notification.
    const std::size_t needed_notification_capacity = occupied + 1;
    if (expired_notifications_.capacity() < needed_notification_capacity) {
        expired_notifications_.reserve(needed_notification_capacity);
    }
    goals_.emplace(goal_id, GoalRecord{});
    return Result<void>::success();
}

void ActionGoalRegistry::rollback_reservation(const GoalId& goal_id) noexcept {
    std::lock_guard lock(mutex_);
    const auto found = goals_.find(goal_id);
    if (found != goals_.end() && found->second.phase == RecordPhase::Reserved) {
        goals_.erase(found);
    }
}

void ActionGoalRegistry::mark_indeterminate_fault(const GoalId& goal_id) noexcept {
    std::lock_guard lock(mutex_);
    const auto found = goals_.find(goal_id);
    if (found != goals_.end() && found->second.phase == RecordPhase::Reserved) {
        found->second.phase = RecordPhase::IndeterminateFault;
    }
}

bool ActionGoalRegistry::is_reserved(const GoalId& goal_id) const {
    std::lock_guard lock(mutex_);
    return goals_.count(goal_id) != 0;
}

bool ActionGoalRegistry::commit(const GoalInfo& goal_info, GoalAcceptMode mode) noexcept {
    std::lock_guard lock(mutex_);
    const auto found = goals_.find(goal_info.goal_id);
    if (found == goals_.end() || found->second.phase != RecordPhase::Reserved) return false;
    GoalRecord& record = found->second;
    record.info = goal_info;
    record.state = mode == GoalAcceptMode::Execute ? GoalState::Executing : GoalState::Accepted;
    record.phase = RecordPhase::Committed;
    record.expiry_scheduled = false;
    record.pending_result_requests.clear();
    return true;
}

bool ActionGoalRegistry::logically_expired_locked(
    const GoalRecord& record, std::chrono::steady_clock::time_point now) const noexcept {
    if (!record.expiry_scheduled) return false;
    return now >= record.expiry_deadline;
}

void ActionGoalRegistry::prune_expired_locked(
    std::chrono::steady_clock::time_point now) noexcept {
    bool pruned_any = false;
    for (auto entry = goals_.begin(); entry != goals_.end();) {
        GoalRecord& record = entry->second;
        if (record.phase == RecordPhase::Committed && logically_expired_locked(record, now) &&
            record.pending_result_requests.empty()) {
            // Storage was pre-reserved in reserve() / take_expired_goals(), so
            // push_back never allocates here.
            expired_notifications_.push_back(entry->first);
            entry = goals_.erase(entry);
            pruned_any = true;
            continue;
        }
        ++entry;
    }
    if (pruned_any) notify_expiry_locked();
}

Result<GoalState> ActionGoalRegistry::state(const GoalId& goal_id) const {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(mutex_);
    const auto found = goals_.find(goal_id);
    if (found == goals_.end() || found->second.phase != RecordPhase::Committed ||
        logically_expired_locked(found->second, now)) {
        return Result<GoalState>::failure(Error(ErrorCode::NotFound, "Goal is not registered"));
    }
    return Result<GoalState>::success(found->second.state);
}

Result<GoalTransition> ActionGoalRegistry::update_state(const GoalId& goal_id, GoalEvent event) {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(mutex_);
    const auto found = goals_.find(goal_id);
    if (found == goals_.end() || found->second.phase != RecordPhase::Committed ||
        logically_expired_locked(found->second, now)) {
        return Result<GoalTransition>::failure(
            Error(ErrorCode::NotFound, "Goal is not registered"));
    }
    GoalRecord& record = found->second;
    if (is_terminal_goal_state(record.state)) {
        return Result<GoalTransition>::failure(
            Error(ErrorCode::InvalidState, "Goal is already terminal"));
    }
    const auto next = next_goal_state(record.state, event);
    if (!next) {
        return Result<GoalTransition>::failure(
            Error(ErrorCode::InvalidState, "Goal transition is not allowed"));
    }
    GoalTransition transition{};
    transition.goal = record.info;
    transition.previous = record.state;
    transition.current = next.value();
    record.state = next.value();
    if (is_terminal_goal_state(record.state)) {
        const auto now = std::chrono::steady_clock::now();
        record.terminal_time = now;
        record.expiry_deadline = saturating_steady_add(now, result_timeout_);
        record.expiry_scheduled = true;
        if (logically_expired_locked(record, now)) {
            prune_expired_locked(now);
        } else {
            notify_expiry_locked();
        }
    }
    return Result<GoalTransition>::success(transition);
}

Result<CancelSelection> ActionGoalRegistry::select_cancel_goals(
    const CancelGoalCriteria& criteria) const {
    if (criteria.stamp < std::chrono::nanoseconds::zero()) {
        return Result<CancelSelection>::failure(
            Error(ErrorCode::InvalidArgument, "Cancel stamp must not be negative"));
    }
    const bool wildcard = is_zero_goal_id(criteria.goal_id);
    const bool time_bounded = criteria.stamp != std::chrono::nanoseconds::zero();
    const auto now = std::chrono::steady_clock::now();

    std::lock_guard lock(mutex_);
    CancelSelection selection{};
    selection.code = CancelSelectionCode::None;

    for (const auto& entry : goals_) {
        const GoalRecord& record = entry.second;
        if (record.phase != RecordPhase::Committed) continue;
        if (logically_expired_locked(record, now)) continue;
        if (!is_cancelable_goal_state(record.state)) continue;
        const bool exact_match = !wildcard && record.info.goal_id == criteria.goal_id;
        const bool before_stamp = time_bounded && record.info.accepted_stamp <= criteria.stamp;
        const bool selected = wildcard ? (time_bounded ? before_stamp : true)
                                       : (time_bounded ? (exact_match || before_stamp)
                                                       : exact_match);
        if (selected) selection.candidates.push_back(record.info);
    }
    std::sort(selection.candidates.begin(), selection.candidates.end(), goal_info_less);

    if (!selection.candidates.empty()) {
        selection.code = CancelSelectionCode::None;
    } else if (!wildcard) {
        const auto exact = goals_.find(criteria.goal_id);
        if (exact == goals_.end() || exact->second.phase != RecordPhase::Committed ||
            logically_expired_locked(exact->second, now)) {
            selection.code = CancelSelectionCode::UnknownGoal;
        } else if (is_terminal_goal_state(exact->second.state)) {
            selection.code = CancelSelectionCode::GoalTerminated;
        } else {
            selection.code = CancelSelectionCode::Rejected;
        }
    } else {
        selection.code = CancelSelectionCode::Rejected;
    }
    return Result<CancelSelection>::success(std::move(selection));
}

Result<std::vector<GoalInfo>> ActionGoalRegistry::commit_cancel_goals(
    const std::vector<GoalId>& goal_ids) {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(mutex_);

    // Deduplicate and revalidate every candidate under the GoalRegistry lock
    // BEFORE allocating or mutating any goal state.
    std::vector<GoalRecord*> valid_records;
    valid_records.reserve(goal_ids.size());
    std::unordered_set<GoalId, GoalIdHash> seen;
    seen.reserve(goal_ids.size());
    for (const auto& id : goal_ids) {
        if (!seen.insert(id).second) continue;
        const auto found = goals_.find(id);
        if (found == goals_.end() || found->second.phase != RecordPhase::Committed) continue;
        if (logically_expired_locked(found->second, now)) continue;
        if (!is_cancelable_goal_state(found->second.state)) continue;
        valid_records.push_back(&found->second);
    }

    // Preallocate the return vector before mutating any state so the batch
    // commit itself is allocation-free and cannot partially fail.
    std::vector<GoalInfo> committed;
    committed.reserve(valid_records.size());
    for (GoalRecord* record : valid_records) {
        record->state = GoalState::Canceling;
        committed.push_back(record->info);
    }
    std::sort(committed.begin(), committed.end(), goal_info_less);
    return Result<std::vector<GoalInfo>>::success(std::move(committed));
}

Result<ResultRequestDisposition> ActionGoalRegistry::associate_result_request(
    const RequestId& request_id, const GoalId& goal_id) {
    std::lock_guard lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    prune_expired_locked(now);
    const auto found = goals_.find(goal_id);
    if (found == goals_.end() || found->second.phase != RecordPhase::Committed ||
        logically_expired_locked(found->second, now)) {
        return Result<ResultRequestDisposition>::success(ResultRequestDisposition::UnknownGoal);
    }
    GoalRecord& record = found->second;
    if (is_terminal_goal_state(record.state)) {
        return Result<ResultRequestDisposition>::success(ResultRequestDisposition::Terminal);
    }
    // A RequestId belongs to at most one goal, including repeated association.
    for (const auto& entry : goals_) {
        const auto& requests = entry.second.pending_result_requests;
        if (std::find(requests.begin(), requests.end(), request_id) != requests.end()) {
            return Result<ResultRequestDisposition>::failure(
                Error(ErrorCode::AlreadyExists, "Result request is already associated"));
        }
    }
    // Reserve transfer storage before committing the association (RC-06).
    record.pending_result_requests.reserve(record.pending_result_requests.size() + 1);
    record.pending_result_requests.push_back(request_id);
    return Result<ResultRequestDisposition>::success(ResultRequestDisposition::Pending);
}

void ActionGoalRegistry::remove_result_request(const RequestId& request_id) noexcept {
    std::lock_guard lock(mutex_);
    bool removed = false;
    for (auto& entry : goals_) {
        auto& requests = entry.second.pending_result_requests;
        const auto before = requests.size();
        requests.erase(std::remove(requests.begin(), requests.end(), request_id), requests.end());
        if (requests.size() != before) removed = true;
    }
    if (removed) prune_expired_locked(std::chrono::steady_clock::now());
}

Result<std::vector<RequestId>> ActionGoalRegistry::take_pending_result_requests(
    const GoalId& goal_id) {
    std::lock_guard lock(mutex_);
    const auto found = goals_.find(goal_id);
    if (found == goals_.end() || found->second.phase != RecordPhase::Committed) {
        return Result<std::vector<RequestId>>::failure(
            Error(ErrorCode::NotFound, "Goal is not registered"));
    }
    // Allocation-free noexcept transfer of pending RequestId ownership (RC-06).
    std::vector<RequestId> requests;
    requests.swap(found->second.pending_result_requests);
    prune_expired_locked(std::chrono::steady_clock::now());
    return Result<std::vector<RequestId>>::success(std::move(requests));
}

Result<std::vector<GoalStatusInfo>> ActionGoalRegistry::status_snapshot() {
    std::lock_guard lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    prune_expired_locked(now);
    std::vector<GoalStatusInfo> snapshot;
    snapshot.reserve(goals_.size());
    for (const auto& entry : goals_) {
        if (entry.second.phase != RecordPhase::Committed) continue;
        if (logically_expired_locked(entry.second, now)) continue;
        snapshot.push_back(GoalStatusInfo{entry.second.info, entry.second.state});
    }
    std::sort(
        snapshot.begin(), snapshot.end(),
        [](const GoalStatusInfo& lhs, const GoalStatusInfo& rhs) {
            return goal_info_less(lhs.goal, rhs.goal);
        });
    return Result<std::vector<GoalStatusInfo>>::success(std::move(snapshot));
}

Result<std::vector<GoalId>> ActionGoalRegistry::take_expired_goals() {
    std::lock_guard lock(mutex_);
    prune_expired_locked(std::chrono::steady_clock::now());
    // Preallocate replacement buffer BEFORE consuming notifications so bad_alloc
    // leaves every queued expiry notification and slot untouched (§3.9.10).
    std::vector<GoalId> replacement;
    replacement.reserve(goals_.size());
    expired_notifications_.swap(replacement);
    return Result<std::vector<GoalId>>::success(std::move(replacement));
}

void ActionGoalRegistry::notify_expiry_locked() noexcept {
    for (auto entry = expiry_observers_.begin(); entry != expiry_observers_.end();) {
        if (const auto observer = entry->lock()) {
            observer->wake();
            ++entry;
        } else {
            entry = expiry_observers_.erase(entry);
        }
    }
}

void ActionGoalRegistry::observe_expiry(const std::shared_ptr<LogicalWaitObserver>& observer) {
    std::lock_guard lock(mutex_);
    for (const auto& weak : expiry_observers_) {
        if (weak.lock() == observer) return;
    }
    expiry_observers_.push_back(observer);
}

bool ActionGoalRegistry::expiry_ready() const {
    std::lock_guard lock(mutex_);
    if (!expired_notifications_.empty()) return true;
    const auto now = std::chrono::steady_clock::now();
    for (const auto& entry : goals_) {
        const GoalRecord& record = entry.second;
        if (record.phase == RecordPhase::Committed && logically_expired_locked(record, now) &&
            record.pending_result_requests.empty()) {
            return true;
        }
    }
    return false;
}

Result<std::optional<std::chrono::steady_clock::time_point>> ActionGoalRegistry::earliest_expiry()
    const {
    std::lock_guard lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    std::optional<std::chrono::steady_clock::time_point> earliest;
    for (const auto& entry : goals_) {
        const GoalRecord& record = entry.second;
        if (record.phase != RecordPhase::Committed || !record.expiry_scheduled) continue;
        // A logically expired record still holding pending result associations
        // must not repeatedly trigger empty wakes; taking/discarding those
        // associations will prune and wake observers directly (§3.9.10).
        if (logically_expired_locked(record, now) && !record.pending_result_requests.empty()) {
            continue;
        }
        if (!earliest || record.expiry_deadline < *earliest) earliest = record.expiry_deadline;
    }
    return Result<std::optional<std::chrono::steady_clock::time_point>>::success(earliest);
}

std::size_t ActionGoalRegistry::committed_goal_count() const {
    std::lock_guard lock(mutex_);
    std::size_t count = 0;
    for (const auto& entry : goals_) {
        if (entry.second.phase == RecordPhase::Committed) ++count;
    }
    return count;
}

std::size_t ActionGoalRegistry::occupied_slot_count() const {
    std::lock_guard lock(mutex_);
    return goals_.size() + expired_notifications_.size();
}

}  // namespace dmw::impl
