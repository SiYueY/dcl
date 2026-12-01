#include <cassert>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include "impl/clock_impl.hpp"
#include "impl/timer_impl.hpp"
#include "impl/wait_set_impl.hpp"

extern "C" void dmw_test_realtime_fault(unsigned mode) noexcept;

namespace {
using namespace std::chrono_literals;

std::size_t count(const char* path) {
    return static_cast<std::size_t>(std::distance(
        std::filesystem::directory_iterator(path), std::filesystem::directory_iterator{}));
}
}  // namespace

int main() {
    // Fail each adapter setup boundary while keeping sanitizer diagnostic
    // FDs available; assert cleanup even after partial acquisition.
    const auto initial_descriptors = count("/proc/self/fd");
    for (unsigned mode : {1U, 2U, 3U}) {
        dmw_test_realtime_fault(mode);
        const auto failed = dmw::impl::RealtimeMonitor::create();
        dmw_test_realtime_fault(0);
        assert(!failed && failed.error().code() == dmw::ErrorCode::ResourceExhausted);
        assert(count("/proc/self/fd") == initial_descriptors);
    }
    auto context = std::make_shared<dmw::impl::Context>(
        nullptr, nullptr, nullptr, nullptr, 0, dmw::RuntimeMode::DDS);
    const auto descriptors = count("/proc/self/fd");
    const auto threads = count("/proc/self/task");
    auto steady = std::make_shared<dmw::impl::ClockState>(context, dmw::ClockType::Steady);
    assert(steady->initialize_realtime_monitor());
    assert(count("/proc/self/fd") == descriptors);
    assert(count("/proc/self/task") == threads);

    auto system = std::make_shared<dmw::impl::ClockState>(context, dmw::ClockType::System);
    assert(system->initialize_realtime_monitor());
    assert(count("/proc/self/fd") == descriptors + 2);
    // Concurrent ROS/System registrations share one Context monitor, and
    // unregistering them neither leaks records nor stops another clock.
    std::vector<std::future<void>> registrations;
    for (unsigned index = 0; index < 16; ++index) {
        registrations.push_back(std::async(std::launch::async, [&] {
            for (unsigned attempt = 0; attempt < 32; ++attempt) {
                auto clock = std::make_shared<dmw::impl::ClockState>(context, dmw::ClockType::Ros);
                assert(clock->initialize_realtime_monitor());
            }
        }));
    }
    for (auto& registration : registrations) registration.get();
    assert(count("/proc/self/fd") == descriptors + 2);

    auto timer = std::make_shared<dmw::impl::TimerState>(context, system, 1h, true);
    assert(timer->initialize_clock_wake_target());
    const auto generation = system->generation();
    system->on_realtime_change(true, false);
    assert(system->generation() == generation + 1);
    assert(timer->time_until_next_call().value() > 59min);
    auto wait_state = std::make_shared<dmw::impl::WaitSetState>(context, 1);
    assert(wait_state->initialize_shutdown_callback());
    assert(wait_state->add(nullptr, {}, timer, nullptr, dmw::WaitableKind::Timer));
    const auto observed = wait_state->wake_->generation.load();
    auto waiting =
        std::async(std::launch::async, [&] { return wait_state->wait_for_notification(observed); });
    // Inject the adapter's terminal notification, not a host clock change.
    // The production timerfd path is qualified separately inside a VM.
    system->on_realtime_change(false, true);
    assert(waiting.wait_for(2s) == std::future_status::ready);
    assert(waiting.get());
    assert(!system->now() && !timer->is_ready());
    assert(context->realtime_monitor().value()->healthy());
    context->shutdown();
    assert(!context->realtime_monitor());
    assert(count("/proc/self/fd") == descriptors);
    // Fast DDS may lazily start infrastructure threads when constructing its
    // WaitSet. The monitor's own join is asserted by stop() and FD retirement.
}
