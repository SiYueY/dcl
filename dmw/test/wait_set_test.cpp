#include <cassert>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <memory>
#include <thread>
#include <cstring>
#include <functional>
#include <string>
#include <typeindex>

#include "fastdds/dds/topic/TopicDataType.hpp"
#include "dmw/context.hpp"
#include "dmw/client.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "dmw/guard_condition.hpp"
#include "dmw/publisher.hpp"
#include "dmw/server.hpp"
#include "dmw/service_type.hpp"
#include "dmw/subscriber.hpp"
#include "dmw/wait_set.hpp"

extern "C" void dmw_test_wake_fault(unsigned value) noexcept;

namespace {

using namespace std::chrono_literals;

class IntTopicDataType final : public eprosima::fastdds::dds::TopicDataType {
public:
    IntTopicDataType() {
        m_typeSize = sizeof(int);
        setName("dmw.test.WaitSetTopologyInt");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        payload->length = sizeof(int);
        std::memcpy(payload->data, data, sizeof(int));
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        if (payload->length != sizeof(int)) return false;
        std::memcpy(data, payload->data, sizeof(int));
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return [] { return static_cast<std::uint32_t>(sizeof(int)); };
    }
    void* createData() override { return new int(0); }
    void deleteData(void* data) override { delete static_cast<int*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

template <typename Predicate>
bool wait_until(Predicate&& predicate) {
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (predicate()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return false;
}

void assert_ready_for(
    std::future<dmw::Result<dmw::WaitResult>>& result,
    const dmw::WaitableRegistration& registration) {
    assert(result.wait_for(2s) == std::future_status::ready);
    auto wait_result = result.get();
    assert(wait_result);
    assert(wait_result.value().status() == dmw::WaitStatus::Ready);
    assert(wait_result.value().ready().size() == 1);
    assert(wait_result.value().ready().front().registration == registration);
}

void native_events(dmw::Context& context, dmw::Node& node, const dmw::MessageType& type) {
    dmw::Qos qos;
    assert(qos.set_deadline(dmw::QosDuration::finite(20ms).value()));
    auto publisher = node.create_publisher(type, "/wait_set_native_event", qos);
    auto subscriber = node.create_subscriber(type, "/wait_set_native_event", qos);
    assert(publisher && subscriber);
    auto first = publisher.value()->create_event(dmw::EventType::OfferedDeadlineMissed);
    auto second = publisher.value()->create_event(dmw::EventType::OfferedDeadlineMissed);
    auto received = subscriber.value()->create_event(dmw::EventType::RequestedDeadlineMissed);
    auto wait_set = context.create_wait_set();
    assert(first && second && received && wait_set);
    const auto first_token = wait_set.value()->add(*first.value());
    const auto second_token = wait_set.value()->add(*second.value());
    const auto received_token = wait_set.value()->add(*received.value());
    assert(first_token && second_token && received_token);
    assert(wait_until([&] {
        auto readers = publisher.value()->matched_subscriber_count();
        auto writers = subscriber.value()->matched_publisher_count();
        return readers && readers.value() != 0 && writers && writers.value() != 0;
    }));
    const int sample = 42;
    assert(publisher.value()->write(&sample));
    bool observed[3]{};
    const auto limit = std::chrono::steady_clock::now() + 2s;
    while ((!observed[0] || !observed[1] || !observed[2]) &&
           std::chrono::steady_clock::now() < limit) {
        const auto ready = wait_set.value()->wait(dmw::WaitTimeout::finite(100ms).value());
        assert(ready);
        for (const auto& item : ready.value().ready()) {
            dmw::Event* event = nullptr;
            unsigned index = 0;
            if (item.registration == first_token.value()) {
                event = first.value().get();
                index = 0;
            }
            if (item.registration == second_token.value()) {
                event = second.value().get();
                index = 1;
            }
            if (item.registration == received_token.value()) {
                event = received.value().get();
                index = 2;
            }
            assert(event);
            dmw::EventInfo info;
            const auto taken = event->take(info);
            assert(taken && taken.value());
            const auto& deadline = std::get<dmw::DeadlineMissedInfo>(info);
            assert(deadline.total_count > 0 && deadline.total_count_change > 0);
            observed[index] = true;
        }
    }
    assert(observed[0] && observed[1] && observed[2]);
    publisher.value().reset();
    subscriber.value().reset();
    dmw::EventInfo sentinel = dmw::MessageLostInfo{123, 45};
    const auto after_close = first.value()->take(sentinel);
    assert(!after_close && after_close.error().code() == dmw::ErrorCode::ParentDestroyed);
    assert(std::get<dmw::MessageLostInfo>(sentinel).total_count == 123);
    const auto stale = wait_set.value()->remove(received_token.value());
    assert(!stale && stale.error().code() == dmw::ErrorCode::NotRegistered);
    const auto empty = wait_set.value()->wait(dmw::WaitTimeout::poll());
    assert(empty && empty.value().status() == dmw::WaitStatus::Timeout);
}

void detach_fault(unsigned mode) {
    dmw::ContextOptions options;
    options.domain_id = 186;
    auto context = dmw::Context::create(options);
    assert(context);
    auto node = context.value()->create_node(dmw::NodeOptions{"detach_fault"});
    auto type = dmw::fastdds::create_message_type<IntTopicDataType, int>();
    assert(node && type);
    auto reader = node.value()->create_subscriber(type.value(), "/detach_fault", dmw::Qos{});
    auto waiter = context.value()->create_wait_set();
    assert(reader && waiter);
    auto token = waiter.value()->add(*reader.value());
    assert(token);
    auto active = std::async(
        std::launch::async, [&] { return waiter.value()->wait(dmw::WaitTimeout::infinite()); });
    dmw_test_wake_fault(mode);
    const auto removed = waiter.value()->remove(token.value());
    assert(!removed && removed.error().code() == dmw::ErrorCode::DDSError);
    assert(active.wait_for(2s) == std::future_status::ready);
    const auto failed = active.get();
    assert(!failed && failed.error().code() == dmw::ErrorCode::DDSError);
    // Closing the reader cannot delete native memory behind an unconfirmed
    // condition reference. It transfers the whole native root to its safety
    // owner and closes admission instead of releasing the uncertain reader.
    reader.value().reset();
    const auto outcome = context.value()->shutdown_info();
    assert(outcome.state == dmw::ShutdownState::FaultRetained);
    assert(outcome.retained_native_roots == 1);
    assert(outcome.first_error && outcome.first_error->code() == dmw::ErrorCode::DDSError);
    assert(!context.value()->create_clock(dmw::ClockType::Steady));
    waiter.value().reset();
    node.value().reset();
    assert(!context.value()->shutdown());
    assert(!context.value()->finalize());
    context.value().reset();
    // Deliberate process-lifetime native quarantine is inspected above;
    // no global DDS teardown is allowed to reclaim its retained references.
    std::_Exit(EXIT_SUCCESS);
}

}  // namespace

int main(int argc, char** argv) {
    if (std::getenv("DMW_ENABLE_DDS_INTEGRATION") == nullptr) return 0;
    if (argc == 2) {
        const auto mode = static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10));
        assert(mode >= 5 && mode <= 8);
        detach_fault(mode);
    }

