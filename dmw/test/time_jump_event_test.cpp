#include <cassert>
#include <chrono>
#include <future>
#include <limits>
#include <thread>

#include "dmw/clock.hpp"
#include "dmw/context.hpp"
#include "dmw/error.hpp"
#include "dmw/event_info.hpp"
#include "dmw/node.hpp"
#include "dmw/time_jump_event.hpp"
#include "dmw/timer.hpp"
#include "dmw/wait_set.hpp"
#include "impl/clock_impl.hpp"

namespace {

using namespace std::chrono_literals;

void test_dds_node_ros_clock_and_jump_event() {
    dmw::ContextOptions options;
    options.domain_id = 188;
    options.runtime_mode = dmw::RuntimeMode::DDS;
    auto context = dmw::Context::create(options);
    assert(context);

    auto node = context.value()->create_node(dmw::NodeOptions{"clock_node"});
    assert(node);

    // Before override activation, prepare_ros_time_update fails with InvalidState.
    const auto not_active = node.value()->prepare_ros_time_update();
    assert(!not_active && not_active.error().code() == dmw::ErrorCode::InvalidState);

    auto facade1 = node.value()->ros_clock();
    auto facade2 = node.value()->ros_clock();
    assert(facade1 && facade2);
    assert(facade1.value()->type() == dmw::ClockType::Ros);
    assert(!facade1.value()->ros_time_override_enabled().value());

    // Pre-creation history is not replayed.
    auto event1 = node.value()->create_time_jump_event();
    assert(event1);

    dmw::TimeJumpInfo sentinel{
        dmw::TimeJumpKind::Backward, {99, dmw::ClockType::Ros}, {88, dmw::ClockType::Ros}, 77, 66};
    const auto empty_take = event1.value()->take(sentinel);
    assert(empty_take && !empty_take.value());
    assert(sentinel.revision == 77 && sentinel.skipped == 66);

    auto wait_set = context.value()->create_wait_set();
    assert(wait_set);
    const auto reg = wait_set.value()->add(*event1.value());
    assert(reg && reg.value().kind() == dmw::WaitableKind::TimeJumpEvent);
    // Member operator== and non-member operator!= contract (Appendix A.16).
    const auto same = reg.value();
    assert(reg.value().operator==(same));
    assert(!(reg.value() != same));
    assert(reg.value() != dmw::WaitableRegistration{});

    const auto poll_before = wait_set.value()->wait(dmw::WaitTimeout::poll());
    assert(poll_before && poll_before.value().status() == dmw::WaitStatus::Timeout);

    // Activate override via DDS-mode manual facade; shares Node backing.
    assert(facade1.value()->enable_ros_time_override(true));
    assert(facade2.value()->ros_time_override_enabled().value());

    // WaitSet reports readiness without consuming TimeJumpEvent.
    const auto ready1 = wait_set.value()->wait(dmw::WaitTimeout::poll());
    assert(ready1 && ready1.value().status() == dmw::WaitStatus::Ready);
    assert(ready1.value().ready().size() == 1);
    assert(ready1.value().ready().front().kind == dmw::WaitableKind::TimeJumpEvent);
    assert(ready1.value().ready().front().detail_mask == dmw::kWaitableReadyBit);
    const auto ready2 = wait_set.value()->wait(dmw::WaitTimeout::poll());
    assert(ready2 && ready2.value().status() == dmw::WaitStatus::Ready);

    dmw::TimeJumpInfo info{};
    const auto taken1 = event1.value()->take(info);
    assert(taken1 && taken1.value());
    assert(info.kind == dmw::TimeJumpKind::Activated);
    assert(info.current.nanoseconds == 0 && info.current.clock_type == dmw::ClockType::Ros);
    assert(info.revision == 1 && info.skipped == 0);

    // After take, WaitSet is no longer ready.
    const auto poll_after = wait_set.value()->wait(dmw::WaitTimeout::poll());
    assert(poll_after && poll_after.value().status() == dmw::WaitStatus::Timeout);

    // Create a second independent cursor after activation; it must not replay revision 1.
    auto event2 = node.value()->create_time_jump_event();
    assert(event2);
    const auto event2_empty = event2.value()->take(info);
    assert(event2_empty && !event2_empty.value());

    // Token-gated ROS time updates.
    auto token = node.value()->prepare_ros_time_update();
    assert(token);

    // Reject invalid clock type, negative nanoseconds, or default/wrong token.
    const auto bad_type = node.value()->update_ros_time(
        token.value(), dmw::TimePoint{100, dmw::ClockType::Steady});
    assert(!bad_type && bad_type.error().code() == dmw::ErrorCode::InvalidArgument);
    const auto bad_neg =
        node.value()->update_ros_time(token.value(), dmw::TimePoint{-1, dmw::ClockType::Ros});
    assert(!bad_neg && bad_neg.error().code() == dmw::ErrorCode::InvalidArgument);
    const auto bad_token = node.value()->update_ros_time(
        dmw::ClockUpdateToken{}, dmw::TimePoint{100, dmw::ClockType::Ros});
    assert(!bad_token && bad_token.error().code() == dmw::ErrorCode::InvalidArgument);

    // Initial zero sample initializes clock without fabricating a zero-delta jump.
    assert(node.value()->update_ros_time(token.value(), dmw::TimePoint{0, dmw::ClockType::Ros}));
    assert(!event1.value()->take(info).value());
    // Duplicate same value is a no-op.
    assert(node.value()->update_ros_time(token.value(), dmw::TimePoint{0, dmw::ClockType::Ros}));
    assert(!event1.value()->take(info).value());

    // Multiple updates coalesce with accurate skipped count on bounded latest-state cursor.
    auto blocking_wait = std::async(
        std::launch::async, [&] { return wait_set.value()->wait(dmw::WaitTimeout::finite(2s).value()); });
    std::this_thread::sleep_for(20ms);
    assert(node.value()->update_ros_time(token.value(), dmw::TimePoint{1000, dmw::ClockType::Ros}));
    const auto woken = blocking_wait.get();
    assert(woken && woken.value().status() == dmw::WaitStatus::Ready);

    // Add two more jumps before consuming: forward 1000->5000, then backward 5000->2000.
    assert(node.value()->update_ros_time(token.value(), dmw::TimePoint{5000, dmw::ClockType::Ros}));
    assert(node.value()->update_ros_time(token.value(), dmw::TimePoint{2000, dmw::ClockType::Ros}));

    // Same value does not increment revision.
    assert(node.value()->update_ros_time(token.value(), dmw::TimePoint{2000, dmw::ClockType::Ros}));

    assert(event1.value()->take(info).value());
    assert(info.kind == dmw::TimeJumpKind::Backward);
    assert(info.previous.nanoseconds == 5000);
    assert(info.current.nanoseconds == 2000);
    assert(info.revision == 4);
    assert(info.skipped == 2);

    // Independent cursor event2 observes the same coalesced latest jump independently.
    dmw::TimeJumpInfo info2{};
    assert(event2.value()->take(info2).value());
    assert(info2.kind == dmw::TimeJumpKind::Backward);
    assert(info2.revision == 4 && info2.skipped == 2);

    // Deactivation invalidates previously prepared token (Interrupted) and records Deactivated jump.
    assert(facade1.value()->enable_ros_time_override(false));
    const auto stale_after_deactivate =
        node.value()->update_ros_time(token.value(), dmw::TimePoint{3000, dmw::ClockType::Ros});
    assert(!stale_after_deactivate &&
           stale_after_deactivate.error().code() == dmw::ErrorCode::Interrupted);
    assert(event1.value()->take(info).value());
    assert(info.kind == dmw::TimeJumpKind::Deactivated);
    assert(info.previous.nanoseconds == 2000);
    assert(info.revision == 5 && info.skipped == 0);

    // Re-activation still rejects old token from previous activation generation.
    assert(facade1.value()->enable_ros_time_override(true));
    const auto stale_after_reactivate =
        node.value()->update_ros_time(token.value(), dmw::TimePoint{3000, dmw::ClockType::Ros});
    assert(!stale_after_reactivate &&
           stale_after_reactivate.error().code() == dmw::ErrorCode::Interrupted);

    auto fresh_token = node.value()->prepare_ros_time_update();
    assert(fresh_token);

    // Destroying parent Node auto-detaches WaitSet registration and returns ParentDestroyed on take.
    node.value().reset();
    const auto stale_reg = wait_set.value()->remove(reg.value());
    assert(!stale_reg && stale_reg.error().code() == dmw::ErrorCode::NotRegistered);
    dmw::TimeJumpInfo closed_sentinel{
        dmw::TimeJumpKind::Forward, {1, dmw::ClockType::Ros}, {2, dmw::ClockType::Ros}, 3, 4};
    const auto after_node_destroy = event1.value()->take(closed_sentinel);
    assert(!after_node_destroy &&
           after_node_destroy.error().code() == dmw::ErrorCode::ParentDestroyed);
    assert(closed_sentinel.revision == 3 && closed_sentinel.skipped == 4);

    // Context shutdown takes precedence on subsequent take.
    assert(context.value()->shutdown());
    const auto after_shutdown = event1.value()->take(closed_sentinel);
    assert(!after_shutdown && after_shutdown.error().code() == dmw::ErrorCode::ContextShutdown);
}

void test_ros2_node_rejects_manual_ros_clock_mutation() {
    dmw::ContextOptions options;
    options.domain_id = 189;
    options.runtime_mode = dmw::RuntimeMode::ROS2;
    auto context = dmw::Context::create(options);
    assert(context);

    auto node = context.value()->create_node(dmw::NodeOptions{"ros2_clock_node"});
    assert(node);
    auto clock = node.value()->ros_clock();
    assert(clock);
    assert(clock.value()->type() == dmw::ClockType::Ros);
    assert(!clock.value()->ros_time_override_enabled().value());

    const auto manual_enable = clock.value()->enable_ros_time_override(true);
    assert(!manual_enable && manual_enable.error().code() == dmw::ErrorCode::Unsupported);
    const auto manual_set = clock.value()->set_ros_time(dmw::TimePoint{42, dmw::ClockType::Ros});
    assert(!manual_set && manual_set.error().code() == dmw::ErrorCode::Unsupported);

    // Independent Context ROS clock remains manually controllable in ROS2 mode.
    auto independent = context.value()->create_clock(dmw::ClockType::Ros);
    assert(independent);
    assert(independent.value()->enable_ros_time_override(true));
    assert(independent.value()->set_ros_time(dmw::TimePoint{42, dmw::ClockType::Ros}));
    assert(independent.value()->now().value().nanoseconds == 42);
}

void test_node_cross_token_rejection() {
    dmw::ContextOptions options;
    options.domain_id = 190;
    options.runtime_mode = dmw::RuntimeMode::DDS;
    auto context = dmw::Context::create(options);
    assert(context);
    auto node_a = context.value()->create_node(dmw::NodeOptions{"node_a"});
    auto node_b = context.value()->create_node(dmw::NodeOptions{"node_b"});
    assert(node_a && node_b);
    auto clock_a = node_a.value()->ros_clock();
    auto clock_b = node_b.value()->ros_clock();
    assert(clock_a && clock_b);
    assert(clock_a.value()->enable_ros_time_override(true));
    assert(clock_b.value()->enable_ros_time_override(true));
    auto token_a = node_a.value()->prepare_ros_time_update();
    assert(token_a);
    const auto wrong_node =
        node_b.value()->update_ros_time(token_a.value(), dmw::TimePoint{10, dmw::ClockType::Ros});
    assert(!wrong_node && wrong_node.error().code() == dmw::ErrorCode::InvalidArgument);
}

}  // namespace

int main() {
    test_dds_node_ros_clock_and_jump_event();
    test_ros2_node_rejects_manual_ros_clock_mutation();
    test_node_cross_token_rejection();
    return 0;
}
