#include <dclcpp/dclcpp.hpp>

#include <atomic>
#include <cassert>
#include <chrono>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {

void test_invalid_futures() {
    dclcpp::Future<int> fi;
    assert(!fi.valid());
    assert(!fi.ready());
    assert(!fi.cancelled());
    assert(fi.cancel().error().code() == dclcpp::ErrorCode::InvalidState);
    assert(fi.wait(dclcpp::WaitTimeout::poll()).error().code() == dclcpp::ErrorCode::InvalidState);
    assert(fi.get(dclcpp::WaitTimeout::poll()).error().code() == dclcpp::ErrorCode::InvalidState);
    assert(fi.add_done_callback([](const dclcpp::Future<int>&) {}).error().code() ==
           dclcpp::ErrorCode::InvalidState);

    dclcpp::Future<void> fv;
    assert(!fv.valid());
    assert(!fv.ready());
    assert(!fv.cancelled());
    assert(fv.cancel().error().code() == dclcpp::ErrorCode::InvalidState);
    assert(fv.wait(dclcpp::WaitTimeout::poll()).error().code() == dclcpp::ErrorCode::InvalidState);
    assert(fv.get(dclcpp::WaitTimeout::poll()).error().code() == dclcpp::ErrorCode::InvalidState);
    assert(fv.add_done_callback([](const dclcpp::Future<void>&) {}).error().code() ==
           dclcpp::ErrorCode::InvalidState);
}

void test_future_first_terminal_timeout_and_callbacks() {
    auto ctx = dclcpp::Context::create().value();
    auto exec = dclcpp::SingleThreadedExecutor::create(ctx).value();

    auto [fut, state] = dclcpp::api_private::FutureAccess::create<int>();
    assert(static_cast<bool>(dclcpp::api_private::bind_future_to_executor(*exec, state)));
    assert(fut.valid());
    assert(!fut.ready());
    assert(!fut.cancelled());

    // Empty callback rejected.
    assert(fut.add_done_callback({}).error().code() == dclcpp::ErrorCode::InvalidArgument);

    // Caller wait/get timeout must NOT alter Future terminal state.
    auto w = fut.wait(dclcpp::WaitTimeout::finite(10ms).value());
    assert(w && !w.value());
    auto g = fut.get(dclcpp::WaitTimeout::finite(10ms).value());
    assert(!g && g.error().code() == dclcpp::ErrorCode::Timeout);
    assert(!fut.ready());
    assert(!fut.cancelled());

    // Register 64 done callbacks; 65th must fail with ResourceExhausted.
    std::atomic<int> cb_count{0};
    for (int i = 0; i < 64; ++i) {
        auto reg = fut.add_done_callback([&cb_count](const dclcpp::Future<int>& f) {
            assert(f.ready());
            auto v = f.get(dclcpp::WaitTimeout::poll());
            assert(v && *v.value() == 42);
            ++cb_count;
        });
        assert(static_cast<bool>(reg));
    }
    auto overflow = fut.add_done_callback([](const dclcpp::Future<int>&) {});
    assert(!overflow && overflow.error().code() == dclcpp::ErrorCode::ResourceExhausted);

    // First terminal commit wins; second commit and late cancel both lose.
    assert(dclcpp::api_private::FutureAccess::commit<int>(
        state, dclcpp::Result<std::shared_ptr<const int>>::success(std::make_shared<int>(42))));
    assert(!dclcpp::api_private::FutureAccess::commit<int>(
        state, dclcpp::Result<std::shared_ptr<const int>>::success(std::make_shared<int>(99))));
    auto late_cancel = fut.cancel();
    assert(late_cancel && !late_cancel.value());
    assert(fut.ready());
    assert(!fut.cancelled());

    // Done callbacks must NOT have executed synchronously on the commit thread before spin.
    assert(cb_count.load() == 0);

    // Non-consuming multiple get() calls.
    auto v1 = fut.get();
    auto v2 = fut.get();
    assert(v1 && v2 && *v1.value() == 42 && *v2.value() == 42);
    assert(v1.value().get() == v2.value().get());

    // Spin executor to execute queued done callbacks.
    auto spun = exec->spin_once(dclcpp::WaitTimeout::finite(100ms).value());
    assert(spun && spun.value());
    assert(cb_count.load() == 64);

    // After executor stops, add_done_callback on already-ready Future must return InvalidState
    // and must NOT stealth-execute on caller thread.
    assert(static_cast<bool>(exec->shutdown()));
    std::atomic<bool> stealth_ran{false};
    auto late_cb = fut.add_done_callback(
        [&stealth_ran](const dclcpp::Future<int>&) { stealth_ran.store(true); });
    assert(!late_cb && late_cb.error().code() == dclcpp::ErrorCode::InvalidState);
    assert(!stealth_ran.load());

    assert(static_cast<bool>(ctx->shutdown()));
}

