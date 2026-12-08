#pragma once
#include <dclcpp/goal_handle.hpp>
#include <dclcpp/private/runtime_bridge.hpp>

#include <atomic>
#include <mutex>
#include <optional>
#include <random>
#include <unordered_map>
#include <utility>
#include <vector>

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
        if (!client_state_) {
            return Result<Future<ClientGoalHandle<A>>>::failure(
                Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
        }
        return client_state_->send_goal(*this, goal_id, goal, std::move(feedback), timeout);
    }

private:
    using Traits = ActionTypeSupport<A>;
    using Handle = ClientGoalHandle<A>;
    using Wrapped = WrappedResult<A>;
    using CancelResp = typename Traits::CancelGoalResponse;
    using FeedbackCb = std::function<void(
        const dmw::GoalId&, std::shared_ptr<const typename A::Feedback>)>;

    struct PendingGoal {
        dmw::GoalId goal_id{};
        std::shared_ptr<api_private::FutureStateBase> future;
        api_private::ExecutorOpRegistration op_reg;
        api_private::AdmissionLeaseHandle lease;
        bool has_request_id{false};
        dmw::RequestId request_id{};
        bool registered_feedback{false};
    };

    struct PendingResult {
        dmw::GoalId goal_id{};
        std::shared_ptr<api_private::FutureStateBase> future;
        api_private::ExecutorOpRegistration op_reg;
        api_private::AdmissionLeaseHandle lease;
        bool has_request_id{false};
        dmw::RequestId request_id{};
    };

    struct PendingCancel {
        std::shared_ptr<api_private::FutureStateBase> future;
        api_private::ExecutorOpRegistration op_reg;
        api_private::AdmissionLeaseHandle lease;
        bool has_request_id{false};
        dmw::RequestId request_id{};
    };

    struct ClientState : std::enable_shared_from_this<ClientState> {
        static constexpr std::size_t kMaxEarlyResponses = 4096;
        static constexpr std::size_t kMaxGoalRecords = 4096;

        std::weak_ptr<ActionClient<A>> weak_ac;
        mutable std::mutex mutex;
        std::atomic<bool> closed_flag{false};
        bool closed{false};
        std::optional<Error> close_error;
        std::uint64_t next_op_id{1};

        std::size_t inflight_goal_sends{0};
        std::size_t inflight_result_sends{0};
        std::size_t inflight_cancel_sends{0};

        std::unordered_map<std::uint64_t, PendingGoal> pending_goals;
        std::unordered_map<dmw::RequestId, std::uint64_t, dmw::RequestIdHash> goal_op_by_rid;
        std::vector<std::pair<dmw::RequestId, typename Traits::SendGoalResponse>> early_goal_responses;

        std::unordered_map<std::uint64_t, PendingResult> pending_results;
        std::unordered_map<dmw::RequestId, std::uint64_t, dmw::RequestIdHash> result_op_by_rid;
        std::vector<std::pair<dmw::RequestId, typename Traits::GetResultResponse>> early_result_responses;

        std::unordered_map<std::uint64_t, PendingCancel> pending_cancels;
        std::unordered_map<dmw::RequestId, std::uint64_t, dmw::RequestIdHash> cancel_op_by_rid;
        std::vector<std::pair<dmw::RequestId, std::shared_ptr<CancelResp>>> early_cancel_responses;

        std::unordered_map<dmw::GoalId, FeedbackCb, dmw::GoalIdHash> feedback_cbs;
        std::unordered_map<dmw::GoalId, std::weak_ptr<typename Handle::State>, dmw::GoalIdHash> handles;

        static bool is_terminal_state(dmw::GoalState s) noexcept {
            return s == dmw::GoalState::Succeeded || s == dmw::GoalState::Canceled ||
                   s == dmw::GoalState::Aborted;
        }

        std::shared_ptr<Handle> build_goal_handle(
            const dmw::GoalId& gid, const typename Traits::SendGoalResponse& resp) {
            auto handle = std::shared_ptr<Handle>(new Handle());
            handle->state_ = std::make_shared<typename Handle::State>();
            handle->state_->goal_id = gid;
            handle->state_->accepted = Traits::goal_response_accepted(resp);
            handle->state_->status.store(
                handle->state_->accepted ? dmw::GoalState::Accepted : dmw::GoalState::Unknown,
                std::memory_order_release);
            if (handle->state_->accepted) {
                bool registered = false;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (!closed) {
                        handles[gid] = handle->state_;
                        registered = true;
                    }
                }
                if (registered) {
                    std::weak_ptr<ClientState> weak_st = this->weak_from_this();
                    handle->state_->get_result_fn =
                        [weak_st](const dmw::GoalId& id, WaitTimeout to) -> Result<Future<Wrapped>> {
                            auto st = weak_st.lock();
                            auto ac = st ? st->weak_ac.lock() : nullptr;
                            if (!st || !ac) {
                                return Result<Future<Wrapped>>::failure(
                                    Error(ErrorCode::ParentDestroyed, "ActionClient closed"));
                            }
                            return st->get_result(*ac, id, to);
                        };
                    handle->state_->cancel_goal_fn =
                        [weak_st](const dmw::GoalId& id, WaitTimeout to) -> Result<Future<CancelResp>> {
                            auto st = weak_st.lock();
                            auto ac = st ? st->weak_ac.lock() : nullptr;
                            if (!st || !ac) {
                                return Result<Future<CancelResp>>::failure(
                                    Error(ErrorCode::ParentDestroyed, "ActionClient closed"));
                            }
                            return st->cancel_goal(*ac, id, to);
                        };
                }
            } else {
                std::lock_guard<std::mutex> lock(mutex);
                feedback_cbs.erase(gid);
            }
            return handle;
        }

        void complete_goal_response(
            PendingGoal pg, const typename Traits::SendGoalResponse& resp) {
            pg.op_reg.unregister();
            pg.lease.release();
            auto handle = build_goal_handle(pg.goal_id, resp);
            api_private::FutureAccess::commit<Handle>(
                pg.future, Result<std::shared_ptr<const Handle>>::success(std::move(handle)));
        }

        void complete_result_response(
            PendingResult pr, const typename Traits::GetResultResponse& rresp) {
            pr.op_reg.unregister();
            pr.lease.release();
            auto wrapped = std::make_shared<Wrapped>();
            wrapped->goal_id = pr.goal_id;
            wrapped->state = Traits::result_response_state(rresp);
            wrapped->result = std::make_shared<const typename A::Result>(
                Traits::result_response_payload(rresp));
            if (wrapped->state != dmw::GoalState::Unknown) {
                std::lock_guard<std::mutex> lock(mutex);
                if (auto hit = handles.find(pr.goal_id); hit != handles.end()) {
                    if (auto hs = hit->second.lock()) {
                        hs->status.store(wrapped->state, std::memory_order_release);
                    }
                }
                if (is_terminal_state(wrapped->state)) {
                    feedback_cbs.erase(pr.goal_id);
                }
            }
            api_private::FutureAccess::commit<Wrapped>(
                pr.future, Result<std::shared_ptr<const Wrapped>>::success(std::move(wrapped)));
        }

        void complete_cancel_response(PendingCancel pc, std::shared_ptr<CancelResp> cresp) {
            pc.op_reg.unregister();
            pc.lease.release();
            api_private::FutureAccess::commit<CancelResp>(
                pc.future, Result<std::shared_ptr<const CancelResp>>::success(std::move(cresp)));
        }

        std::optional<PendingGoal> take_pending_goal(std::uint64_t op_id, bool clear_feedback) {
            std::lock_guard<std::mutex> lock(mutex);
            auto it = pending_goals.find(op_id);
            if (it == pending_goals.end()) return std::nullopt;
            PendingGoal pg = std::move(it->second);
            if (pg.has_request_id) goal_op_by_rid.erase(pg.request_id);
            if (clear_feedback && pg.registered_feedback) feedback_cbs.erase(pg.goal_id);
            pending_goals.erase(it);
            return pg;
        }

        std::optional<PendingResult> take_pending_result(std::uint64_t op_id) {
            std::lock_guard<std::mutex> lock(mutex);
            auto it = pending_results.find(op_id);
            if (it == pending_results.end()) return std::nullopt;
            PendingResult pr = std::move(it->second);
            if (pr.has_request_id) result_op_by_rid.erase(pr.request_id);
            pending_results.erase(it);
            return pr;
        }

        std::optional<PendingCancel> take_pending_cancel(std::uint64_t op_id) {
            std::lock_guard<std::mutex> lock(mutex);
            auto it = pending_cancels.find(op_id);
            if (it == pending_cancels.end()) return std::nullopt;
            PendingCancel pc = std::move(it->second);
            if (pc.has_request_id) cancel_op_by_rid.erase(pc.request_id);
            pending_cancels.erase(it);
            return pc;
        }

        Result<Future<Handle>> send_goal(
            const Entity& entity,
            const dmw::GoalId& goal_id,
            const typename A::Goal& goal,
            FeedbackCb feedback,
            WaitTimeout timeout) {
            auto measured_goal = MessageTypeSupport<typename A::Goal>::measure(goal);
            if (!measured_goal) {
                return Result<Future<Handle>>::failure(std::move(measured_goal.error()));
            }
            std::size_t pending_count = 0;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (closed) {
                    return Result<Future<Handle>>::failure(
                        close_error.value_or(Error(ErrorCode::ParentDestroyed, "ActionClient is closed")));
                }
                // Prune expired weak handle records before checking the per-ActionClient limit.
                for (auto it = handles.begin(); it != handles.end();) {
                    if (it->second.expired()) it = handles.erase(it);
                    else ++it;
                }
                if (handles.size() + pending_goals.size() >= kMaxGoalRecords) {
                    return Result<Future<Handle>>::failure(
                        Error(ErrorCode::ResourceExhausted, "ActionClient max_goal_records limit reached"));
                }
                pending_count = pending_goals.size() + pending_results.size();
            }
            auto lease = api_private::action_client_admit_op(
                entity, measured_goal.value(), false, pending_count);
            if (!lease) {
                return Result<Future<Handle>>::failure(std::move(lease.error()));
            }

            // Build request outside locks and without pinning native teardown so slow or
            // throwing providers cannot block close() or leak state.
            typename Traits::SendGoalRequest req{};
            Traits::fill_send_goal_request(goal_id, goal, req);

            auto guard = api_private::action_client_acquire_native(entity);
            if (!guard) {
                return Result<Future<Handle>>::failure(std::move(guard.error()));
            }

            auto [fut, base] = api_private::FutureAccess::create<Handle>();
            std::uint64_t op_id = 0;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (closed) {
                    return Result<Future<Handle>>::failure(
                        close_error.value_or(Error(ErrorCode::ParentDestroyed, "ActionClient is closed")));
                }
                op_id = next_op_id++;
            }

            std::weak_ptr<ClientState> weak_st = this->weak_from_this();
            auto op_reg = api_private::action_client_prepare_op(
                entity, base,
                [weak_st, op_id]() {
                    if (auto st = weak_st.lock()) {
                        auto pg = st->take_pending_goal(op_id, true);
                        if (pg) {
                            pg->op_reg.unregister();
                            pg->lease.release();
                        }
                    }
                },
                [weak_st, op_id](Error err) {
                    if (auto st = weak_st.lock()) {
                        auto pg = st->take_pending_goal(op_id, true);
                        if (pg) {
                            pg->op_reg.unregister();
                            pg->lease.release();
                            api_private::FutureAccess::commit<Handle>(
                                pg->future, Result<std::shared_ptr<const Handle>>::failure(std::move(err)));
                        }
                    }
                });
            if (!op_reg) {
                return Result<Future<Handle>>::failure(std::move(op_reg.error()));
            }

            if (timeout.kind() != WaitTimeout::Kind::Infinite) {
                op_reg.value().schedule_deadline(timeout, [weak_st, op_id]() {
                    if (auto st = weak_st.lock()) {
                        auto pg = st->take_pending_goal(op_id, true);
                        if (pg) {
                            pg->op_reg.unregister();
                            pg->lease.release();
                            api_private::FutureAccess::commit<Handle>(
                                pg->future, Result<std::shared_ptr<const Handle>>::failure(
                                                Error(ErrorCode::Timeout, "send_goal_async timed out")));
                        }
                    }
                });
            }

            const bool has_feedback = static_cast<bool>(feedback);
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (closed) {
                    const Error err = close_error.value_or(
                        Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
                    return Result<Future<Handle>>::failure(err);
                }
                if (has_feedback) {
                    feedback_cbs[goal_id] = std::move(feedback);
                }
                pending_goals.emplace(
                    op_id, PendingGoal{goal_id, base, std::move(op_reg.value()),
                                       std::move(lease.value()), false, {}, has_feedback});
                ++inflight_goal_sends;
            }

            auto rid = guard.value()->write_goal_request(&req);
            const std::size_t resp_backing =
                api_private::action_client_response_backing_bytes(entity, false);

            std::optional<PendingGoal> failed_pg;
            std::optional<PendingGoal> early_pg;
            std::optional<typename Traits::SendGoalResponse> early_resp;
            {
                std::lock_guard<std::mutex> lock(mutex);
                --inflight_goal_sends;
                auto it = pending_goals.find(op_id);
                if (!rid) {
                    if (it != pending_goals.end()) {
                        failed_pg.emplace(std::move(it->second));
                        if (failed_pg->registered_feedback) feedback_cbs.erase(goal_id);
                        pending_goals.erase(it);
                    }
                    if (inflight_goal_sends == 0) early_goal_responses.clear();
                } else {
                    if (it != pending_goals.end()) {
                        it->second.lease.shrink_bytes(resp_backing);
                        const dmw::RequestId req_id = rid.value();
                        for (auto eit = early_goal_responses.begin();
                             eit != early_goal_responses.end(); ++eit) {
                            if (eit->first == req_id) {
                                early_resp.emplace(std::move(eit->second));
                                early_goal_responses.erase(eit);
                                early_pg.emplace(std::move(it->second));
                                pending_goals.erase(it);
                                break;
                            }
                        }
                        if (!early_pg) {
                            it->second.has_request_id = true;
                            it->second.request_id = req_id;
                            goal_op_by_rid[req_id] = op_id;
                        }
                    }
                    if (inflight_goal_sends == 0) early_goal_responses.clear();
                }
            }

            // Release native guard before returning (or running deferred teardown if close raced).
            guard.value().release();

            if (!rid) {
                if (failed_pg) {
                    failed_pg->op_reg.unregister();
                    failed_pg->lease.release();
                }
                return Result<Future<Handle>>::failure(std::move(rid.error()));
            }
            if (early_pg && early_resp) {
                complete_goal_response(std::move(*early_pg), *early_resp);
            }
            api_private::entity_wake_executor(entity);
            return Result<Future<Handle>>::success(std::move(fut));
        }

        Result<Future<Wrapped>> get_result(
            const Entity& entity, const dmw::GoalId& gid, WaitTimeout timeout) {
            std::size_t pending_count = 0;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (closed) {
                    return Result<Future<Wrapped>>::failure(
                        close_error.value_or(Error(ErrorCode::ParentDestroyed, "ActionClient is closed")));
                }
                pending_count = pending_goals.size() + pending_results.size();
            }
            auto lease = api_private::action_client_admit_op(
                entity, sizeof(typename Traits::GetResultRequest), false, pending_count);
            if (!lease) {
                return Result<Future<Wrapped>>::failure(std::move(lease.error()));
            }

            typename Traits::GetResultRequest greq{};
            Traits::fill_get_result_request(gid, greq);

            auto guard = api_private::action_client_acquire_native(entity);
            if (!guard) {
                return Result<Future<Wrapped>>::failure(std::move(guard.error()));
            }

            auto [fut, base] = api_private::FutureAccess::create<Wrapped>();
            std::uint64_t op_id = 0;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (closed) {
                    return Result<Future<Wrapped>>::failure(
                        close_error.value_or(Error(ErrorCode::ParentDestroyed, "ActionClient is closed")));
                }
                op_id = next_op_id++;
            }

            std::weak_ptr<ClientState> weak_st = this->weak_from_this();
            auto op_reg = api_private::action_client_prepare_op(
                entity, base,
                [weak_st, op_id]() {
                    if (auto st = weak_st.lock()) {
                        auto pr = st->take_pending_result(op_id);
                        if (pr) {
                            pr->op_reg.unregister();
                            pr->lease.release();
                        }
                    }
                },
                [weak_st, op_id](Error err) {
                    if (auto st = weak_st.lock()) {
                        auto pr = st->take_pending_result(op_id);
                        if (pr) {
                            pr->op_reg.unregister();
                            pr->lease.release();
                            api_private::FutureAccess::commit<Wrapped>(
                                pr->future, Result<std::shared_ptr<const Wrapped>>::failure(std::move(err)));
                        }
                    }
                });
            if (!op_reg) {
                return Result<Future<Wrapped>>::failure(std::move(op_reg.error()));
            }

            if (timeout.kind() != WaitTimeout::Kind::Infinite) {
                op_reg.value().schedule_deadline(timeout, [weak_st, op_id]() {
                    if (auto st = weak_st.lock()) {
                        auto pr = st->take_pending_result(op_id);
                        if (pr) {
                            pr->op_reg.unregister();
                            pr->lease.release();
                            api_private::FutureAccess::commit<Wrapped>(
                                pr->future, Result<std::shared_ptr<const Wrapped>>::failure(
                                                Error(ErrorCode::Timeout, "get_result_async timed out")));
                        }
                    }
                });
            }

            {
                std::lock_guard<std::mutex> lock(mutex);
                if (closed) {
                    const Error err = close_error.value_or(
                        Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
                    return Result<Future<Wrapped>>::failure(err);
                }
                pending_results.emplace(
                    op_id, PendingResult{gid, base, std::move(op_reg.value()),
                                         std::move(lease.value()), false, {}});
                ++inflight_result_sends;
            }

            auto g_rid = guard.value()->write_result_request(&greq);
            const std::size_t resp_backing =
                api_private::action_client_response_backing_bytes(entity, false);

            std::optional<PendingResult> failed_pr;
            std::optional<PendingResult> early_pr;
            std::optional<typename Traits::GetResultResponse> early_resp;
            {
                std::lock_guard<std::mutex> lock(mutex);
                --inflight_result_sends;
                auto it = pending_results.find(op_id);
                if (!g_rid) {
                    if (it != pending_results.end()) {
                        failed_pr.emplace(std::move(it->second));
                        pending_results.erase(it);
                    }
                    if (inflight_result_sends == 0) early_result_responses.clear();
                } else {
                    if (it != pending_results.end()) {
                        it->second.lease.shrink_bytes(resp_backing);
                        const dmw::RequestId req_id = g_rid.value();
                        for (auto eit = early_result_responses.begin();
                             eit != early_result_responses.end(); ++eit) {
                            if (eit->first == req_id) {
                                early_resp.emplace(std::move(eit->second));
                                early_result_responses.erase(eit);
                                early_pr.emplace(std::move(it->second));
                                pending_results.erase(it);
                                break;
                            }
                        }
                        if (!early_pr) {
                            it->second.has_request_id = true;
                            it->second.request_id = req_id;
                            result_op_by_rid[req_id] = op_id;
                        }
                    }
                    if (inflight_result_sends == 0) early_result_responses.clear();
                }
            }

            guard.value().release();

            if (!g_rid) {
                if (failed_pr) {
                    failed_pr->op_reg.unregister();
                    failed_pr->lease.release();
                }
                return Result<Future<Wrapped>>::failure(std::move(g_rid.error()));
            }
            if (early_pr && early_resp) {
                complete_result_response(std::move(*early_pr), *early_resp);
            }
            api_private::entity_wake_executor(entity);
            return Result<Future<Wrapped>>::success(std::move(fut));
        }

        Result<Future<CancelResp>> cancel_goal(
            const Entity& entity, const dmw::GoalId& gid, WaitTimeout timeout) {
            auto lease = api_private::action_client_admit_op(
                entity, sizeof(typename Traits::CancelGoalRequest), true, 0);
            if (!lease) {
                return Result<Future<CancelResp>>::failure(std::move(lease.error()));
            }

            typename Traits::CancelGoalRequest creq{};
            Traits::fill_cancel_goal_request(gid, creq);

            auto guard = api_private::action_client_acquire_native(entity);
            if (!guard) {
                return Result<Future<CancelResp>>::failure(std::move(guard.error()));
            }

            auto [fut, base] = api_private::FutureAccess::create<CancelResp>();
            std::uint64_t op_id = 0;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (closed) {
                    return Result<Future<CancelResp>>::failure(
                        close_error.value_or(Error(ErrorCode::ParentDestroyed, "ActionClient is closed")));
                }
                op_id = next_op_id++;
            }

            std::weak_ptr<ClientState> weak_st = this->weak_from_this();
            auto op_reg = api_private::action_client_prepare_op(
                entity, base,
                [weak_st, op_id]() {
                    if (auto st = weak_st.lock()) {
                        auto pc = st->take_pending_cancel(op_id);
                        if (pc) {
                            pc->op_reg.unregister();
                            pc->lease.release();
                        }
                    }
                },
                [weak_st, op_id](Error err) {
                    if (auto st = weak_st.lock()) {
                        auto pc = st->take_pending_cancel(op_id);
                        if (pc) {
                            pc->op_reg.unregister();
                            pc->lease.release();
                            api_private::FutureAccess::commit<CancelResp>(
                                pc->future,
                                Result<std::shared_ptr<const CancelResp>>::failure(std::move(err)));
                        }
                    }
                });
            if (!op_reg) {
                return Result<Future<CancelResp>>::failure(std::move(op_reg.error()));
            }

            if (timeout.kind() != WaitTimeout::Kind::Infinite) {
                op_reg.value().schedule_deadline(timeout, [weak_st, op_id]() {
                    if (auto st = weak_st.lock()) {
                        auto pc = st->take_pending_cancel(op_id);
                        if (pc) {
                            pc->op_reg.unregister();
                            pc->lease.release();
                            api_private::FutureAccess::commit<CancelResp>(
                                pc->future, Result<std::shared_ptr<const CancelResp>>::failure(
                                                Error(ErrorCode::Timeout, "cancel_goal_async timed out")));
                        }
                    }
                });
            }

            {
                std::lock_guard<std::mutex> lock(mutex);
                if (closed) {
                    const Error err = close_error.value_or(
                        Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
                    return Result<Future<CancelResp>>::failure(err);
                }
                pending_cancels.emplace(
                    op_id, PendingCancel{base, std::move(op_reg.value()),
                                         std::move(lease.value()), false, {}});
                ++inflight_cancel_sends;
            }

            auto c_rid = guard.value()->write_cancel_request(&creq);
            const std::size_t resp_backing =
                api_private::action_client_response_backing_bytes(entity, true);

            std::optional<PendingCancel> failed_pc;
            std::optional<PendingCancel> early_pc;
            std::shared_ptr<CancelResp> early_resp;
            {
                std::lock_guard<std::mutex> lock(mutex);
                --inflight_cancel_sends;
                auto it = pending_cancels.find(op_id);
                if (!c_rid) {
                    if (it != pending_cancels.end()) {
                        failed_pc.emplace(std::move(it->second));
                        pending_cancels.erase(it);
                    }
                    if (inflight_cancel_sends == 0) early_cancel_responses.clear();
                } else {
                    if (it != pending_cancels.end()) {
                        it->second.lease.shrink_bytes(resp_backing);
                        const dmw::RequestId req_id = c_rid.value();
                        for (auto eit = early_cancel_responses.begin();
                             eit != early_cancel_responses.end(); ++eit) {
                            if (eit->first == req_id) {
                                early_resp = std::move(eit->second);
                                early_cancel_responses.erase(eit);
                                early_pc.emplace(std::move(it->second));
                                pending_cancels.erase(it);
                                break;
                            }
                        }
                        if (!early_pc) {
                            it->second.has_request_id = true;
                            it->second.request_id = req_id;
                            cancel_op_by_rid[req_id] = op_id;
                        }
                    }
                    if (inflight_cancel_sends == 0) early_cancel_responses.clear();
                }
            }

            guard.value().release();

            if (!c_rid) {
                if (failed_pc) {
                    failed_pc->op_reg.unregister();
                    failed_pc->lease.release();
                }
                return Result<Future<CancelResp>>::failure(std::move(c_rid.error()));
            }
            if (early_pc && early_resp) {
                complete_cancel_response(std::move(*early_pc), std::move(early_resp));
            }
            api_private::entity_wake_executor(entity);
            return Result<Future<CancelResp>>::success(std::move(fut));
        }

        void fail_all_pending(Error err) {
            std::unordered_map<std::uint64_t, PendingGoal> goals;
            std::unordered_map<std::uint64_t, PendingResult> results;
            std::unordered_map<std::uint64_t, PendingCancel> cancels;
            {
                std::lock_guard<std::mutex> lock(mutex);
                closed = true;
                closed_flag.store(true, std::memory_order_release);
                if (!close_error) close_error = err;
                goals.swap(pending_goals);
                results.swap(pending_results);
                cancels.swap(pending_cancels);
                goal_op_by_rid.clear();
                result_op_by_rid.clear();
                cancel_op_by_rid.clear();
                early_goal_responses.clear();
                early_result_responses.clear();
                early_cancel_responses.clear();
                feedback_cbs.clear();
                handles.clear();
            }
            for (auto& [_, pg] : goals) {
                pg.op_reg.unregister();
                pg.lease.release();
                api_private::FutureAccess::commit<Handle>(
                    pg.future, Result<std::shared_ptr<const Handle>>::failure(err));
            }
            for (auto& [_, pr] : results) {
                pr.op_reg.unregister();
                pr.lease.release();
                api_private::FutureAccess::commit<Wrapped>(
                    pr.future, Result<std::shared_ptr<const Wrapped>>::failure(err));
            }
            for (auto& [_, pc] : cancels) {
                pc.op_reg.unregister();
                pc.lease.release();
                api_private::FutureAccess::commit<CancelResp>(
                    pc.future, Result<std::shared_ptr<const CancelResp>>::failure(err));
            }
        }

        void dispatch(dmw::ActionClient& dmw_ac) {
            // 1. Drain goal responses
            for (int i = 0; i < 16 && !closed_flag.load(std::memory_order_acquire); ++i) {
                typename Traits::SendGoalResponse resp{};
                dmw::RequestId rid{};
                auto r = dmw_ac.read_goal_response(&resp, rid);
                if (!r || !r.value()) break;
                std::optional<PendingGoal> pg;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (closed) break;
                    auto rit = goal_op_by_rid.find(rid);
                    if (rit != goal_op_by_rid.end()) {
                        const std::uint64_t op_id = rit->second;
                        goal_op_by_rid.erase(rit);
                        auto pit = pending_goals.find(op_id);
                        if (pit != pending_goals.end()) {
                            pg.emplace(std::move(pit->second));
                            pending_goals.erase(pit);
                        }
                    } else if (inflight_goal_sends > 0 &&
                               early_goal_responses.size() < kMaxEarlyResponses) {
                        early_goal_responses.emplace_back(rid, std::move(resp));
                    }
                }
                if (pg) {
                    complete_goal_response(std::move(*pg), resp);
                }
            }
            // 2. Drain result responses
            for (int i = 0; i < 16 && !closed_flag.load(std::memory_order_acquire); ++i) {
                typename Traits::GetResultResponse rresp{};
                dmw::RequestId rid{};
                auto r = dmw_ac.read_result_response(&rresp, rid);
                if (!r || !r.value()) break;
                std::optional<PendingResult> pr;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (closed) break;
                    auto rit = result_op_by_rid.find(rid);
                    if (rit != result_op_by_rid.end()) {
                        const std::uint64_t op_id = rit->second;
                        result_op_by_rid.erase(rit);
                        auto pit = pending_results.find(op_id);
                        if (pit != pending_results.end()) {
                            pr.emplace(std::move(pit->second));
                            pending_results.erase(pit);
                        }
                    } else if (inflight_result_sends > 0 &&
                               early_result_responses.size() < kMaxEarlyResponses) {
                        early_result_responses.emplace_back(rid, std::move(rresp));
                    }
                }
                if (pr) {
                    complete_result_response(std::move(*pr), rresp);
                }
            }
            // 3. Drain cancel responses
            for (int i = 0; i < 16 && !closed_flag.load(std::memory_order_acquire); ++i) {
                auto cresp = std::make_shared<CancelResp>();
                dmw::RequestId rid{};
                auto r = dmw_ac.read_cancel_response(cresp.get(), rid);
                if (!r || !r.value()) break;
                std::optional<PendingCancel> pc;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (closed) break;
                    auto rit = cancel_op_by_rid.find(rid);
                    if (rit != cancel_op_by_rid.end()) {
                        const std::uint64_t op_id = rit->second;
                        cancel_op_by_rid.erase(rit);
                        auto pit = pending_cancels.find(op_id);
                        if (pit != pending_cancels.end()) {
                            pc.emplace(std::move(pit->second));
                            pending_cancels.erase(pit);
                        }
                    } else if (inflight_cancel_sends > 0 &&
                               early_cancel_responses.size() < kMaxEarlyResponses) {
                        early_cancel_responses.emplace_back(rid, std::move(cresp));
                    }
                }
                if (pc) {
                    complete_cancel_response(std::move(*pc), std::move(cresp));
                }
            }
            // 4. Drain feedback messages
            for (int i = 0; i < 32 && !closed_flag.load(std::memory_order_acquire); ++i) {
                typename Traits::FeedbackMessage fmsg{};
                dmw::MessageInfo minfo{};
                auto r = dmw_ac.read_feedback(&fmsg, minfo);
                if (!r || !r.value()) break;
                const auto gid = Traits::feedback_goal_id(fmsg);
                FeedbackCb fcb;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (closed) break;
                    auto it = feedback_cbs.find(gid);
                    if (it != feedback_cbs.end()) fcb = it->second;
                }
                if (fcb) {
                    auto fb = std::make_shared<const typename A::Feedback>(
                        Traits::feedback_payload(fmsg));
                    try {
                        fcb(gid, std::move(fb));
                    } catch (...) {
                    }
                }
            }
            // 5. Drain status messages
            for (int i = 0; i < 8 && !closed_flag.load(std::memory_order_acquire); ++i) {
                typename Traits::StatusMessage smsg{};
                dmw::MessageInfo minfo{};
                auto r = dmw_ac.read_status(&smsg, minfo);
                if (!r || !r.value()) break;
                Traits::for_each_status(smsg, [&](const dmw::GoalId& gid, dmw::GoalState gs) {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (closed) return;
                    if (auto hit = handles.find(gid); hit != handles.end()) {
                        if (auto hs = hit->second.lock()) {
                            hs->status.store(gs, std::memory_order_release);
                        }
                    }
                    if (is_terminal_state(gs)) {
                        feedback_cbs.erase(gid);
                    }
                });
            }
        }
    };

    ActionClient() = default;
    std::shared_ptr<ClientState> client_state_;
    friend class Node;
};

}
