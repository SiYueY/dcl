#ifndef DMW_IMPL__ACTION_GOAL_REGISTRY_HPP_
#define DMW_IMPL__ACTION_GOAL_REGISTRY_HPP_

#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "dmw/action_common.hpp"
#include "dmw/result.hpp"
#include "impl/logical_wait_observer.hpp"

namespace dmw::impl {

/// Node-local Action goal state.
///
/// This is the sole authority for the Goal FSM, accept reservations, pending
/// GetResult requests and result expiry. It owns no DDS entity and never runs
/// a background thread.
class ActionGoalRegistry {
public:
    explicit ActionGoalRegistry(
        std::chrono::nanoseconds result_timeout, std::size_t max_goal_records = 4096) noexcept
    : result_timeout_(result_timeout < std::chrono::nanoseconds::zero()
                          ? std::chrono::nanoseconds::zero()
                          : result_timeout),
      max_goal_records_(max_goal_records == 0 ? 1 : max_goal_records) {}

    /// Reserve a GoalId and preallocate expiry-notification storage before the
    /// accepted response is written. Returns AlreadyExists if the GoalId is
    /// already reserved/committed/indeterminate, or ResourceExhausted when
    /// max_goal_records (covering reserved, active, terminal, faulted, and
    /// unconsumed expiry notifications) is saturated.
    Result<void> reserve(const GoalId& goal_id);

    /// Drop a pre-commit reservation after a proven pre-commit failure or
    /// confirmed target-gone suppression.
    void rollback_reservation(const GoalId& goal_id) noexcept;

    /// Retain a reserved GoalId in IndeterminateFault so it can never be reused
    /// or published as a committed GoalRecord.
    void mark_indeterminate_fault(const GoalId& goal_id) noexcept;

    bool is_reserved(const GoalId& goal_id) const;

    /// Allocation-free, noexcept commit of a previously reserved GoalId.
    bool commit(const GoalInfo& goal_info, GoalAcceptMode mode) noexcept;

    Result<GoalState> state(const GoalId& goal_id) const;

    Result<GoalTransition> update_state(const GoalId& goal_id, GoalEvent event);

    Result<CancelSelection> select_cancel_goals(const CancelGoalCriteria& criteria) const;

    /// Revalidate and atomically transition all still-cancelable candidates in
    /// `goal_ids` to Canceling. Preallocates the output vector before mutating
    /// any goal state.
    Result<std::vector<GoalInfo>> commit_cancel_goals(const std::vector<GoalId>& goal_ids);

    Result<ResultRequestDisposition> associate_result_request(
        const RequestId& request_id, const GoalId& goal_id);

    Result<std::vector<RequestId>> take_pending_result_requests(const GoalId& goal_id);
    void remove_result_request(const RequestId& request_id) noexcept;

    Result<std::vector<GoalStatusInfo>> status_snapshot();

    Result<std::vector<GoalId>> take_expired_goals();
    bool expiry_ready() const;
    void observe_expiry(const std::shared_ptr<LogicalWaitObserver>& observer);

    /// Earliest absolute steady deadline at which an un-expired terminal goal expires.
    Result<std::optional<std::chrono::steady_clock::time_point>> earliest_expiry() const;

    /// Number of committed goals; reserved and indeterminate-fault entries are excluded.
    std::size_t committed_goal_count() const;

    /// Total occupied slots against max_goal_records (goals + unconsumed expiry notifications).
    std::size_t occupied_slot_count() const;

private:
    enum class RecordPhase { Reserved, Committed, IndeterminateFault };

    struct GoalRecord {
        GoalInfo info;
        GoalState state{GoalState::Unknown};
        RecordPhase phase{RecordPhase::Reserved};
        bool expiry_scheduled{false};
        std::chrono::steady_clock::time_point terminal_time{};
        std::chrono::steady_clock::time_point expiry_deadline{};
        std::vector<RequestId> pending_result_requests;
    };

    bool logically_expired_locked(
        const GoalRecord& record, std::chrono::steady_clock::time_point now) const noexcept;

    // Allocation-free pruning: moves erasable expired goals into pre-reserved
    // `expired_notifications_` before erasing them from `goals_`.
    void prune_expired_locked(std::chrono::steady_clock::time_point now) noexcept;
    void notify_expiry_locked() noexcept;

    mutable std::mutex mutex_;
    const std::chrono::nanoseconds result_timeout_;
    const std::size_t max_goal_records_;
    std::unordered_map<GoalId, GoalRecord, GoalIdHash> goals_;
    std::vector<GoalId> expired_notifications_;
    std::vector<std::weak_ptr<LogicalWaitObserver>> expiry_observers_;
};

}  // namespace dmw::impl

#endif  // DMW_IMPL__ACTION_GOAL_REGISTRY_HPP_
