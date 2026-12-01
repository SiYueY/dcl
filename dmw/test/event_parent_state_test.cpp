#include <atomic>
#include <cassert>
#include <limits>
#include <memory>

#include "impl/event_parent_state.hpp"

namespace {
class CountingWake final : public dmw::impl::WaitSetNotification,
                           public std::enable_shared_from_this<CountingWake> {
public:
    std::atomic<std::size_t> count{0};
    std::weak_ptr<dmw::GuardConditionState> guard;
    void wake() noexcept override {
        ++count;
        // A notifier must release the waitable-local lock before calling the
        // target. Re-entering its binding lock makes that ordering observable.
        if (auto state = guard.lock()) state->set_wake_target(shared_from_this());
    }
    dmw::Result<void> notify() override {
        wake();
        return dmw::Result<void>::success();
    }
};
}  // namespace

int main() {
    auto context = std::make_shared<dmw::impl::Context>(
        nullptr, nullptr, nullptr, nullptr, 0U, dmw::RuntimeMode::DDS);
    auto source = std::make_shared<dmw::impl::EventParentState>(context);

    const auto initial = source->snapshot(dmw::EventType::RequestedDeadlineMissed);
    assert(initial.generation == 0);
    assert(std::get<dmw::DeadlineMissedInfo>(initial.info).total_count_change == 0);

    auto event = std::make_shared<dmw::GuardConditionState>(context);
    auto target = std::make_shared<CountingWake>();
    target->guard = event;
    auto& wake_count = target->count;
    event->set_wake_target(target);
    const auto registration =
        source->register_event(dmw::EventType::RequestedIncompatibleQos, event);
    assert(registration != 0);
    assert(source->event_registration_count() == 1);

    source->update(
        dmw::EventType::RequestedIncompatibleQos,
        dmw::IncompatibleQosInfo{1, 1, dmw::QosPolicyKind::Reliability});
    assert(event->is_pending());
    assert(wake_count.load() == 1);
    const auto incompatible = source->snapshot(dmw::EventType::RequestedIncompatibleQos);
    assert(
        std::get<dmw::IncompatibleQosInfo>(incompatible.info).last_policy_kind ==
        dmw::QosPolicyKind::Reliability);
    event->clear_pending();
    source->unregister_event(registration);
    assert(source->event_registration_count() == 0);

    // Cumulative delta arithmetic saturates in int64_t instead of overflowing.
    constexpr auto kMaxI64 = std::numeric_limits<std::int64_t>::max();
    source->update(dmw::EventType::MessageLost, dmw::MessageLostInfo{kMaxI64, kMaxI64 - 2});
    source->update(dmw::EventType::MessageLost, dmw::MessageLostInfo{kMaxI64, 10});
    const auto saturated = source->snapshot(dmw::EventType::MessageLost);
    assert(std::get<dmw::MessageLostInfo>(saturated.info).total_count == kMaxI64);
    assert(std::get<dmw::MessageLostInfo>(saturated.info).total_count_change == kMaxI64);

    source->update(dmw::EventType::RequestedDeadlineMissed, dmw::DeadlineMissedInfo{3, 3});
    source->update(dmw::EventType::RequestedDeadlineMissed, dmw::DeadlineMissedInfo{5, 2});
    const auto deadline = source->snapshot(dmw::EventType::RequestedDeadlineMissed);
    const auto& deadline_info = std::get<dmw::DeadlineMissedInfo>(deadline.info);
    assert(deadline.generation == 2);
    assert(deadline_info.total_count == 5);
    assert(deadline_info.total_count_change == 5);

    source->update(dmw::EventType::LivelinessChanged, dmw::LivelinessChangedInfo{3, 1, 3, 1});
    source->update(dmw::EventType::LivelinessChanged, dmw::LivelinessChangedInfo{2, 2, -1, 1});
    const auto liveliness = source->snapshot(dmw::EventType::LivelinessChanged);
    const auto& liveliness_info = std::get<dmw::LivelinessChangedInfo>(liveliness.info);
    assert(liveliness_info.alive_count == 2);
    assert(liveliness_info.not_alive_count == 2);
    assert(liveliness_info.alive_count_change == 2);
    assert(liveliness_info.not_alive_count_change == 2);

    const auto deadline_registration =
        source->register_event(dmw::EventType::RequestedDeadlineMissed, event);
    assert(deadline_registration != 0);
    // A native update between a take snapshot and its acknowledgement must
    // stay pending. Clearing unconditionally would lose the later event wake.
    source->update(dmw::EventType::RequestedDeadlineMissed, dmw::DeadlineMissedInfo{6, 1});
    const auto consumed = source->snapshot(dmw::EventType::RequestedDeadlineMissed);
    source->update(dmw::EventType::RequestedDeadlineMissed, dmw::DeadlineMissedInfo{7, 1});
    source->clear_pending_if_current(
        dmw::EventType::RequestedDeadlineMissed, consumed.generation, *event);
    assert(event->is_pending());
    const auto latest = source->snapshot(dmw::EventType::RequestedDeadlineMissed);
    source->clear_pending_if_current(
        dmw::EventType::RequestedDeadlineMissed, latest.generation, *event);
    assert(!event->is_pending());

    source->close();
    assert(!source->alive.load());
    return 0;
}
