#include <cassert>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>

#include "impl/clock_impl.hpp"
#include "impl/timer_impl.hpp"

namespace dmw::impl {

struct ClockStateTestAccess {
    static void exhaust_generation(ClockState& clock) {
        std::lock_guard lock(clock.mutex_);
        clock.generation_ = std::numeric_limits<std::uint64_t>::max();
    }
    static void use_last_wake_handle(ClockState& clock) {
        std::lock_guard lock(clock.mutex_);
        clock.next_wake_handle_ = std::numeric_limits<std::uint64_t>::max();
    }
};

}  // namespace dmw::impl

namespace {

struct CopyFault {
    bool* fail;
    unsigned* calls;
    CopyFault(bool& flag, unsigned& count) : fail(&flag), calls(&count) {}
    CopyFault(const CopyFault& other) : fail(other.fail), calls(other.calls) {
        if (*fail) throw std::bad_alloc();
    }
    void operator()() const { ++*calls; }
};

}  // namespace

int main() {
    // Only the Context admission domain is needed; no native participant is
    // created by this deterministic clock transaction test.
    auto context = std::make_shared<dmw::impl::Context>(
        nullptr, nullptr, nullptr, nullptr, 0, dmw::RuntimeMode::DDS);
    auto clock = std::make_shared<dmw::impl::ClockState>(context, dmw::ClockType::Ros);
    bool fail = false;
    unsigned calls = 0;
    auto callback = clock->register_wake_target(CopyFault(fail, calls));
    assert(callback);

    fail = true;
    bool threw = false;
    try {
        (void)clock->enable_ros_time_override(true);
    } catch (const std::bad_alloc&) {
        threw = true;
    }
    assert(threw && !clock->snapshot().ros_override && clock->generation() == 0 && calls == 0);
    fail = false;
    assert(clock->enable_ros_time_override(true));
    assert(clock->generation() == 1 && !clock->snapshot().initialized && calls == 1);

    fail = true;
    threw = false;
    try {
        (void)clock->set_ros_time({42, dmw::ClockType::Ros});
    } catch (const std::bad_alloc&) {
        threw = true;
    }
    assert(threw && clock->snapshot().now == 0 && !clock->snapshot().initialized);
    assert(clock->generation() == 1 && calls == 1);
    fail = false;
    assert(clock->set_ros_time({0, dmw::ClockType::Ros}));
    assert(clock->snapshot().initialized && clock->generation() == 2 && calls == 2);
    assert(clock->set_ros_time({0, dmw::ClockType::Ros}));
    assert(clock->generation() == 2 && calls == 2);

    dmw::impl::ClockStateTestAccess::exhaust_generation(*clock);
    auto rejected_update = clock->set_ros_time({1, dmw::ClockType::Ros});
    assert(!rejected_update && rejected_update.error().code() == dmw::ErrorCode::ResourceExhausted);
    auto rejected_toggle = clock->enable_ros_time_override(false);
    assert(!rejected_toggle && rejected_toggle.error().code() == dmw::ErrorCode::ResourceExhausted);
    assert(clock->snapshot().now == 0 && clock->snapshot().ros_override && calls == 2);

    dmw::impl::ClockStateTestAccess::use_last_wake_handle(*clock);
    auto last = clock->register_wake_target([] {});
    assert(last && last.value() == std::numeric_limits<std::uint64_t>::max());
    auto exhausted = clock->register_wake_target([] {});
    assert(!exhausted && exhausted.error().code() == dmw::ErrorCode::ResourceExhausted);
    auto timer =
        std::make_shared<dmw::impl::TimerState>(context, clock, std::chrono::nanoseconds(1), true);
    auto timer_wake = timer->initialize_clock_wake_target();
    assert(!timer_wake && timer_wake.error().code() == dmw::ErrorCode::ResourceExhausted);
    clock->unregister_wake_target(last.value());
    clock->unregister_wake_target(callback.value());
}
