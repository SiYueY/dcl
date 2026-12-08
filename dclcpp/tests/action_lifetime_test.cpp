#include <dclcpp/dclcpp.hpp>
#include <example_interfaces_dcl/action/fibonacci.hpp>

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;
using Fib = example_interfaces::action::Fibonacci;

namespace {

struct PausedGate {
    std::mutex mutex;
    std::condition_variable cv;
    bool entered{false};
    bool resume{false};

    void reset() {
        std::lock_guard<std::mutex> lock(mutex);
        entered = false;
        resume = false;
    }

    void pause_here() {
        std::unique_lock<std::mutex> lock(mutex);
        entered = true;
        cv.notify_all();
        assert(cv.wait_for(lock, 5s, [&] { return resume; }));
    }

    void wait_entered() {
        std::unique_lock<std::mutex> lock(mutex);
        assert(cv.wait_for(lock, 5s, [&] { return entered; }));
    }

    void release() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            resume = true;
        }
        cv.notify_all();
    }
};

PausedGate g_send_goal_gate;
PausedGate g_get_result_gate;
PausedGate g_cancel_goal_gate;
PausedGate g_server_feedback_gate;

struct PausedSendGoalAction {
    using Goal = Fib::Goal;
    using Result = Fib::Result;
    using Feedback = Fib::Feedback;
};

struct PausedHandleOpsAction {
    using Goal = Fib::Goal;
    using Result = Fib::Result;
    using Feedback = Fib::Feedback;
};

}  // namespace

namespace dclcpp {

template <>
struct ActionTypeSupport<PausedSendGoalAction> : ActionTypeSupport<Fib> {
    static void fill_send_goal_request(
        const dmw::GoalId& id, const Fib::Goal& goal, SendGoalRequest& request) {
        g_send_goal_gate.pause_here();
        ActionTypeSupport<Fib>::fill_send_goal_request(id, goal, request);
    }
};

template <>
struct ActionTypeSupport<PausedHandleOpsAction> : ActionTypeSupport<Fib> {
    static void fill_get_result_request(const dmw::GoalId& id, GetResultRequest& request) {
        g_get_result_gate.pause_here();
        ActionTypeSupport<Fib>::fill_get_result_request(id, request);
    }
    static void fill_cancel_goal_request(const dmw::GoalId& id, CancelGoalRequest& request) {
        g_cancel_goal_gate.pause_here();
        ActionTypeSupport<Fib>::fill_cancel_goal_request(id, request);
    }
    static void fill_feedback_message(
        const dmw::GoalId& id, const Fib::Feedback& fb, FeedbackMessage& msg) {
        g_server_feedback_gate.pause_here();
        ActionTypeSupport<Fib>::fill_feedback_message(id, fb, msg);
    }
};

}  // namespace dclcpp