void test_cancel_vs_executor_stop_and_void_future() {
    auto ctx = dclcpp::Context::create().value();
    auto exec = dclcpp::SingleThreadedExecutor::create(ctx).value();

    // 1. Local cancel wins -> cancelled() == true, get() == Interrupted, late commit loses.
    auto [f_cancel, s_cancel] = dclcpp::api_private::FutureAccess::create<int>();
    std::atomic<int> on_cancel_hits{0};
    std::atomic<int> cancel_cb_hits{0};
    assert(static_cast<bool>(dclcpp::api_private::bind_future_to_executor(
        *exec, s_cancel, [&on_cancel_hits]() { ++on_cancel_hits; })));
    assert(static_cast<bool>(f_cancel.add_done_callback([&cancel_cb_hits](const dclcpp::Future<int>& f) {
        assert(f.ready() && f.cancelled());
        auto r = f.get(dclcpp::WaitTimeout::poll());
        assert(!r && r.error().code() == dclcpp::ErrorCode::Interrupted);
        ++cancel_cb_hits;
    })));

    auto c1 = f_cancel.cancel();
    assert(c1 && c1.value());
    auto c2 = f_cancel.cancel();
    assert(c2 && !c2.value());
    assert(on_cancel_hits.load() == 1);
    assert(f_cancel.ready() && f_cancel.cancelled());
    assert(!dclcpp::api_private::FutureAccess::commit<int>(
        s_cancel, dclcpp::Result<std::shared_ptr<const int>>::success(std::make_shared<int>(7))));
    auto gr = f_cancel.get();
    assert(!gr && gr.error().code() == dclcpp::ErrorCode::Interrupted);

    // Drain done callback on spin.
    assert(static_cast<bool>(exec->spin_once(dclcpp::WaitTimeout::finite(100ms).value())));
    assert(cancel_cb_hits.load() == 1);

    // 2. Future<void> with spin_until_future_complete.
    auto [fv, sv] = dclcpp::api_private::FutureAccess::create_void();
    assert(static_cast<bool>(dclcpp::api_private::bind_future_to_executor(*exec, sv)));
    std::thread completer([sv = sv]() {
        std::this_thread::sleep_for(15ms);
        dclcpp::api_private::FutureAccess::commit_void(sv, dclcpp::Result<void>::success());
    });
    auto su = exec->spin_until_future_complete(fv, dclcpp::WaitTimeout::finite(500ms).value());
    completer.join();
    assert(su && su.value());
    assert(fv.ready() && !fv.cancelled());
    assert(static_cast<bool>(fv.get()));
    assert(static_cast<bool>(fv.get()));  // non-consuming

    // 3. Pending Future failed by independent Executor stop -> cancelled() == false, Interrupted!
    auto [f_stop, s_stop] = dclcpp::api_private::FutureAccess::create<int>();
    assert(static_cast<bool>(dclcpp::api_private::bind_future_to_executor(
        *exec, s_stop, {},
        [s_stop = s_stop]() {
            dclcpp::api_private::FutureAccess::commit<int>(
                s_stop,
                dclcpp::Result<std::shared_ptr<const int>>::failure(
                    dclcpp::Error(dclcpp::ErrorCode::Interrupted, "Executor stopped")));
        })));

    // Idle executor shutdown must acquire control-only owner and run stop hook without hanging.
    assert(static_cast<bool>(exec->shutdown(dclcpp::WaitTimeout::finite(500ms).value())));
    assert(f_stop.ready());
    assert(!f_stop.cancelled());
    auto stop_r = f_stop.get();
    assert(!stop_r && stop_r.error().code() == dclcpp::ErrorCode::Interrupted);

    assert(static_cast<bool>(ctx->shutdown()));
}

