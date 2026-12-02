#pragma once
#include <dclcpp/entity.hpp>
#include <dclcpp/future.hpp>
#include <dclcpp/type_support.hpp>
#include <dclcpp/private/runtime_bridge.hpp>

#include <atomic>
#include <mutex>

namespace dclcpp {
enum class GoalResponse { Reject, AcceptAndExecute, AcceptAndDefer };
enum class CancelResponse { Reject, Accept };

template<class A> struct WrappedResult {
    dmw::GoalId goal_id;
    dmw::GoalState state;
    std::shared_ptr<const typename A::Result> result;
};

template<class A> class ClientGoalHandle {
public:
    dmw::GoalId goal_id() const noexcept {
        return state_ ? state_->goal_id : dmw::GoalId{};
    }
    bool accepted() const noexcept {
        return state_ && state_->accepted;
    }
    dmw::GoalState status() const noexcept {
        return state_ ? state_->status.load(std::memory_order_acquire) : dmw::GoalState::Unknown;
    }
    Result<Future<WrappedResult<A>>> get_result_async(
        WaitTimeout timeout = WaitTimeout::infinite()) {
        if (!state_ || !state_->accepted || !state_->get_result_fn) {
            return Result<Future<WrappedResult<A>>>::failure(
                Error(ErrorCode::InvalidState, "ClientGoalHandle is not accepted"));
        }
        return state_->get_result_fn(state_->goal_id, timeout);
    }
    Result<Future<typename ActionTypeSupport<A>::CancelGoalResponse>> cancel_goal_async(
        WaitTimeout timeout = WaitTimeout::infinite()) {
        using CancelResp = typename ActionTypeSupport<A>::CancelGoalResponse;
        if (!state_ || !state_->accepted || !state_->cancel_goal_fn) {
            return Result<Future<CancelResp>>::failure(
                Error(ErrorCode::InvalidState, "ClientGoalHandle is not accepted"));
        }
        return state_->cancel_goal_fn(state_->goal_id, timeout);
    }

private:
    template<class> friend class ActionClient;
    template<class> friend class ActionServer;
    friend class Node;
    ClientGoalHandle() = default;
    struct State {
        dmw::GoalId goal_id{};
        bool accepted{false};
        std::atomic<dmw::GoalState> status{dmw::GoalState::Unknown};
        std::function<Result<Future<WrappedResult<A>>>(const dmw::GoalId&, WaitTimeout)>
            get_result_fn;
        std::function<Result<Future<typename ActionTypeSupport<A>::CancelGoalResponse>>(
            const dmw::GoalId&, WaitTimeout)>
            cancel_goal_fn;
    };
    std::shared_ptr<State> state_;
};

template<class A> class ServerGoalHandle {
public:
    dmw::GoalId goal_id() const noexcept {
        return state_ ? state_->goal_id : dmw::GoalId{};
    }
    std::shared_ptr<const typename A::Goal> goal() const {
        return state_ ? state_->goal : nullptr;
    }
    bool is_canceling() const noexcept {
        return state_ && state_->canceling.load(std::memory_order_acquire);
    }
    Result<void> execute() {
        if (!state_ || !state_->execute_fn) {
            return Result<void>::failure(
                Error(ErrorCode::ParentDestroyed, "ServerGoalHandle is inactive"));
        }
        return state_->execute_fn();
    }
    Result<void> publish_feedback(const typename A::Feedback& feedback) {
        if (!state_ || !state_->feedback_fn) {
            return Result<void>::failure(
                Error(ErrorCode::ParentDestroyed, "ServerGoalHandle is inactive"));
        }
        return state_->feedback_fn(feedback);
    }
    Result<void> succeed(const typename A::Result& result) {
        if (!state_ || !state_->terminal_fn) {
            return Result<void>::failure(
                Error(ErrorCode::ParentDestroyed, "ServerGoalHandle is inactive"));
        }
        return state_->terminal_fn(dmw::GoalEvent::Succeed, result);
    }
    Result<void> abort(const typename A::Result& result) {
        if (!state_ || !state_->terminal_fn) {
            return Result<void>::failure(
                Error(ErrorCode::ParentDestroyed, "ServerGoalHandle is inactive"));
        }
        return state_->terminal_fn(dmw::GoalEvent::Abort, result);
    }
    Result<void> canceled(const typename A::Result& result) {
        if (!state_ || !state_->terminal_fn) {
            return Result<void>::failure(
                Error(ErrorCode::ParentDestroyed, "ServerGoalHandle is inactive"));
        }
        return state_->terminal_fn(dmw::GoalEvent::Canceled, result);
    }

private:
    template<class> friend class ActionClient;
    template<class> friend class ActionServer;
    friend class Node;
    ServerGoalHandle() = default;
    struct State {
        dmw::GoalId goal_id{};
        std::shared_ptr<const typename A::Goal> goal;
        std::atomic<bool> canceling{false};
        std::atomic<bool> terminal{false};
        std::function<Result<void>()> execute_fn;
        std::function<Result<void>(const typename A::Feedback&)> feedback_fn;
        std::function<Result<void>(dmw::GoalEvent, const typename A::Result&)> terminal_fn;
    };
    std::shared_ptr<State> state_;
};

template<class A> struct ActionServerCallbacks {
    std::function<GoalResponse(const dmw::GoalId&, std::shared_ptr<const typename A::Goal>)> goal;
    std::function<CancelResponse(std::shared_ptr<ServerGoalHandle<A>>)> cancel;
    std::function<void(std::shared_ptr<ServerGoalHandle<A>>)> accepted;
};

}