namespace {

dclcpp::NodeOptions make_node_opts(const char* name) {
    dclcpp::NodeOptions opts;
    opts.runtime.node_name = name;
    opts.enable_parameter_services = false;
    opts.enable_parameter_events = false;
    return opts;
}

void test_close_stop_context_shutdown_fail_pending_send_goal(std::uint32_t domain) {
    // 1. ActionClient::close() completes pending Future with ParentDestroyed, cancelled()==false.
    {
        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = domain;
        auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
        auto node = dclcpp::value_or_throw(ctx->create_node(make_node_opts("ac_close_node")));
        auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
        dclcpp::value_or_throw(exec->add_node(node));

        auto client = dclcpp::value_or_throw(node->create_action_client<Fib>("/absent_ac_close"));
        auto fut = dclcpp::value_or_throw(client->send_goal_async(Fib::Goal{}));
        assert(!fut.ready());

        dclcpp::value_or_throw(client->close());
        assert(client->is_closed());
        assert(fut.ready());
        assert(!fut.cancelled());
        auto res = fut.get(dclcpp::WaitTimeout::poll());
        assert(!res && res.error().code() == dclcpp::ErrorCode::ParentDestroyed);

        // Sending after close fails with ParentDestroyed.
        auto after = client->send_goal_async(Fib::Goal{});
        assert(!after && after.error().code() == dclcpp::ErrorCode::ParentDestroyed);

        dclcpp::value_or_throw(exec->shutdown());
        dclcpp::value_or_throw(ctx->shutdown());
    }

    // 2. Independent Executor::shutdown() completes pending Future with Interrupted,
    //    cancelled()==false, and leaves ActionClient reusable after Node re-attach.
    {
        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = domain + 1;
        auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
        auto node = dclcpp::value_or_throw(ctx->create_node(make_node_opts("ac_stop_node")));
        auto exec1 = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
        dclcpp::value_or_throw(exec1->add_node(node));

        auto client = dclcpp::value_or_throw(node->create_action_client<Fib>("/absent_ac_stop"));
        auto fut = dclcpp::value_or_throw(client->send_goal_async(Fib::Goal{}));
        assert(!fut.ready());

        dclcpp::value_or_throw(exec1->shutdown());
        assert(fut.ready());
        assert(!fut.cancelled());
        auto res = fut.get(dclcpp::WaitTimeout::poll());
        assert(!res && res.error().code() == dclcpp::ErrorCode::Interrupted);

        // Detached node rejects send_goal_async with InvalidState.
        auto detached = client->send_goal_async(Fib::Goal{});
        assert(!detached && detached.error().code() == dclcpp::ErrorCode::InvalidState);

        // Re-attach to exec2: ActionClient still works and fails cleanly on Context::shutdown().
        auto exec2 = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
        dclcpp::value_or_throw(exec2->add_node(node));
        auto fut2 = dclcpp::value_or_throw(client->send_goal_async(Fib::Goal{}));
        assert(!fut2.ready());

        dclcpp::value_or_throw(ctx->shutdown());
        assert(fut2.ready());
        assert(!fut2.cancelled());
        auto res2 = fut2.get(dclcpp::WaitTimeout::poll());
        assert(!res2 && res2.error().code() == dclcpp::ErrorCode::ContextShutdown);
    }

    // 3. Node::close() completes pending ActionClient Future with ParentDestroyed.
    {
        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = domain + 2;
        auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
        auto node = dclcpp::value_or_throw(ctx->create_node(make_node_opts("ac_node_close")));
        auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
        dclcpp::value_or_throw(exec->add_node(node));

        auto client = dclcpp::value_or_throw(node->create_action_client<Fib>("/absent_ac_node_close"));
        auto fut = dclcpp::value_or_throw(client->send_goal_async(Fib::Goal{}));
        assert(!fut.ready());

        dclcpp::value_or_throw(node->close());
        assert(fut.ready());
        assert(!fut.cancelled());
        auto res = fut.get(dclcpp::WaitTimeout::poll());
        assert(!res && res.error().code() == dclcpp::ErrorCode::ParentDestroyed);

        dclcpp::value_or_throw(exec->shutdown());
        dclcpp::value_or_throw(ctx->shutdown());
    }
}

void test_get_result_and_cancel_goal_futures_on_close_and_stop(std::uint32_t domain) {
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = domain;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node(make_node_opts("ac_handle_futures")));
    auto exec1 = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec1->add_node(node));

    std::shared_ptr<dclcpp::ServerGoalHandle<Fib>> held_goal;
    dclcpp::ActionServerCallbacks<Fib> cbs;
    cbs.goal = [](const dmw::GoalId&, std::shared_ptr<const Fib::Goal>) {
        return dclcpp::GoalResponse::AcceptAndDefer;
    };
    cbs.cancel = [](std::shared_ptr<dclcpp::ServerGoalHandle<Fib>>) {
        return dclcpp::CancelResponse::Accept;
    };
    cbs.accepted = [&held_goal](std::shared_ptr<dclcpp::ServerGoalHandle<Fib>> gh) {
        held_goal = std::move(gh);
    };

    auto server = dclcpp::value_or_throw(node->create_action_server<Fib>("/ac_handle_life", cbs));
    auto client = dclcpp::value_or_throw(node->create_action_client<Fib>("/ac_handle_life"));
    const auto to = dclcpp::WaitTimeout::finite(5s).value();
    assert(dclcpp::value_or_throw(client->wait_for_server(to)));

    auto gh_fut = dclcpp::value_or_throw(client->send_goal_async(Fib::Goal{}, {}, to));
    assert(dclcpp::value_or_throw(exec1->spin_until_future_complete(gh_fut, to)));
    auto gh = *dclcpp::value_or_throw(gh_fut.get());
    assert(gh.accepted());
    assert(held_goal != nullptr);

    // Pending get_result_async fails with Interrupted on independent Executor stop.
    auto res_fut = dclcpp::value_or_throw(gh.get_result_async());
    assert(!res_fut.ready());
    dclcpp::value_or_throw(exec1->shutdown());
    assert(res_fut.ready());
    assert(!res_fut.cancelled());
    auto r1 = res_fut.get(dclcpp::WaitTimeout::poll());
    assert(!r1 && r1.error().code() == dclcpp::ErrorCode::Interrupted);

    // Re-attach to exec2; close server so cancel/result requests stay pending, then test
    // local cancel + ActionClient::close().
    dclcpp::value_or_throw(server->close());
    auto exec2 = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec2->add_node(node));

    auto res_fut_cancel = dclcpp::value_or_throw(gh.get_result_async());
    auto cancelled = dclcpp::value_or_throw(res_fut_cancel.cancel());
    assert(cancelled);
    assert(res_fut_cancel.ready() && res_fut_cancel.cancelled());
    auto rc = res_fut_cancel.get(dclcpp::WaitTimeout::poll());
    assert(!rc && rc.error().code() == dclcpp::ErrorCode::Interrupted);

    auto res_fut2 = dclcpp::value_or_throw(gh.get_result_async());
    auto cancel_fut = dclcpp::value_or_throw(gh.cancel_goal_async());
    assert(!res_fut2.ready() && !cancel_fut.ready());

    dclcpp::value_or_throw(client->close());
    assert(res_fut2.ready() && !res_fut2.cancelled());
    assert(cancel_fut.ready() && !cancel_fut.cancelled());
    assert(res_fut2.get(dclcpp::WaitTimeout::poll()).error().code() == dclcpp::ErrorCode::ParentDestroyed);
    assert(cancel_fut.get(dclcpp::WaitTimeout::poll()).error().code() == dclcpp::ErrorCode::ParentDestroyed);

    // Subsequent calls through retained ClientGoalHandle fail cleanly with ParentDestroyed.
    assert(gh.get_result_async().error().code() == dclcpp::ErrorCode::ParentDestroyed);
    assert(gh.cancel_goal_async().error().code() == dclcpp::ErrorCode::ParentDestroyed);

    // Closed server handle mutations fail cleanly with ParentDestroyed.
    assert(held_goal->execute().error().code() == dclcpp::ErrorCode::ParentDestroyed);
    assert(held_goal->publish_feedback(Fib::Feedback{}).error().code() == dclcpp::ErrorCode::ParentDestroyed);
    assert(held_goal->abort(Fib::Result{}).error().code() == dclcpp::ErrorCode::ParentDestroyed);

    dclcpp::value_or_throw(exec2->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());
}

