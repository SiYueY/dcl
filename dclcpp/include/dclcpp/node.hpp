#pragma once
#include <dclcpp/visibility_control.hpp>
#include <dclcpp/publisher.hpp>
#include <dclcpp/subscription.hpp>
#include <dclcpp/client.hpp>
#include <dclcpp/service.hpp>
#include <dclcpp/clock.hpp>
#include <dclcpp/timer.hpp>
#include <dclcpp/event.hpp>
#include <dclcpp/parameter.hpp>
#include <dclcpp/action_client.hpp>
#include <dclcpp/action_server.hpp>
#include <dclcpp/generic.hpp>
#include <dclcpp/options.hpp>
#include <dclcpp/graph.hpp>
#include <dclcpp/type_support.hpp>
#include <dclcpp/logger.hpp>
#include <dclcpp/private/callback.hpp>
#include <dclcpp/private/runtime_bridge.hpp>

#include <chrono>
#include <unordered_map>
#include <mutex>
#include <type_traits>

namespace dclcpp {
using TimerCallback = std::function<void(const dmw::TimerInfo&)>;
using JumpCallback = std::function<void(const dmw::TimeJumpInfo&)>;
using GraphCallback = std::function<void(const dmw::GraphChangeInfo&)>;

class DCLCPP_PUBLIC Node : public Entity {
public:
    std::string_view name() const noexcept;
    std::string_view node_namespace() const noexcept;
    std::string_view fully_qualified_name() const noexcept;

    template<class M>
    Result<std::shared_ptr<Publisher<M>>> create_publisher(
        std::string_view topic, const Qos& qos = Qos::ros2_default()) {
        auto mt = MessageTypeSupport<M>::type();
        if (!mt) {
            return Result<std::shared_ptr<Publisher<M>>>::failure(std::move(mt.error()));
        }
        auto backing = api_private::node_create_publisher_backing(*this, mt.value(), topic, qos);
        if (!backing) {
            return Result<std::shared_ptr<Publisher<M>>>::failure(std::move(backing.error()));
        }
        auto pub = std::shared_ptr<Publisher<M>>(new Publisher<M>());
        api_private::attach_entity_backing(*pub, std::move(backing.value()));
        return Result<std::shared_ptr<Publisher<M>>>::success(std::move(pub));
    }

    template<class M> Result<std::shared_ptr<Publisher<M>>> create_publisher(
        std::string_view topic, std::size_t depth) {
        auto qos = Qos::keep_last(depth);
        if (!qos) return Result<std::shared_ptr<Publisher<M>>>::failure(qos.error());
        return create_publisher<M>(topic, qos.value());
    }

    template<class M, class Callback>
    Result<std::shared_ptr<Subscription<M>>> create_subscription(
        std::string_view topic, const Qos& qos, Callback&& callback) {
        return create_subscription_impl<M>(
            topic, qos, api_private::subscription_callback<M>(std::forward<Callback>(callback)));
    }

    template<class M, class Callback>
    Result<std::shared_ptr<Subscription<M>>> create_subscription(
        std::string_view topic, std::size_t depth, Callback&& callback) {
        auto qos = Qos::keep_last(depth);
        if (!qos) return Result<std::shared_ptr<Subscription<M>>>::failure(qos.error());
        return create_subscription<M>(topic, qos.value(), std::forward<Callback>(callback));
    }

    template<class M, class Callback>
    Result<std::shared_ptr<Subscription<M>>> create_subscription(
        std::string_view topic, Callback&& callback) {
        return create_subscription<M>(
            topic, Qos::ros2_default(), std::forward<Callback>(callback));
    }

    template<class S> Result<std::shared_ptr<Client<S>>> create_client(
        std::string_view service_name, const Qos& qos = Qos::ros2_services_default()) {
        using Resp = typename S::Response;
        auto st = ServiceTypeSupport<S>::type();
        if (!st) {
            return Result<std::shared_ptr<Client<S>>>::failure(std::move(st.error()));
        }
        auto backing = api_private::node_create_client_backing(
            *this, st.value(), service_name, qos,
            [](dmw::Client& dmw_cli, dmw::RequestId& rid,
               std::shared_ptr<const void>& out) -> Result<bool> {
                auto scratch = std::make_shared<Resp>();
                auto r = dmw_cli.read_response(scratch.get(), rid);
                if (!r || !r.value()) return r;
                out = std::move(scratch);
                return Result<bool>::success(true);
            });
        if (!backing) {
            return Result<std::shared_ptr<Client<S>>>::failure(std::move(backing.error()));
        }
        auto cli = std::shared_ptr<Client<S>>(new Client<S>());
        api_private::attach_entity_backing(*cli, std::move(backing.value()));
        return Result<std::shared_ptr<Client<S>>>::success(std::move(cli));
    }

    template<class S, class Callback> Result<std::shared_ptr<Service<S>>> create_service(
        std::string_view name, Callback&& callback,
        const Qos& qos = Qos::ros2_services_default(),
        const dmw::ServerOptions& options = {}) {
        return create_service_impl<S>(
            name, api_private::service_callback<S>(std::forward<Callback>(callback)), qos, options);
    }

