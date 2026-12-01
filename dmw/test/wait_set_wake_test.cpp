#include <cassert>
#include <future>
#include <limits>
#include <thread>

#include "impl/wait_set_wake.hpp"

extern "C" void dmw_test_wake_fault(unsigned value) noexcept;

namespace {
using eprosima::fastrtps::types::ReturnCode_t;

void handshake_and_native_wait() {
    dmw::impl::WaitSetWake wake;
    eprosima::fastdds::dds::WaitSet native;
    assert(native.attach_condition(*wake.control_condition) == ReturnCode_t::RETCODE_OK);
    const auto old = wake.generation.load();
    assert(wake.notify());
    assert(!wake.clear_if_unchanged(old));
    assert(wake.control_condition->get_trigger_value());

    // A trigger before wait entry remains visible to the native wait owner.
    eprosima::fastdds::dds::ConditionSeq active;
    assert(native.wait(active, {1, 0}) == ReturnCode_t::RETCODE_OK);
    assert(active.size() == 1 && active.front() == wake.control_condition.get());
    assert(wake.clear_if_unchanged(wake.generation.load()));
    assert(!wake.control_condition->get_trigger_value());

    // Competing clear and trigger can linearize in either order, but a clear
    // for an older observation must never consume the subsequent trigger.
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        const auto observed = wake.generation.load();
        std::promise<void> start;
        auto released = start.get_future().share();
        std::thread notifier([&] {
            released.wait();
            wake.wake();
        });
        start.set_value();
        (void)wake.clear_if_unchanged(observed);
        notifier.join();
        assert(wake.generation.load() == observed + 1);
        assert(wake.control_condition->get_trigger_value());
    }
    assert(wake.clear_if_unchanged(wake.generation.load()));

    wake.generation.store(std::numeric_limits<std::uint64_t>::max() - 1);
    assert(wake.notify());
    assert(wake.generation.load() == std::numeric_limits<std::uint64_t>::max());
    assert(wake.clear_if_unchanged(wake.generation.load()));
    auto waiter = std::async(std::launch::async, [&] {
        eprosima::fastdds::dds::ConditionSeq ready;
        return native.wait(ready, {1, 0});
    });
    const auto exhausted = wake.notify();
    assert(!exhausted && exhausted.error().code() == dmw::ErrorCode::ResourceExhausted);
    assert(waiter.get() == ReturnCode_t::RETCODE_OK);
    assert(!wake.clear_if_unchanged(wake.generation.load()));
    assert(wake.generation.load() == std::numeric_limits<std::uint64_t>::max());
    assert(!wake.replace(native));
    wake.stop();
    assert(wake.detach(native));
    const auto stopped = wake.notify();
    assert(!stopped && stopped.error().code() == dmw::ErrorCode::ParentDestroyed);
}

void callback_failures_and_candidate_retention() {
    dmw::impl::WaitSetWake wake;
    dmw_test_wake_fault(1);
    wake.wake();  // Must not allocate Error or throw through a callback.
    assert(wake.broken.load());
    auto failed = wake.notify();
    assert(!failed && failed.error().code() == dmw::ErrorCode::DDSError);
    dmw_test_wake_fault(2);
    wake.wake();
    assert(wake.allocation_failed.load());
    bool threw = false;
    try {
        (void)wake.notify();
    } catch (const std::bad_alloc&) {
        threw = true;
    }
    assert(threw);
    assert(!wake.clear_if_unchanged(wake.generation.load()));
    dmw_test_wake_fault(0);

    for (const auto fault : {3U, 4U}) {
        dmw::impl::WaitSetWake repairing;
        eprosima::fastdds::dds::WaitSet native;
        assert(native.attach_condition(*repairing.control_condition) == ReturnCode_t::RETCODE_OK);
        dmw_test_wake_fault(fault);
        threw = false;
        bool replaced = false;
        try {
            replaced = repairing.replace(native);
        } catch (const std::bad_alloc&) {
            threw = true;
        }
        assert(!replaced && threw == (fault == 3));
        assert(repairing.repair_failed.load());
        dmw_test_wake_fault(0);
        eprosima::fastdds::dds::ConditionSeq retained;
        assert(native.get_conditions(retained) == ReturnCode_t::RETCODE_OK);
        assert(retained.size() == 1 && retained.front() != repairing.control_condition.get());
        // Access through the native attachment catches premature destruction
        // of a candidate after an indeterminate attach, including under ASan.
        assert(!retained.front()->get_trigger_value());
        assert(!repairing.replace(native));
        repairing.stop();
    }
}
}  // namespace

int main() {
    handshake_and_native_wait();
    callback_failures_and_candidate_retention();
    dmw::impl::next_wait_set_id.store(std::numeric_limits<std::uint64_t>::max());
    assert(dmw::impl::allocate_wait_set_id() == std::numeric_limits<std::uint64_t>::max());
    for (unsigned attempt = 0; attempt < 3; ++attempt)
        assert(dmw::impl::allocate_wait_set_id() == 0);
}