void test_concurrent_send_and_close_races(std::uint32_t domain) {
    // 1. send_goal_async paused in provider vs client->close() -> no crash, non-blocking close, ParentDestroyed.
    {
        g_send_goal_gate.reset();
        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = domain;
        auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
        auto node = dclcpp::value_or_throw(ctx->create_node(make_node_opts("ac_race_send")));
        auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
        dclcpp::value_or_throw(exec->add_node(node));

        auto client = dclcpp::value_or_throw(
            node->create_action_client<PausedSendGoalAction>("/absent_ac_race"));
        std::optional<dclcpp::Result<dclcpp::Future<dclcpp::ClientGoalHandle<PausedSendGoalAction>>>> outcome;
        std::exception_ptr exc;
        std::thread sender([&] {
            try {
                outcome.emplace(client->send_goal_async(Fib::Goal{}));
            } catch (...) {
                exc = std::current_exception();
            }
        });
        g_send_goal_gate.wait_entered();
        dclcpp::value_or_throw(client->close());
        assert(client->is_closed());
        g_send_goal_gate.release();
        sender.join();
        assert(!exc);
        assert(outcome.has_value() && !(*outcome));
        assert(outcome->error().code() == dclcpp::ErrorCode::ParentDestroyed);

        dclcpp::value_or_throw(exec->shutdown());
        dclcpp::value_or_throw(ctx->shutdown());
    }

    // 2. wait_for_server(infinite) interrupted by concurrent client->close() -> no hang/crash.
    {
        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = domain + 1;
        auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
        auto node = dclcpp::value_or_throw(ctx->create_node(make_node_opts("ac_race_wait")));
        auto client = dclcpp::value_or_throw(node->create_action_client<Fib>("/absent_ac_wait"));

        std::atomic<bool> waiter_started{false};
        std::optional<dclcpp::Result<bool>> wait_out;
        std::thread waiter([&] {
            waiter_started.store(true, std::memory_order_release);
            wait_out.emplace(client->wait_for_server(dclcpp::WaitTimeout::infinite()));
        });
        while (!waiter_started.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(1ms);
        }
        std::this_thread::sleep_for(15ms);
        dclcpp::value_or_throw(client->close());
        waiter.join();
        assert(wait_out.has_value() && !(*wait_out));
        assert(wait_out->error().code() == dclcpp::ErrorCode::ParentDestroyed);
        dclcpp::value_or_throw(client->wait_closed(dclcpp::WaitTimeout::finite(2s).value()));
        assert(client->is_closed());

        dclcpp::value_or_throw(ctx->shutdown());
    }

    // 3. get_result_async / cancel_goal_async / ServerGoalHandle::publish_feedback paused vs close().
    {
        g_get_result_gate.reset();
        g_cancel_goal_gate.reset();
        g_server_feedback_gate.reset();

        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = domain + 2;
        auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
        auto node = dclcpp::value_or_throw(ctx->create_node(make_node_opts("ac_race_handles")));
        auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
        dclcpp::value_or_throw(exec->add_node(node));

        std::shared_ptr<dclcpp::ServerGoalHandle<PausedHandleOpsAction>> sgh;
        dclcpp::ActionServerCallbacks<PausedHandleOpsAction> cbs;
        cbs.goal = [](const dmw::GoalId&, std::shared_ptr<const Fib::Goal>) {
            return dclcpp::GoalResponse::AcceptAndExecute;
        };
        cbs.cancel = [](std::shared_ptr<dclcpp::ServerGoalHandle<PausedHandleOpsAction>>) {
            return dclcpp::CancelResponse::Accept;
        };
        cbs.accepted = [&sgh](std::shared_ptr<dclcpp::ServerGoalHandle<PausedHandleOpsAction>> h) {
            sgh = std::move(h);
        };

        auto server = dclcpp::value_or_throw(
            node->create_action_server<PausedHandleOpsAction>("/ac_race_ops", cbs));
        auto client = dclcpp::value_or_throw(
            node->create_action_client<PausedHandleOpsAction>("/ac_race_ops"));
        const auto to = dclcpp::WaitTimeout::finite(5s).value();
        assert(dclcpp::value_or_throw(client->wait_for_server(to)));

        auto gh_fut = dclcpp::value_or_throw(client->send_goal_async(Fib::Goal{}, {}, to));
        assert(dclcpp::value_or_throw(exec->spin_until_future_complete(gh_fut, to)));
        auto gh = *dclcpp::value_or_throw(gh_fut.get());
        assert(gh.accepted() && sgh != nullptr);

        // Concurrent get_result_async + cancel_goal_async vs client->close()
        std::optional<dclcpp::Result<dclcpp::Future<dclcpp::WrappedResult<PausedHandleOpsAction>>>> r_out;
        std::optional<dclcpp::Result<dclcpp::Future<
            dclcpp::ActionTypeSupport<PausedHandleOpsAction>::CancelGoalResponse>>> c_out;
        std::thread t_res([&] { r_out.emplace(gh.get_result_async()); });
        std::thread t_can([&] { c_out.emplace(gh.cancel_goal_async()); });
        g_get_result_gate.wait_entered();
        g_cancel_goal_gate.wait_entered();
        dclcpp::value_or_throw(client->close());
        assert(client->is_closed());
        g_get_result_gate.release();
        g_cancel_goal_gate.release();
        t_res.join();
        t_can.join();
        assert(r_out && !(*r_out) && r_out->error().code() == dclcpp::ErrorCode::ParentDestroyed);
        assert(c_out && !(*c_out) && c_out->error().code() == dclcpp::ErrorCode::ParentDestroyed);

        // Concurrent ServerGoalHandle::publish_feedback vs server->close()
        std::optional<dclcpp::Result<void>> fb_out;
        std::thread t_fb([&] { fb_out.emplace(sgh->publish_feedback(Fib::Feedback{})); });
        g_server_feedback_gate.wait_entered();
        dclcpp::value_or_throw(server->close());
        assert(server->is_closed());
        g_server_feedback_gate.release();
        t_fb.join();
        assert(fb_out && !(*fb_out) && fb_out->error().code() == dclcpp::ErrorCode::ParentDestroyed);

        dclcpp::value_or_throw(exec->shutdown());
        dclcpp::value_or_throw(ctx->shutdown());
    }
}

