#include <atomic>
#include <cassert>
#include <chrono>
#include <future>
#include <memory>

#include "impl/discovery_graph.hpp"
#include "impl/event_parent_state.hpp"
#include "impl/request.hpp"

namespace {
using namespace std::chrono_literals;

struct Barrier {
    std::promise<void> entered;
    std::promise<void> resume;
    std::shared_future<void> released{resume.get_future().share()};
    std::atomic<bool> first{true};
    void block() {
        if (!first.exchange(false))
            return;
        entered.set_value();
        released.wait();
    }
};

template <class Close> void verify_drain(Barrier &barrier, Close close) {
    assert(barrier.entered.get_future().wait_for(2s) == std::future_status::ready);
    std::promise<void> started;
    auto pending = std::async(std::launch::async, [&] {
        started.set_value();
        close();
    });
    started.get_future().wait();
    const auto held = pending.wait_for(50ms);
    barrier.resume.set_value();
    assert(pending.wait_for(2s) == std::future_status::ready);
    pending.get();
    assert(held == std::future_status::timeout);
}

struct BlockingWake final : dmw::impl::WaitSetNotification {
    Barrier barrier;
    void wake() noexcept override { barrier.block(); }
    dmw::Result<void> notify() override {
        wake();
        return dmw::Result<void>::success();
    }
};
} // namespace

int main() {
    // The actual discovery callback stays admitted while its internal Graph
    // observer is blocked. close cannot release its backing early.
    auto discovery_context = std::make_shared<dmw::impl::Context>(
        nullptr, nullptr, nullptr, nullptr, 0, dmw::RuntimeMode::DDS);
    auto graph = std::make_shared<dmw::impl::DiscoveryGraph>();
    Barrier discovery;
    auto subscription = graph->subscribe([&](std::uint64_t) { discovery.block(); });
    dmw::impl::DiscoveryListener listener(graph);
    listener.activate();
    listener.bind_owner(discovery_context.get());
    eprosima::fastrtps::rtps::ParticipantProxyData data({});
    auto callback = std::async(std::launch::async, [&] {
        listener.on_participant_discovery(nullptr,
                                          eprosima::fastrtps::rtps::ParticipantDiscoveryInfo(data));
    });
    verify_drain(discovery, [&] { discovery_context->shutdown(); });
    callback.get();
    const auto revision = graph->view().revision;
    data.m_guid.guidPrefix.value[0] = 42;
    listener.on_participant_discovery(nullptr,
                                      eprosima::fastrtps::rtps::ParticipantDiscoveryInfo(data));
    assert(graph->view().revision == revision);
    listener.close_and_drain();

    // Exercise the Event listener's separate callback counter through the real
    // status callback and wake path, without native middleware threads.
    auto context = std::make_shared<dmw::impl::Context>(nullptr, nullptr, nullptr, nullptr, 0,
                                                        dmw::RuntimeMode::DDS);
    auto source = std::make_shared<dmw::impl::EventParentState>(context);
    auto *writer_listener = source->prepare_writer_listener();
    auto event = std::make_shared<dmw::GuardConditionState>(context);
    auto wake = std::make_shared<BlockingWake>();
    event->set_wake_target(wake);
    assert(source->register_event(dmw::EventType::OfferedDeadlineMissed, event));
    eprosima::fastdds::dds::OfferedDeadlineMissedStatus status;
    status.total_count = 1;
    status.total_count_change = 1;
    auto event_callback = std::async(
        std::launch::async, [&] { writer_listener->on_offered_deadline_missed(nullptr, status); });
    verify_drain(wake->barrier, [&] { source->drain_listeners(); });
    event_callback.get();
    const auto generation = source->snapshot(dmw::EventType::OfferedDeadlineMissed).generation;
    writer_listener->on_offered_deadline_missed(nullptr, status);
    assert(source->snapshot(dmw::EventType::OfferedDeadlineMissed).generation == generation);
    source->close();

    auto after_shutdown = std::make_shared<dmw::impl::EventParentState>(context);
    auto *rejected_listener = after_shutdown->prepare_writer_listener();
    context->shutdown();
    rejected_listener->on_offered_deadline_missed(nullptr, status);
    assert(after_shutdown->snapshot(dmw::EventType::OfferedDeadlineMissed).generation == 0);
    after_shutdown->drain_listeners();
    after_shutdown->close();

    // Service/Action constituents use this existing gate. A held guard must
    // keep concurrent cleanup pending; all later admission is rejected.
    dmw::impl::CallbackInFlightGate gate;
    Barrier service;
    auto service_callback = std::async(std::launch::async, [&] {
        auto admitted = gate.enter();
        assert(admitted);
        service.block();
    });
    verify_drain(service, [&] { gate.close_and_drain(); });
    service_callback.get();
    assert(!gate.enter());
    gate.close_and_drain();
}
