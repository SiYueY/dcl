// Never changes the host clock. Execution is restricted to the dedicated
// initramfs guest built by the engineering qualification procedure.
#include <cassert>
#include <atomic>
#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

#include <time.h>
#include <unistd.h>

#include "dmw/context.hpp"
#include "dmw/clock.hpp"
#include "dmw/timer.hpp"
#include "dmw/wait_set.hpp"

int main() {
    std::ifstream cmdline("/proc/cmdline");
    std::string boot;
    std::getline(cmdline, boot);
    if (boot.find("dcl_clock_vm=1") == std::string::npos || getppid() != 1) {
        std::cerr << "SKIP: realtime mutation requires the dedicated initramfs guest\n";
        return 77;
    }
    using namespace std::chrono_literals;
    auto created = dmw::Context::create({});
    assert(created);
    auto context = std::move(created.value());
    auto clock = context->create_clock(dmw::ClockType::System);
    auto ros = context->create_clock(dmw::ClockType::Ros);
    assert(clock && ros);
    auto first = context->create_timer(*clock.value(), dmw::TimerOptions{2s, true});
    auto second = context->create_timer(*ros.value(), dmw::TimerOptions{2s, true});
    assert(first && second);
    auto first_wait = context->create_wait_set();
    auto second_wait = context->create_wait_set();
    assert(first_wait && second_wait);
    assert(first_wait.value()->add(*first.value()));
    assert(second_wait.value()->add(*second.value()));
    std::atomic<bool> stop_churn{false};
    std::atomic<unsigned> registrations{0};
    std::thread churn([&] {
        while (!stop_churn.load()) {
            auto temporary = context->create_clock(dmw::ClockType::System);
            assert(temporary);
            ++registrations;
        }
    });
    const auto timeout = dmw::WaitTimeout::finite(5s).value();
    for (const int delta : {120, -180, 120, -60}) {
        auto one =
            std::async(std::launch::async, [&] { return first_wait.value()->wait(timeout); });
        auto two =
            std::async(std::launch::async, [&] { return second_wait.value()->wait(timeout); });
        std::this_thread::sleep_for(100ms);
        const auto start = std::chrono::steady_clock::now();
        timespec now{};
        assert(clock_gettime(CLOCK_REALTIME, &now) == 0);
        now.tv_sec += delta;
        assert(clock_settime(CLOCK_REALTIME, &now) == 0);
        assert(one.wait_for(6s) == std::future_status::ready);
        assert(two.wait_for(6s) == std::future_status::ready);
        const auto ready_one = one.get();
        const auto ready_two = two.get();
        assert(ready_one && ready_one.value().status() == dmw::WaitStatus::Ready);
        assert(ready_two && ready_two.value().status() == dmw::WaitStatus::Ready);
        const auto elapsed = std::chrono::steady_clock::now() - start;
        if (delta > 0)
            assert(elapsed < 1500ms);
        else
            assert(elapsed >= 1500ms && elapsed < 5s);
        dmw::TimerInfo info_one{}, info_two{};
        assert(first.value()->consume(info_one).value());
        assert(second.value()->consume(info_two).value());
        std::cout << "PASS delta=" << delta << " system_and_ros_waitsets_ms="
                  << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()
                  << std::endl;
    }
    stop_churn.store(true);
    churn.join();
    assert(registrations.load() != 0);
    auto terminal = std::async(
        std::launch::async, [&] { return first_wait.value()->wait(dmw::WaitTimeout::infinite()); });
    assert(context->shutdown());
    assert(terminal.wait_for(2s) == std::future_status::ready);
    const auto stopped = terminal.get();
    assert(!stopped && stopped.error().code() == dmw::ErrorCode::ContextShutdown);
    std::cout << "PASS realtime_rearm_backward_rebase_forward_skip_shutdown_join" << std::endl;
}