void test_spin_ownership_reentrancy_self_wait_and_foreign_future() {
    auto ctx = dclcpp::Context::create().value();
    auto exec1 = dclcpp::SingleThreadedExecutor::create(ctx).value();
    auto exec2 = dclcpp::SingleThreadedExecutor::create(ctx).value();

    // Foreign future rejection.
    auto [f2, s2] = dclcpp::api_private::FutureAccess::create<int>();
    assert(static_cast<bool>(dclcpp::api_private::bind_future_to_executor(*exec2, s2)));
    auto foreign_r = exec1->spin_until_future_complete(f2, dclcpp::WaitTimeout::poll());
    assert(!foreign_r && foreign_r.error().code() == dclcpp::ErrorCode::InvalidArgument);

    // Self-wait rejection & recursive spin rejection inside active spin callback.
    auto [f1_pending, s1_pending] = dclcpp::api_private::FutureAccess::create<int>();
    assert(static_cast<bool>(dclcpp::api_private::bind_future_to_executor(*exec1, s1_pending)));
    auto [f1_ready, s1_ready] = dclcpp::api_private::FutureAccess::create<int>();
    assert(static_cast<bool>(dclcpp::api_private::bind_future_to_executor(*exec1, s1_ready)));
    assert(dclcpp::api_private::FutureAccess::commit<int>(
        s1_ready, dclcpp::Result<std::shared_ptr<const int>>::success(std::make_shared<int>(123))));

    std::atomic<bool> callback_checked{false};
    std::atomic<bool> in_spin{false};
    std::atomic<bool> release_spin{false};

    assert(static_cast<bool>(exec1->post([&]() {
        // Recursive spin / spin_once / shutdown must return InvalidState.
        assert(exec1->spin().error().code() == dclcpp::ErrorCode::InvalidState);
        assert(exec1->spin_once(dclcpp::WaitTimeout::poll()).error().code() ==
               dclcpp::ErrorCode::InvalidState);
        assert(exec1->shutdown(dclcpp::WaitTimeout::poll()).error().code() ==
               dclcpp::ErrorCode::InvalidState);

        // Blocking wait/get on pending Future in same Context must return InvalidState!
        assert(f1_pending.wait(dclcpp::WaitTimeout::finite(10ms).value()).error().code() ==
               dclcpp::ErrorCode::InvalidState);
        assert(f1_pending.get(dclcpp::WaitTimeout::finite(10ms).value()).error().code() ==
               dclcpp::ErrorCode::InvalidState);
        // Poll wait on pending Future and get() on already-ready Future are allowed!
        auto pw = f1_pending.wait(dclcpp::WaitTimeout::poll());
        assert(pw && !pw.value());
        auto rg = f1_ready.get();
        assert(rg && *rg.value() == 123);

        callback_checked.store(true);
        in_spin.store(true);
        while (!release_spin.load()) {
            std::this_thread::sleep_for(2ms);
        }
    })));

    std::thread spinner([&]() { (void)exec1->spin(); });
    while (!in_spin.load()) {
        std::this_thread::sleep_for(2ms);
    }

    // Concurrent spin claim from another thread must return Busy.
    assert(exec1->spin().error().code() == dclcpp::ErrorCode::Busy);
    assert(exec1->spin_once(dclcpp::WaitTimeout::poll()).error().code() == dclcpp::ErrorCode::Busy);
    assert(exec1->spin_until_future_complete(f1_pending, dclcpp::WaitTimeout::poll())
               .error()
               .code() == dclcpp::ErrorCode::Busy);

    // External shutdown while active spin is running: requests STOPPING & waits for spin to exit.
    std::thread stopper([&]() {
        std::this_thread::sleep_for(10ms);
        release_spin.store(true);
    });
    assert(static_cast<bool>(exec1->shutdown(dclcpp::WaitTimeout::finite(1000ms).value())));
    stopper.join();
    spinner.join();
    assert(callback_checked.load());

    // STOPPED executor must not restart or accept new work/nodes.
    assert(exec1->spin().error().code() == dclcpp::ErrorCode::Interrupted);
    assert(exec1->post([]() {}).error().code() == dclcpp::ErrorCode::InvalidState);

    assert(static_cast<bool>(exec2->shutdown()));
    assert(static_cast<bool>(ctx->shutdown()));
}