    dmw::ContextOptions options;
    options.participant_name = "dmw-wait-set-test";
    auto context = dmw::Context::create(options);
    assert(context);

    auto wait_set = context.value()->create_wait_set();
    auto guard = context.value()->create_guard_condition();
    assert(wait_set);
    assert(guard);
    auto registration = wait_set.value()->add(*guard.value());
    assert(registration);

    auto guard_wait = std::async(
        std::launch::async, [&] { return wait_set.value()->wait(dmw::WaitTimeout::infinite()); });
    std::this_thread::sleep_for(20ms);
    assert(guard.value()->trigger());
    assert_ready_for(guard_wait, registration.value());

    // A public timeout can be much larger than Fast DDS Duration_t.  The
    // implementation must preserve the absolute deadline and clamp only the
    // individual native wait slice instead of narrowing int32 seconds.
    const auto huge_timeout = dmw::WaitTimeout::finite(std::chrono::nanoseconds::max());
    assert(huge_timeout);
    auto huge_wait = std::async(
        std::launch::async, [&] { return wait_set.value()->wait(huge_timeout.value()); });
    std::this_thread::sleep_for(20ms);
    assert(guard.value()->trigger());
    assert_ready_for(huge_wait, registration.value());

    // A WaitSet blocks while empty. Adding a waitable and triggering it must
    // wake that wait without requiring a polling interval.
    auto topology_wait_set = context.value()->create_wait_set();
    auto topology_guard = context.value()->create_guard_condition();
    assert(topology_wait_set);
    assert(topology_guard);
    auto topology_wait = std::async(std::launch::async, [&] {
        return topology_wait_set.value()->wait(dmw::WaitTimeout::infinite());
    });
    std::this_thread::sleep_for(20ms);
    auto topology_registration = topology_wait_set.value()->add(*topology_guard.value());
    assert(topology_registration);
    assert(topology_guard.value()->trigger());
    assert_ready_for(topology_wait, topology_registration.value());