    Result<Parameter> declare_parameter(
        const Parameter&, const ParameterDescriptor& = {}, bool ignore_override = false);

    template<class T> Result<Parameter> declare_parameter(
        std::string_view name, T&& value,
        const ParameterDescriptor& descriptor = {}, bool ignore_override = false) {
        using D = std::decay_t<T>;
        dmw::ParameterValue pv;
        if constexpr (std::is_same_v<D, bool>) {
            pv = dmw::ParameterValue::make_bool(value);
        } else if constexpr (std::is_integral_v<D>) {
            pv = dmw::ParameterValue::make_integer(static_cast<std::int64_t>(value));
        } else if constexpr (std::is_floating_point_v<D>) {
            pv = dmw::ParameterValue::make_double(static_cast<double>(value));
        } else if constexpr (std::is_convertible_v<D, std::string>) {
            pv = dmw::ParameterValue::make_string(std::string(std::forward<T>(value)));
        } else if constexpr (std::is_same_v<D, std::vector<bool>>) {
            pv = dmw::ParameterValue::make_bool_array(std::forward<T>(value));
        } else if constexpr (std::is_same_v<D, std::vector<std::int64_t>>) {
            pv = dmw::ParameterValue::make_integer_array(std::forward<T>(value));
        } else if constexpr (std::is_same_v<D, std::vector<double>>) {
            pv = dmw::ParameterValue::make_double_array(std::forward<T>(value));
        } else if constexpr (std::is_same_v<D, std::vector<std::string>>) {
            pv = dmw::ParameterValue::make_string_array(std::forward<T>(value));
        } else if constexpr (std::is_same_v<D, std::vector<std::uint8_t>>) {
            pv = dmw::ParameterValue::make_byte_array(std::forward<T>(value));
        } else {
            static_assert(api_private::dependent_false<D>, "Unsupported parameter value type");
        }
        return declare_parameter(Parameter{std::string(name), std::move(pv)}, descriptor, ignore_override);
    }

    template<class T> Result<T> get_parameter(std::string_view name) const {
        auto p = get_parameter(name);
        if (!p) return Result<T>::failure(std::move(p.error()));
        const auto& v = p.value().value;
        if constexpr (std::is_same_v<T, bool>) {
            if (v.type() != dmw::ParameterType::Bool) {
                return Result<T>::failure(Error(ErrorCode::TypeMismatch, "Parameter is not bool"));
            }
            return Result<T>::success(v.as_bool());
        } else if constexpr (std::is_integral_v<T>) {
            if (v.type() != dmw::ParameterType::Integer) {
                return Result<T>::failure(Error(ErrorCode::TypeMismatch, "Parameter is not integer"));
            }
            return Result<T>::success(static_cast<T>(v.as_integer()));
        } else if constexpr (std::is_floating_point_v<T>) {
            if (v.type() != dmw::ParameterType::Double) {
                return Result<T>::failure(Error(ErrorCode::TypeMismatch, "Parameter is not double"));
            }
            return Result<T>::success(static_cast<T>(v.as_double()));
        } else if constexpr (std::is_same_v<T, std::string>) {
            if (v.type() != dmw::ParameterType::String) {
                return Result<T>::failure(Error(ErrorCode::TypeMismatch, "Parameter is not string"));
            }
            return Result<T>::success(v.as_string());
        } else if constexpr (std::is_same_v<T, std::vector<bool>>) {
            if (v.type() != dmw::ParameterType::BoolArray) {
                return Result<T>::failure(Error(ErrorCode::TypeMismatch, "Parameter is not bool array"));
            }
            return Result<T>::success(v.as_bool_array());
        } else if constexpr (std::is_same_v<T, std::vector<std::int64_t>>) {
            if (v.type() != dmw::ParameterType::IntegerArray) {
                return Result<T>::failure(Error(ErrorCode::TypeMismatch, "Parameter is not int array"));
            }
            return Result<T>::success(v.as_integer_array());
        } else if constexpr (std::is_same_v<T, std::vector<double>>) {
            if (v.type() != dmw::ParameterType::DoubleArray) {
                return Result<T>::failure(Error(ErrorCode::TypeMismatch, "Parameter is not double array"));
            }
            return Result<T>::success(v.as_double_array());
        } else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
            if (v.type() != dmw::ParameterType::StringArray) {
                return Result<T>::failure(Error(ErrorCode::TypeMismatch, "Parameter is not string array"));
            }
            return Result<T>::success(v.as_string_array());
        } else if constexpr (std::is_same_v<T, std::vector<std::uint8_t>>) {
            if (v.type() != dmw::ParameterType::ByteArray) {
                return Result<T>::failure(Error(ErrorCode::TypeMismatch, "Parameter is not byte array"));
            }
            return Result<T>::success(v.as_byte_array());
        } else {
            static_assert(api_private::dependent_false<T>, "Unsupported parameter target type");
        }
    }