void test_close_from_inside_feedback_callback(std::uint32_t domain) {
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = domain;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node(make_node_opts("ac_self_close")));
    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec->add_node(node));

    dclcpp::ActionServerCallbacks<Fib> cbs;
    cbs.goal = [](const dmw::GoalId&, std::shared_ptr<const Fib::Goal>) {
        return dclcpp::GoalResponse::AcceptAndExecute;
    };
    cbs.cancel = [](std::shared_ptr<dclcpp::ServerGoalHandle<Fib>>) {
        return dclcpp::CancelResponse::Accept;
    };
    cbs.accepted = [](std::shared_ptr<dclcpp::ServerGoalHandle<Fib>> h) {
        Fib::Feedback fb{};
        fb.sequence = {0, 1};
        (void)h->publish_feedback(fb);
    };

    auto server = dclcpp::value_or_throw(node->create_action_server<Fib>("/ac_self_close", cbs));
    auto client = dclcpp::value_or_throw(node->create_action_client<Fib>("/ac_self_close"));
    const auto to = dclcpp::WaitTimeout::finite(5s).value();
    assert(dclcpp::value_or_throw(client->wait_for_server(to)));

    std::atomic<bool> saw_feedback{false};
    auto gh_fut = dclcpp::value_or_throw(client->send_goal_async(
        Fib::Goal{},
        [&client, &saw_feedback](const dmw::GoalId&, std::shared_ptr<const Fib::Feedback>) {
            saw_feedback.store(true, std::memory_order_release);
            // Closing client inside feedback callback must defer native destroy cleanly!
            dclcpp::value_or_throw(client->close());
        },
        to));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(gh_fut, to)));
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!saw_feedback.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        (void)exec->spin_once(dclcpp::WaitTimeout::finite(20ms).value());
    }
    assert(saw_feedback.load(std::memory_order_acquire));
    // Once dispatch returns, deferred teardown completes cleanly.
    dclcpp::value_or_throw(client->wait_closed(dclcpp::WaitTimeout::finite(2s).value()));
    assert(client->is_closed());

    dclcpp::value_or_throw(server->close());
    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());
}

}  // namespace

int main() {
    const std::uint32_t base = static_cast<std::uint32_t>(180 + (::getpid() % 20));
    test_close_stop_context_shutdown_fail_pending_send_goal(base);
    test_get_result_and_cancel_goal_futures_on_close_and_stop(base + 3);
    test_concurrent_send_and_close_races(base + 4);
    test_close_from_inside_feedback_callback(base + 7);
    std::cout << "dclcpp_action_lifetime_test PASSED\n";
    return 0;
}