    // Repeatedly add a real reader while another thread is in an infinite
    // native wait.  The add must hand off the control wake to native topology
    // reconciliation, then the first sample must wake the original wait.
    auto type = dmw::fastdds::create_message_type<IntTopicDataType, int>();
    assert(type);
    auto node = context.value()->create_node(dmw::NodeOptions{"wait_set_topology"});
    assert(node);
    native_events(*context.value(), *node.value(), type.value());
    // An attach may mutate the native WaitSet before returning an error or
    // throwing. Rollback must conclusively detach before dropping ownership;
    // a retry on the same reader must not inherit an orphaned condition.
    for (const unsigned fault : {3U, 4U}) {
        auto fault_reader = node.value()->create_subscriber(
            type.value(), "/dmw_wait_set_attach_rollback_" + std::to_string(fault), dmw::Qos{});
        auto fault_wait_set = context.value()->create_wait_set();
        assert(fault_reader && fault_wait_set);
        dmw_test_wake_fault(fault);
        auto failed = fault_wait_set.value()->add(*fault_reader.value());
        dmw_test_wake_fault(0);
        assert(!failed && failed.error().code() == dmw::ErrorCode::DDSError);
        auto retried = fault_wait_set.value()->add(*fault_reader.value());
        assert(retried);
        assert(fault_wait_set.value()->remove(retried.value()));
    }
    for (int iteration = 0; iteration < 32; ++iteration) {
        const auto topic = "/dmw_wait_set_topology_" + std::to_string(iteration);
        auto publisher = node.value()->create_publisher(type.value(), topic, dmw::Qos{});
        auto subscriber = node.value()->create_subscriber(type.value(), topic, dmw::Qos{});
        auto reader_wait_set = context.value()->create_wait_set();
        assert(publisher && subscriber && reader_wait_set);
        const auto publisher_qos = publisher.value()->actual_qos();
        const auto subscriber_qos = subscriber.value()->actual_qos();
        assert(publisher_qos && subscriber_qos);
        const auto automatic_liveliness = publisher.value()->assert_liveliness();
        assert(!automatic_liveliness);
        assert(automatic_liveliness.error().code() == dmw::ErrorCode::InvalidState);
        assert(wait_until([&] {
            const auto matched = publisher.value()->matched_subscriber_count();
            return matched && matched.value() != 0;
        }));
        auto reader_wait = std::async(std::launch::async, [&] {
            return reader_wait_set.value()->wait(dmw::WaitTimeout::infinite());
        });
        std::this_thread::sleep_for(20ms);
        auto reader_registration = reader_wait_set.value()->add(*subscriber.value());
        assert(reader_registration);
        const int value = iteration;
        assert(publisher.value()->write(&value));
        assert_ready_for(reader_wait, reader_registration.value());
        assert(reader_wait_set.value()->remove(reader_registration.value()));
    }

    // A reader may close itself while another thread is blocked in an
    // infinite wait.  Its auto-detach must reconcile the native topology;
    // the remaining guard must still be able to wake that same wait.
    auto closing_publisher =
        node.value()->create_publisher(type.value(), "/dmw_wait_set_close_reader", dmw::Qos{});
    auto closing_subscriber =
        node.value()->create_subscriber(type.value(), "/dmw_wait_set_close_reader", dmw::Qos{});
    auto closing_wait_set = context.value()->create_wait_set();
    auto closing_guard = context.value()->create_guard_condition();
    assert(closing_publisher && closing_subscriber && closing_wait_set && closing_guard);
    const auto closing_guard_token = closing_wait_set.value()->add(*closing_guard.value());
    const auto closing_reader_token = closing_wait_set.value()->add(*closing_subscriber.value());
    assert(closing_guard_token && closing_reader_token);
    auto closing_wait = std::async(std::launch::async, [&] {
        return closing_wait_set.value()->wait(dmw::WaitTimeout::infinite());
    });
    std::this_thread::sleep_for(20ms);
    closing_subscriber.value().reset();
    assert(closing_guard.value()->trigger());
    assert_ready_for(closing_wait, closing_guard_token.value());
    const auto stale_closing_reader =
        closing_wait_set.value()->remove(closing_reader_token.value());
    assert(!stale_closing_reader);
    assert(stale_closing_reader.error().code() == dmw::ErrorCode::NotRegistered);