    Result<void> undeclare_parameter(std::string_view);
    Result<Parameter> get_parameter(std::string_view) const;
    Result<std::vector<Parameter>> get_parameters(const std::vector<std::string>&) const;
    Result<std::vector<ParameterDescriptor>> describe_parameters(const std::vector<std::string>&) const;
    Result<dmw::ParameterListResult> list_parameters(
        const std::vector<std::string>& prefixes, std::uint64_t depth = 0) const;
    Result<std::vector<SetParameterResult>> set_parameters(const std::vector<Parameter>&);
    Result<SetParameterResult> set_parameters_atomically(const std::vector<Parameter>&);
    Result<std::shared_ptr<ParameterCallbackHandle>> add_on_set_parameters_callback(ParameterCallback);
    Result<std::shared_ptr<ParameterCallbackHandle>> add_post_set_parameters_callback(ParameterEventCallback);

    template<class A> Result<std::shared_ptr<ActionClient<A>>> create_action_client(
        std::string_view action_name, const dmw::ActionClientOptions& options = {}) {
        using Traits = ActionTypeSupport<A>;
        using Handle = ClientGoalHandle<A>;
        using Wrapped = WrappedResult<A>;
        using CancelResp = typename Traits::CancelGoalResponse;

        auto at = Traits::type();
        if (!at) return Result<std::shared_ptr<ActionClient<A>>>::failure(std::move(at.error()));

        auto ac_facade = std::shared_ptr<ActionClient<A>>(new ActionClient<A>());
        auto st = std::make_shared<typename ActionClient<A>::ClientState>();
        ac_facade->client_state_ = st;
        std::weak_ptr<ActionClient<A>> weak_ac = ac_facade;

        auto backing = api_private::node_create_action_client_backing(
            *this, at.value(), action_name, options,
            [st, weak_ac](dmw::ActionClient& dmw_ac) {
                // 1. Drain goal responses
                for (int i = 0; i < 16; ++i) {
                    typename Traits::SendGoalResponse resp{};
                    dmw::RequestId rid{};
                    auto r = dmw_ac.read_goal_response(&resp, rid);
                    if (!r || !r.value()) break;
                    typename ActionClient<A>::PendingGoal pg{};
                    bool found = false;
                    {
                        std::lock_guard<std::mutex> lock(st->mutex);
                        auto it = st->pending_goals.find(rid);
                        if (it != st->pending_goals.end()) {
                            pg = std::move(it->second);
                            st->pending_goals.erase(it);
                            found = true;
                        }
                    }
                    if (!found) continue;
                    auto handle = std::shared_ptr<Handle>(new Handle());
                    handle->state_ = std::make_shared<typename Handle::State>();
                    handle->state_->goal_id = pg.goal_id;
                    handle->state_->accepted = Traits::goal_response_accepted(resp);
                    handle->state_->status.store(
                        handle->state_->accepted ? dmw::GoalState::Accepted : dmw::GoalState::Unknown,
                        std::memory_order_release);
                    if (handle->state_->accepted) {
                        {
                            std::lock_guard<std::mutex> lock(st->mutex);
                            st->handles[pg.goal_id] = handle->state_;
                        }
                        handle->state_->get_result_fn = [weak_ac, st](
                            const dmw::GoalId& gid, WaitTimeout to) -> Result<Future<Wrapped>> {
                            auto ac_ptr = weak_ac.lock();
                            auto* raw = ac_ptr ? api_private::action_client_dmw(*ac_ptr) : nullptr;
                            if (!raw) {
                                return Result<Future<Wrapped>>::failure(
                                    Error(ErrorCode::ParentDestroyed, "ActionClient closed"));
                            }
                            auto [fut, base] = api_private::FutureAccess::create<Wrapped>();
                            auto prep = api_private::entity_prepare_async_future(*ac_ptr, base);
                            if (!prep) return Result<Future<Wrapped>>::failure(std::move(prep.error()));
                            typename Traits::GetResultRequest greq{};
                            Traits::fill_get_result_request(gid, greq);
                            auto g_rid = raw->write_result_request(&greq);
                            if (!g_rid) return Result<Future<Wrapped>>::failure(std::move(g_rid.error()));
                            {
                                std::lock_guard<std::mutex> lock(st->mutex);
                                st->pending_results[g_rid.value()] = {gid, base};
                            }
                            if (to.kind() != WaitTimeout::Kind::Infinite) {
                                const auto rq = g_rid.value();
                                (void)api_private::entity_schedule_deadline(*ac_ptr, to, [st, rq, base]() {
                                    {
                                        std::lock_guard<std::mutex> lock(st->mutex);
                                        st->pending_results.erase(rq);
                                    }
                                    api_private::FutureAccess::commit<Wrapped>(
                                        base, Result<std::shared_ptr<const Wrapped>>::failure(
                                                  Error(ErrorCode::Timeout, "get_result_async timed out")));
                                });
                            }
                            api_private::entity_wake_executor(*ac_ptr);
                            return Result<Future<Wrapped>>::success(std::move(fut));
                        };
                        handle->state_->cancel_goal_fn = [weak_ac, st](
                            const dmw::GoalId& gid, WaitTimeout to) -> Result<Future<CancelResp>> {
                            auto ac_ptr = weak_ac.lock();
                            auto* raw = ac_ptr ? api_private::action_client_dmw(*ac_ptr) : nullptr;
                            if (!raw) {
                                return Result<Future<CancelResp>>::failure(
                                    Error(ErrorCode::ParentDestroyed, "ActionClient closed"));
                            }
                            auto [fut, base] = api_private::FutureAccess::create<CancelResp>();
                            auto prep = api_private::entity_prepare_async_future(*ac_ptr, base);
                            if (!prep) return Result<Future<CancelResp>>::failure(std::move(prep.error()));
                            typename Traits::CancelGoalRequest creq{};
                            Traits::fill_cancel_goal_request(gid, creq);
                            auto c_rid = raw->write_cancel_request(&creq);
                            if (!c_rid) return Result<Future<CancelResp>>::failure(std::move(c_rid.error()));
                            {
                                std::lock_guard<std::mutex> lock(st->mutex);
                                st->pending_cancels[c_rid.value()] = base;
                            }
                            if (to.kind() != WaitTimeout::Kind::Infinite) {
                                const auto rq = c_rid.value();
                                (void)api_private::entity_schedule_deadline(*ac_ptr, to, [st, rq, base]() {
                                    {
                                        std::lock_guard<std::mutex> lock(st->mutex);
                                        st->pending_cancels.erase(rq);
                                    }
                                    api_private::FutureAccess::commit<CancelResp>(
                                        base, Result<std::shared_ptr<const CancelResp>>::failure(
                                                  Error(ErrorCode::Timeout, "cancel_goal_async timed out")));
                                });
                            }
                            api_private::entity_wake_executor(*ac_ptr);
                            return Result<Future<CancelResp>>::success(std::move(fut));
                        };
                    }
                    api_private::FutureAccess::commit<Handle>(
                        pg.future, Result<std::shared_ptr<const Handle>>::success(std::move(handle)));
                }
                // 2. Drain result responses
                for (int i = 0; i < 16; ++i) {
                    typename Traits::GetResultResponse rresp{};
                    dmw::RequestId rid{};
                    auto r = dmw_ac.read_result_response(&rresp, rid);
                    if (!r || !r.value()) break;
                    typename ActionClient<A>::PendingResult pr{};
                    bool found = false;
                    {
                        std::lock_guard<std::mutex> lock(st->mutex);
                        auto it = st->pending_results.find(rid);
                        if (it != st->pending_results.end()) {
                            pr = std::move(it->second);
                            st->pending_results.erase(it);
                            found = true;
                        }
                    }
                    if (!found) continue;
                    auto wrapped = std::make_shared<Wrapped>();
                    wrapped->goal_id = pr.goal_id;
                    wrapped->state = Traits::result_response_state(rresp);
                    wrapped->result = std::make_shared<const typename A::Result>(
                        Traits::result_response_payload(rresp));
                    if (wrapped->state != dmw::GoalState::Unknown) {
                        std::lock_guard<std::mutex> lock(st->mutex);
                        if (auto hit = st->handles.find(pr.goal_id); hit != st->handles.end()) {
                            if (auto hs = hit->second.lock()) {
                                hs->status.store(wrapped->state, std::memory_order_release);
                            }
                        }
                    }
                    api_private::FutureAccess::commit<Wrapped>(
                        pr.future, Result<std::shared_ptr<const Wrapped>>::success(std::move(wrapped)));
                }
                // 3. Drain cancel responses
                for (int i = 0; i < 16; ++i) {
                    auto cresp = std::make_shared<CancelResp>();
                    dmw::RequestId rid{};
                    auto r = dmw_ac.read_cancel_response(cresp.get(), rid);
                    if (!r || !r.value()) break;
                    std::shared_ptr<api_private::FutureStateBase> base;
                    {
                        std::lock_guard<std::mutex> lock(st->mutex);
                        auto it = st->pending_cancels.find(rid);
                        if (it != st->pending_cancels.end()) {
                            base = std::move(it->second);
                            st->pending_cancels.erase(it);
                        }
                    }
                    if (base) {
                        api_private::FutureAccess::commit<CancelResp>(
                            base, Result<std::shared_ptr<const CancelResp>>::success(std::move(cresp)));
                    }
                }
                // 4. Drain feedback messages
                for (int i = 0; i < 32; ++i) {
                    typename Traits::FeedbackMessage fmsg{};
                    dmw::MessageInfo minfo{};
                    auto r = dmw_ac.read_feedback(&fmsg, minfo);
                    if (!r || !r.value()) break;
                    const auto gid = Traits::feedback_goal_id(fmsg);
                    std::function<void(const dmw::GoalId&, std::shared_ptr<const typename A::Feedback>)> fcb;
                    {
                        std::lock_guard<std::mutex> lock(st->mutex);
                        auto it = st->feedback_cbs.find(gid);
                        if (it != st->feedback_cbs.end()) fcb = it->second;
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
                for (int i = 0; i < 8; ++i) {
                    typename Traits::StatusMessage smsg{};
                    dmw::MessageInfo minfo{};
                    auto r = dmw_ac.read_status(&smsg, minfo);
                    if (!r || !r.value()) break;
                    Traits::for_each_status(smsg, [&](const dmw::GoalId& gid, dmw::GoalState gs) {
                        std::lock_guard<std::mutex> lock(st->mutex);
                        if (auto hit = st->handles.find(gid); hit != st->handles.end()) {
                            if (auto hs = hit->second.lock()) {
                                hs->status.store(gs, std::memory_order_release);
                            }
                        }
                    });
                }
            });
        if (!backing) {
            return Result<std::shared_ptr<ActionClient<A>>>::failure(std::move(backing.error()));
        }
        api_private::attach_entity_backing(*ac_facade, std::move(backing.value()));
        return Result<std::shared_ptr<ActionClient<A>>>::success(std::move(ac_facade));
    }

    template<class A> Result<std::shared_ptr<ActionServer<A>>> create_action_server(
        std::string_view action_name, ActionServerCallbacks<A> callbacks,
        const dmw::ActionServerOptions& options = {}) {
        using Traits = ActionTypeSupport<A>;
        using Handle = ServerGoalHandle<A>;

        if (!callbacks.goal || !callbacks.cancel || !callbacks.accepted) {
            return Result<std::shared_ptr<ActionServer<A>>>::failure(Error(
                ErrorCode::InvalidArgument,
                "ActionServerCallbacks goal, cancel, and accepted must all be provided"));
        }
        auto at = Traits::type();
        if (!at) return Result<std::shared_ptr<ActionServer<A>>>::failure(std::move(at.error()));

        auto as_facade = std::shared_ptr<ActionServer<A>>(new ActionServer<A>());
        std::weak_ptr<ActionServer<A>> weak_as = as_facade;

        struct ServerState {
            std::mutex mutex;
            ActionServerCallbacks<A> cbs;
            std::unordered_map<dmw::GoalId, std::shared_ptr<Handle>, dmw::GoalIdHash> active_handles;
            std::unordered_map<
                dmw::GoalId,
                std::pair<dmw::GoalState, std::shared_ptr<const typename A::Result>>,
                dmw::GoalIdHash>
                terminal_results;
        };
        auto st = std::make_shared<ServerState>();
        st->cbs = std::move(callbacks);

        auto publish_status_fn = [](dmw::ActionServer& srv) {
            auto snap = srv.status_snapshot();
            if (!snap) return;
            typename Traits::StatusMessage smsg{};
            Traits::fill_status_message(snap.value(), smsg);
            (void)srv.write_status(&smsg);
        };

        auto finish_goal_fn = [st, publish_status_fn](
            dmw::ActionServer& srv, const dmw::GoalId& gid, dmw::GoalEvent ev,
            const typename A::Result& res) -> Result<void> {
            auto cur_state = srv.goal_state(gid);
            if (!cur_state) return Result<void>::failure(cur_state.error());
            if (cur_state.value() == dmw::GoalState::Accepted && ev == dmw::GoalEvent::Abort) {
                (void)srv.update_goal_state(gid, dmw::GoalEvent::Execute);
            }
            auto trans = srv.update_goal_state(gid, ev);
            if (!trans) return Result<void>::failure(trans.error());
            const dmw::GoalState final_state = trans.value().current;
            auto stored = std::make_shared<const typename A::Result>(res);
            {
                std::lock_guard<std::mutex> lock(st->mutex);
                st->terminal_results[gid] = {final_state, stored};
                if (auto it = st->active_handles.find(gid); it != st->active_handles.end()) {
                    if (it->second && it->second->state_) {
                        it->second->state_->terminal.store(true, std::memory_order_release);
                    }
                    st->active_handles.erase(it);
                }
            }
            publish_status_fn(srv);
            auto pending = srv.take_pending_result_requests(gid);
            if (pending) {
                typename Traits::GetResultResponse rresp{};
                Traits::fill_get_result_response(final_state, *stored, rresp);
                for (const auto& rid : pending.value()) {
                    (void)srv.write_result_response(rid, &rresp);
                }
            }
            return Result<void>::success();
        };

        auto backing = api_private::node_create_action_server_backing(
            *this, at.value(), action_name, options,
            [st, weak_as, publish_status_fn, finish_goal_fn](dmw::ActionServer& srv) {
                // 1. Drain expired goals
                if (auto expired = srv.take_expired_goals(); expired && !expired.value().empty()) {
                    std::lock_guard<std::mutex> lock(st->mutex);
                    for (const auto& gid : expired.value()) st->terminal_results.erase(gid);
                }
                // 2. Drain goal requests
                for (int i = 0; i < 8; ++i) {
                    typename Traits::SendGoalRequest req{};
                    dmw::RequestId rid{};
                    auto r = srv.read_goal_request(&req, rid);
                    if (!r || !r.value()) break;
                    const dmw::GoalId gid = Traits::send_goal_request_id(req);
                    auto goal_ptr = std::make_shared<const typename A::Goal>(
                        Traits::send_goal_request_payload(req));

                    GoalResponse decision = GoalResponse::Reject;
                    try {
                        decision = st->cbs.goal(gid, goal_ptr);
                    } catch (...) {
                        decision = GoalResponse::Reject;
                    }
                    if (decision == GoalResponse::Reject) {
                        typename Traits::SendGoalResponse resp{};
                        Traits::fill_send_goal_response(false, dmw::TimePoint{0}, resp);
                        (void)srv.write_goal_response(rid, &resp);
                        continue;
                    }

                    const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                            std::chrono::system_clock::now().time_since_epoch());
                    dmw::GoalInfo ginfo{gid, now_ns};
                    typename Traits::SendGoalResponse resp{};
                    Traits::fill_send_goal_response(true, dmw::TimePoint{now_ns.count()}, resp);
                    const auto mode = (decision == GoalResponse::AcceptAndExecute)
                                          ? dmw::GoalAcceptMode::Execute
                                          : dmw::GoalAcceptMode::Defer;
                    auto accepted = srv.accept_goal(rid, ginfo, mode, &resp);
                    if (!accepted) {
                        if (accepted.error().code() != ErrorCode::NotFound) {
                            (void)srv.discard_goal_request(rid);
                        }
                        continue;
                    }

                    auto handle = std::shared_ptr<Handle>(new Handle());
                    handle->state_ = std::make_shared<typename Handle::State>();
                    handle->state_->goal_id = gid;
                    handle->state_->goal = goal_ptr;
                    handle->state_->execute_fn = [weak_as, gid, publish_status_fn]() -> Result<void> {
                        auto as_ptr = weak_as.lock();
                        auto* raw = as_ptr ? api_private::action_server_dmw(*as_ptr) : nullptr;
                        if (!raw) return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "ActionServer closed"));
                        auto tr = raw->update_goal_state(gid, dmw::GoalEvent::Execute);
                        if (!tr) return Result<void>::failure(tr.error());
                        publish_status_fn(*raw);
                        return Result<void>::success();
                    };
                    handle->state_->feedback_fn = [weak_as, gid](const typename A::Feedback& fb) -> Result<void> {
                        auto as_ptr = weak_as.lock();
                        auto* raw = as_ptr ? api_private::action_server_dmw(*as_ptr) : nullptr;
                        if (!raw) return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "ActionServer closed"));
                        typename Traits::FeedbackMessage fmsg{};
                        Traits::fill_feedback_message(gid, fb, fmsg);
                        return raw->write_feedback(&fmsg);
                    };
                    handle->state_->terminal_fn = [weak_as, gid, finish_goal_fn](
                        dmw::GoalEvent ev, const typename A::Result& res) -> Result<void> {
                        auto as_ptr = weak_as.lock();
                        auto* raw = as_ptr ? api_private::action_server_dmw(*as_ptr) : nullptr;
                        if (!raw) return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "ActionServer closed"));
                        return finish_goal_fn(*raw, gid, ev, res);
                    };

                    {
                        std::lock_guard<std::mutex> lock(st->mutex);
                        st->active_handles[gid] = handle;
                    }
                    publish_status_fn(srv);

                    try {
                        st->cbs.accepted(handle);
                    } catch (...) {
                        if (!handle->state_->terminal.load(std::memory_order_acquire)) {
                            typename A::Result fallback{};
                            (void)finish_goal_fn(srv, gid, dmw::GoalEvent::Abort, fallback);
                        }
                    }
                }
                // 3. Drain cancel requests
                for (int i = 0; i < 8; ++i) {
                    typename Traits::CancelGoalRequest creq{};
                    dmw::RequestId rid{};
                    auto r = srv.read_cancel_request(&creq, rid);
                    if (!r || !r.value()) break;
                    const auto criteria = Traits::cancel_goal_criteria(creq);
                    auto sel = srv.select_cancel_goals(criteria);
                    if (!sel) {
                        (void)srv.discard_cancel_request(rid);
                        continue;
                    }
                    std::vector<dmw::GoalId> accepted_ids;
                    for (const auto& ginfo : sel.value().candidates) {
                        std::shared_ptr<Handle> h;
                        {
                            std::lock_guard<std::mutex> lock(st->mutex);
                            auto it = st->active_handles.find(ginfo.goal_id);
                            if (it != st->active_handles.end()) h = it->second;
                        }
                        if (!h) continue;
                        CancelResponse cr = CancelResponse::Reject;
                        try {
                            cr = st->cbs.cancel(h);
                        } catch (...) {
                            cr = CancelResponse::Reject;
                        }
                        if (cr == CancelResponse::Accept) {
                            accepted_ids.push_back(ginfo.goal_id);
                        }
                    }
                    std::vector<dmw::GoalInfo> canceling_infos;
                    if (!accepted_ids.empty()) {
                        auto committed = srv.commit_cancel_goals(accepted_ids);
                        if (committed) {
                            canceling_infos = std::move(committed.value());
                            for (const auto& ci : canceling_infos) {
                                std::lock_guard<std::mutex> lock(st->mutex);
                                if (auto it = st->active_handles.find(ci.goal_id);
                                    it != st->active_handles.end() && it->second && it->second->state_) {
                                    it->second->state_->canceling.store(true, std::memory_order_release);
                                }
                            }
                            publish_status_fn(srv);
                        }
                    }
                    typename Traits::CancelGoalResponse cresp{};
                    const std::int8_t rc = canceling_infos.empty()
                                               ? static_cast<std::int8_t>(sel.value().code)
                                               : 0;
                    Traits::fill_cancel_goal_response(rc, canceling_infos, cresp);
                    (void)srv.write_cancel_response(rid, &cresp);
                }
                // 4. Drain GetResult requests
                for (int i = 0; i < 16; ++i) {
                    typename Traits::GetResultRequest greq{};
                    dmw::RequestId rid{};
                    auto r = srv.read_result_request(&greq, rid);
                    if (!r || !r.value()) break;
                    const auto gid = Traits::get_result_request_id(greq);
                    auto disp = srv.associate_result_request(rid, gid);
                    if (!disp) {
                        (void)srv.discard_result_request(rid);
                        continue;
                    }
                    if (disp.value() == dmw::ResultRequestDisposition::UnknownGoal) {
                        typename Traits::GetResultResponse rresp{};
                        typename A::Result def_res{};
                        Traits::fill_get_result_response(dmw::GoalState::Unknown, def_res, rresp);
                        (void)srv.write_result_response(rid, &rresp);
                    } else if (disp.value() == dmw::ResultRequestDisposition::Terminal) {
                        dmw::GoalState gs = dmw::GoalState::Unknown;
                        std::shared_ptr<const typename A::Result> payload;
                        {
                            std::lock_guard<std::mutex> lock(st->mutex);
                            auto it = st->terminal_results.find(gid);
                            if (it != st->terminal_results.end()) {
                                gs = it->second.first;
                                payload = it->second.second;
                            }
                        }
                        typename Traits::GetResultResponse rresp{};
                        typename A::Result def_res{};
                        Traits::fill_get_result_response(
                            gs, payload ? *payload : def_res, rresp);
                        (void)srv.write_result_response(rid, &rresp);
                    }
                    // Pending: DMW holds rid until terminal transition calls take_pending_result_requests!
                }
            },
            [st, weak_as, finish_goal_fn]() {
                auto as_ptr = weak_as.lock();
                auto* raw = as_ptr ? api_private::action_server_dmw(*as_ptr) : nullptr;
                std::vector<dmw::GoalId> remaining;
                {
                    std::lock_guard<std::mutex> lock(st->mutex);
                    for (const auto& [gid, _] : st->active_handles) remaining.push_back(gid);
                }
                if (raw) {
                    typename A::Result fallback{};
                    for (const auto& gid : remaining) {
                        (void)finish_goal_fn(*raw, gid, dmw::GoalEvent::Abort, fallback);
                    }
                }
                std::lock_guard<std::mutex> lock(st->mutex);
                st->active_handles.clear();
                st->terminal_results.clear();
            });
        if (!backing) {
            return Result<std::shared_ptr<ActionServer<A>>>::failure(std::move(backing.error()));
        }
        api_private::attach_entity_backing(*as_facade, std::move(backing.value()));
        return Result<std::shared_ptr<ActionServer<A>>>::success(std::move(as_facade));
    }

    Result<std::shared_ptr<Clock>> get_clock() const;

    template<class Callback> Result<std::shared_ptr<Timer>> create_timer(
        std::chrono::nanoseconds period, Callback&& callback,
        std::shared_ptr<Clock> clock = {}) {
        return create_timer_impl(
            period, api_private::timer_callback(std::forward<Callback>(callback)), std::move(clock));
    }

    template<class Callback> Result<std::shared_ptr<Timer>> create_wall_timer(
        std::chrono::nanoseconds period, Callback&& callback) {
        return create_wall_timer_impl(
            period, api_private::timer_callback(std::forward<Callback>(callback)));
    }

    Result<std::shared_ptr<TimeJumpEvent>> create_time_jump_event(JumpCallback);
    Result<std::shared_ptr<GraphEvent>> create_graph_event(GraphCallback);
    Result<std::shared_ptr<GuardCondition>> create_guard_condition(std::function<void()>);
    Result<dmw::GraphSnapshot> graph_snapshot() const;
    Result<std::vector<std::pair<std::string,std::string>>> get_node_names_and_namespaces() const;
    Result<std::vector<dmw::TopicGraphInfo>> get_topics() const;
    Result<std::vector<dmw::ServiceGraphInfo>> get_services() const;
    Result<std::vector<dmw::ActionGraphInfo>> get_actions() const;
    Result<std::size_t> count_publishers(std::string_view topic) const;
    Result<std::size_t> count_subscribers(std::string_view topic) const;
    Result<std::vector<dmw::TopicEndpointInfo>> get_publishers_info_by_topic(std::string_view topic) const;
    Result<std::vector<dmw::TopicEndpointInfo>> get_subscriptions_info_by_topic(std::string_view topic) const;
    Logger get_logger() const;

    Result<std::shared_ptr<GenericSubscription>>
    create_generic_subscription(
        std::string_view topic_name,
        const RuntimeType& runtime_type,
        const Qos& qos,
        std::function<void(std::shared_ptr<const SerializedSample>)> callback);

    Result<std::shared_ptr<GenericPublisher>>
    create_generic_publisher(
        std::string_view topic_name,
        const RuntimeType& runtime_type,
        const Qos& qos);

