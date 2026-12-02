#pragma once
#include <dclcpp/goal_handle.hpp>
#include <dclcpp/private/runtime_bridge.hpp>

#include <unordered_map>
#include <mutex>
#include <random>

namespace dclcpp {

template<class A> class ActionClient : public Entity {
public:
    Result<bool> wait_for_server(WaitTimeout timeout = WaitTimeout::infinite()) const {
        return api_private::action_client_wait_for_server(*this, timeout);
    }

    Result<Future<ClientGoalHandle<A>>> send_goal_async(
        const typename A::Goal& goal,
        std::function<void(const dmw::GoalId&, std::shared_ptr<const typename A::Feedback>)> feedback = {},
        WaitTimeout timeout = WaitTimeout::infinite()) {
        dmw::GoalId gid{};
        std::random_device rd;
        std::mt19937_64 gen(rd());
        std::uniform_int_distribution<std::uint64_t> dist;
        const std::uint64_t a = dist(gen);
        const std::uint64_t b = dist(gen);
        for (int i = 0; i < 8; ++i) gid.data[i] = static_cast<std::uint8_t>((a >> (8 * i)) & 0xFFU);
        for (int i = 0; i < 8; ++i) gid.data[8 + i] = static_cast<std::uint8_t>((b >> (8 * i)) & 0xFFU);
        gid.data[6] = static_cast<std::uint8_t>((gid.data[6] & 0x0FU) | 0x40U);
        gid.data[8] = static_cast<std::uint8_t>((gid.data[8] & 0x3FU) | 0x80U);
        return send_goal_async(gid, goal, std::move(feedback), timeout);
    }

    Result<Future<ClientGoalHandle<A>>> send_goal_async(
        const dmw::GoalId& goal_id,
        const typename A::Goal& goal,
        std::function<void(const dmw::GoalId&, std::shared_ptr<const typename A::Feedback>)> feedback = {},
        WaitTimeout timeout = WaitTimeout::infinite()) {
        using Handle = ClientGoalHandle<A>;
        auto* ac = api_private::action_client_dmw(*this);
        if (!ac || !client_state_) {
            return Result<Future<Handle>>::failure(
                Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
        }
        auto [fut, base] = api_private::FutureAccess::create<Handle>();
        auto prep = api_private::entity_prepare_async_future(*this, base);
        if (!prep) return Result<Future<Handle>>::failure(std::move(prep.error()));

        typename ActionTypeSupport<A>::SendGoalRequest req{};
        ActionTypeSupport<A>::fill_send_goal_request(goal_id, goal, req);

        if (feedback) {
            std::lock_guard<std::mutex> lock(client_state_->mutex);
            client_state_->feedback_cbs[goal_id] = std::move(feedback);
        }

        auto rid = ac->write_goal_request(&req);
        if (!rid) {
            std::lock_guard<std::mutex> lock(client_state_->mutex);
            client_state_->feedback_cbs.erase(goal_id);
            return Result<Future<Handle>>::failure(std::move(rid.error()));
        }
        {
            std::lock_guard<std::mutex> lock(client_state_->mutex);
            client_state_->pending_goals[rid.value()] = {goal_id, base};
        }
        if (timeout.kind() != WaitTimeout::Kind::Infinite) {
            auto weak_st = std::weak_ptr<ClientState>(client_state_);
            const auto req_id = rid.value();
            (void)api_private::entity_schedule_deadline(*this, timeout, [weak_st, req_id, base]() {
                if (auto st = weak_st.lock()) {
                    std::lock_guard<std::mutex> lock(st->mutex);
                    st->pending_goals.erase(req_id);
                }
                api_private::FutureAccess::commit<Handle>(
                    base, Result<std::shared_ptr<const Handle>>::failure(
                              Error(ErrorCode::Timeout, "send_goal_async timed out")));
            });
        }
        api_private::entity_wake_executor(*this);
        return Result<Future<Handle>>::success(std::move(fut));
    }

private:
    struct PendingGoal {
        dmw::GoalId goal_id{};
        std::shared_ptr<api_private::FutureStateBase> future;
    };
    struct PendingResult {
        dmw::GoalId goal_id{};
        std::shared_ptr<api_private::FutureStateBase> future;
    };
    struct ClientState {
        std::mutex mutex;
        std::unordered_map<dmw::RequestId, PendingGoal, dmw::RequestIdHash> pending_goals;
        std::unordered_map<dmw::RequestId, PendingResult, dmw::RequestIdHash> pending_results;
        std::unordered_map<dmw::RequestId, std::shared_ptr<api_private::FutureStateBase>, dmw::RequestIdHash> pending_cancels;
        std::unordered_map<dmw::GoalId, std::function<void(
            const dmw::GoalId&, std::shared_ptr<const typename A::Feedback>)>, dmw::GoalIdHash> feedback_cbs;
        std::unordered_map<dmw::GoalId, std::weak_ptr<typename ClientGoalHandle<A>::State>, dmw::GoalIdHash> handles;
    };

    ActionClient() = default;
    std::shared_ptr<ClientState> client_state_;
    friend class Node;
};

}