void test_owner_handoff_generation_and_timer_reattach() {
    auto ctx = dclcpp::Context::create().value();
    auto node = ctx->create_node("handoff_node").value();

    std::atomic<int> timer_ticks{0};
    auto timer = node->create_wall_timer(15ms, [&timer_ticks]() { ++timer_ticks; }).value();
    assert(!timer->is_canceled().value());

    auto exec1 = dclcpp::SingleThreadedExecutor::create(ctx).value();
    assert(static_cast<bool>(exec1->add_node(node)));
    // Double attach to another executor must return Busy.
    auto exec2 = dclcpp::SingleThreadedExecutor::create(ctx).value();
    assert(exec2->add_node(node).error().code() == dclcpp::ErrorCode::Busy);

    // Spin exec1 until timer fires at least once.
    const auto start = std::chrono::steady_clock::now();
    while (timer_ticks.load() < 1 && std::chrono::steady_clock::now() - start < 500ms) {
        auto r = exec1->spin_once(dclcpp::WaitTimeout::finite(50ms).value());
        assert(static_cast<bool>(r));
    }
    assert(timer_ticks.load() >= 1);

    // Idle shutdown of exec1 detaches node cleanly; user work queued before stop is discarded
    // when stopped without spinning, while node can safely re-attach to exec2!
    std::atomic<bool> unrun_user_work{false};
    assert(static_cast<bool>(exec1->post([&]() { unrun_user_work.store(true); })));
    assert(static_cast<bool>(exec1->shutdown(dclcpp::WaitTimeout::finite(500ms).value())));
    assert(!unrun_user_work.load());

    // Re-attach the same Node (with its existing Timer!) to exec2 -> new attachment generation.
    assert(static_cast<bool>(exec2->add_node(node)));
    const int before = timer_ticks.load();
    const auto start2 = std::chrono::steady_clock::now();
    while (timer_ticks.load() <= before && std::chrono::steady_clock::now() - start2 < 500ms) {
        auto r = exec2->spin_once(dclcpp::WaitTimeout::finite(50ms).value());
        assert(static_cast<bool>(r));
    }
    assert(timer_ticks.load() > before);

    // Cancel timer -> no further ticks; reset -> resumes.
    assert(static_cast<bool>(timer->cancel()));
    assert(timer->is_canceled().value());
    assert(static_cast<bool>(timer->reset()));
    assert(!timer->is_canceled().value());

    assert(static_cast<bool>(exec2->remove_node(node)));
    assert(static_cast<bool>(exec2->shutdown()));
    assert(static_cast<bool>(ctx->shutdown()));
}

void test_application_convenience_shell() {
    dclcpp::ContextOptions opts;
    assert(static_cast<bool>(dclcpp::init(0, nullptr, opts)));
    assert(dclcpp::ok());

    auto node = dclcpp::value_or_throw(dclcpp::create_node("app_node"));
    std::atomic<int> ticks{0};
    auto timer = dclcpp::value_or_throw(
        node->create_wall_timer(15ms, [&ticks]() { ++ticks; }));

    const auto start = std::chrono::steady_clock::now();
    while (ticks.load() < 1 && std::chrono::steady_clock::now() - start < 500ms) {
        auto r = dclcpp::spin_once(node, dclcpp::WaitTimeout::finite(50ms).value());
        assert(static_cast<bool>(r));
    }
    assert(ticks.load() >= 1);

    assert(static_cast<bool>(dclcpp::shutdown()));
    assert(!dclcpp::ok());
}

}  // namespace

int main() {
    test_invalid_futures();
    test_future_first_terminal_timeout_and_callbacks();
    test_cancel_vs_executor_stop_and_void_future();
    test_spin_ownership_reentrancy_self_wait_and_foreign_future();
    test_owner_handoff_generation_and_timer_reattach();
    test_application_convenience_shell();
    std::cout << "dclcpp_future_executor_test PASSED\n";
    return 0;
}