private:
    template<class M> Result<std::shared_ptr<Subscription<M>>> create_subscription_impl(
        std::string_view topic, const Qos& qos, SubscriptionCallback<M> callback) {
        auto mt = MessageTypeSupport<M>::type();
        if (!mt) {
            return Result<std::shared_ptr<Subscription<M>>>::failure(std::move(mt.error()));
        }
        auto backing = api_private::node_create_subscription_backing(
            *this, mt.value(), topic, qos,
            [cb = std::move(callback)](dmw::Subscriber& dmw_sub) {
                auto scratch = std::make_shared<M>();
                dmw::MessageInfo info{};
                auto r = dmw_sub.read(scratch.get(), info);
                if (r && r.value() && cb) {
                    cb(std::move(scratch), info);
                }
            });
        if (!backing) {
            return Result<std::shared_ptr<Subscription<M>>>::failure(std::move(backing.error()));
        }
        auto sub = std::shared_ptr<Subscription<M>>(new Subscription<M>());
        api_private::attach_entity_backing(*sub, std::move(backing.value()));
        return Result<std::shared_ptr<Subscription<M>>>::success(std::move(sub));
    }

    template<class S> Result<std::shared_ptr<Service<S>>> create_service_impl(
        std::string_view name, ServiceCallback<S> callback,
        const Qos& qos, const dmw::ServerOptions& options) {
        using Req = typename S::Request;
        using Resp = typename S::Response;
        auto st = ServiceTypeSupport<S>::type();
        if (!st) {
            return Result<std::shared_ptr<Service<S>>>::failure(std::move(st.error()));
        }
        auto srv_facade = std::shared_ptr<Service<S>>(new Service<S>());
        std::weak_ptr<Service<S>> weak_srv = srv_facade;
        auto backing = api_private::node_create_service_backing(
            *this, st.value(), name, qos, options,
            [cb = std::move(callback), weak_srv](dmw::Server& dmw_srv) {
                auto req = std::make_shared<Req>();
                dmw::RequestId rid{};
                auto r = dmw_srv.read_request(req.get(), rid);
                if (!r || !r.value()) return;
                Result<Resp> resp = Result<Resp>::failure(
                    Error(ErrorCode::ProtocolFault, "Service callback failed"));
                try {
                    resp = cb(std::move(req));
                } catch (const std::exception& e) {
                    resp = Result<Resp>::failure(Error(ErrorCode::ProtocolFault, e.what()));
                } catch (...) {
                    resp = Result<Resp>::failure(
                        Error(ErrorCode::ProtocolFault, "Unknown exception in service callback"));
                }
                if (!resp) {
                    (void)dmw_srv.discard_request(rid);
                    return;
                }
                auto stored = std::make_shared<const Resp>(std::move(resp.value()));
                auto wrote = dmw_srv.write_response(rid, stored.get());
                if (!wrote) {
                    const auto code = wrote.error().code();
                    if (code == ErrorCode::DDSError || code == ErrorCode::Timeout ||
                        code == ErrorCode::ResourceExhausted) {
                        // Bounded retry (attempt 2 after 10ms, attempt 3 after 20ms) per §4.2
                        if (auto srv_ptr = weak_srv.lock()) {
                            auto retry_fn = std::make_shared<std::function<void(int)>>();
                            *retry_fn = [weak_srv, rid, stored, &dmw_srv, retry_fn](int attempt) {
                                auto sp = weak_srv.lock();
                                if (!sp || sp->is_closed()) return;
                                auto w = dmw_srv.write_response(rid, stored.get());
                                if (w || w.error().code() == ErrorCode::NotFound) return;
                                if (attempt < 3) {
                                    const auto delay = (attempt == 1) ? std::chrono::milliseconds(10)
                                                                      : std::chrono::milliseconds(20);
                                    api_private::server_schedule_retry(
                                        *sp, std::chrono::steady_clock::now() + delay,
                                        [retry_fn, attempt]() { (*retry_fn)(attempt + 1); });
                                } else {
                                    (void)dmw_srv.discard_request(rid);
                                }
                            };
                            api_private::server_schedule_retry(
                                *srv_ptr,
                                std::chrono::steady_clock::now() + std::chrono::milliseconds(10),
                                [retry_fn]() { (*retry_fn)(2); });
                        }
                    } else if (code != ErrorCode::NotFound) {
                        (void)dmw_srv.discard_request(rid);
                    }
                }
            });
        if (!backing) {
            return Result<std::shared_ptr<Service<S>>>::failure(std::move(backing.error()));
        }
        api_private::attach_entity_backing(*srv_facade, std::move(backing.value()));
        return Result<std::shared_ptr<Service<S>>>::success(std::move(srv_facade));
    }

    Result<std::shared_ptr<Timer>> create_timer_impl(
        std::chrono::nanoseconds, TimerCallback, std::shared_ptr<Clock>);
    Result<std::shared_ptr<Timer>> create_wall_timer_impl(
        std::chrono::nanoseconds, TimerCallback);
    Node() = default;
    friend class Context;
    friend struct NodeAccess;
};
}