    // Client and Server readers use the same native reconciliation path as a
    // Subscriber.  Exercise both add and remove while an infinite wait owns
    // the native WaitSet, using a guard solely to complete the wait.
    const dmw::ServiceType service_type(type.value(), type.value());
    auto client = node.value()->create_client(service_type, "wait_set_client", dmw::Qos{});
    auto server = node.value()->create_server(service_type, "wait_set_server", dmw::Qos{});
    assert(client && server);
    assert(client.value()->request_actual_qos());
    assert(client.value()->response_actual_qos());
    assert(server.value()->request_actual_qos());
    assert(server.value()->response_actual_qos());
    for (int iteration = 0; iteration < 8; ++iteration) {
        auto endpoint_wait_set = context.value()->create_wait_set();
        auto endpoint_guard = context.value()->create_guard_condition();
        assert(endpoint_wait_set && endpoint_guard);
        const auto guard_token = endpoint_wait_set.value()->add(*endpoint_guard.value());
        assert(guard_token);
        auto endpoint_wait = std::async(std::launch::async, [&] {
            return endpoint_wait_set.value()->wait(dmw::WaitTimeout::infinite());
        });
        std::this_thread::sleep_for(20ms);
        auto endpoint_token = iteration % 2 == 0 ? endpoint_wait_set.value()->add(*client.value())
                                                 : endpoint_wait_set.value()->add(*server.value());
        assert(endpoint_token);
        assert(endpoint_guard.value()->trigger());
        assert_ready_for(endpoint_wait, guard_token.value());
        assert(endpoint_wait_set.value()->remove(endpoint_token.value()));
    }

    auto active_wait = std::async(
        std::launch::async, [&] { return wait_set.value()->wait(dmw::WaitTimeout::infinite()); });
    std::this_thread::sleep_for(20ms);
    auto concurrent_wait = wait_set.value()->wait(dmw::WaitTimeout::poll());
    assert(!concurrent_wait);
    assert(concurrent_wait.error().code() == dmw::ErrorCode::Busy);
    assert(guard.value()->trigger());
    assert_ready_for(active_wait, registration.value());

    // A waitable may belong to at most one WaitSet at a time.
    auto exclusive_wait_set = context.value()->create_wait_set();
    auto exclusive_guard = context.value()->create_guard_condition();
    assert(exclusive_wait_set && exclusive_guard);
    auto exclusive_token = exclusive_wait_set.value()->add(*exclusive_guard.value());
    assert(exclusive_token);
    auto duplicate_in_same = exclusive_wait_set.value()->add(*exclusive_guard.value());
    assert(!duplicate_in_same);
    assert(duplicate_in_same.error().code() == dmw::ErrorCode::AlreadyRegistered);
    auto duplicate_in_other = wait_set.value()->add(*exclusive_guard.value());
    assert(!duplicate_in_other);
    assert(duplicate_in_other.error().code() == dmw::ErrorCode::AlreadyRegistered);
    assert(exclusive_wait_set.value()->remove(exclusive_token.value()));
    // Once released it can be registered elsewhere.
    auto reused_token = wait_set.value()->add(*exclusive_guard.value());
    assert(reused_token);
    assert(wait_set.value()->remove(reused_token.value()));

    // Topology/control notifications recheck readiness without extending a
    // finite caller deadline, even while another thread continually mutates.
    auto deadline_wait_set = context.value()->create_wait_set();
    auto deadline_guard = context.value()->create_guard_condition();
    assert(deadline_wait_set && deadline_guard);
    std::atomic<bool> stop_mutations{false};
    std::promise<void> mutation_started;
    auto started = mutation_started.get_future();
    std::thread mutator([&] {
        bool first = true;
        while (!stop_mutations.load()) {
            const auto token = deadline_wait_set.value()->add(*deadline_guard.value());
            assert(token);
            if (first) {
                mutation_started.set_value();
                first = false;
            }
            assert(deadline_wait_set.value()->remove(token.value()));
        }
    });
    started.wait();
    auto bounded_wait = std::async(std::launch::async, [&] {
        return deadline_wait_set.value()->wait(dmw::WaitTimeout::finite(40ms).value());
    });
    const auto bounded = bounded_wait.wait_for(500ms);
    stop_mutations.store(true);
    mutator.join();
    const auto timed_out = bounded_wait.get();
    assert(bounded == std::future_status::ready);
    assert(timed_out && timed_out.value().status() == dmw::WaitStatus::Timeout);
    assert(timed_out.value().ready().empty());

    auto shutdown_wait_set = context.value()->create_wait_set();
    assert(shutdown_wait_set);
    auto shutdown_wait = std::async(std::launch::async, [&] {
        return shutdown_wait_set.value()->wait(dmw::WaitTimeout::infinite());
    });
    std::this_thread::sleep_for(20ms);
    assert(context.value()->shutdown());
    assert(shutdown_wait.wait_for(2s) == std::future_status::ready);
    auto shutdown_result = shutdown_wait.get();
    assert(!shutdown_result);
    assert(shutdown_result.error().code() == dmw::ErrorCode::ContextShutdown);

    return 0;
}
