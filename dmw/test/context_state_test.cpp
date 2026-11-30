#include <cassert>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

#include "impl/context.hpp"
#include "impl/reader_wait_state.hpp"

namespace {

class RollbackProbe {
public:
    explicit RollbackProbe(bool& destroyed) noexcept : destroyed_(destroyed) {}

    ~RollbackProbe() noexcept { destroyed_ = true; }

private:
    bool& destroyed_;
};

}  // namespace

namespace dmw {

namespace impl {

class ReaderWaitStateTestAccess {
public:
    static bool is_closing(const std::shared_ptr<ReaderWaitState>& state) noexcept {
        return state->closing.load(std::memory_order_acquire);
    }
    static void set_claim_in_progress(const std::shared_ptr<ReaderWaitState>& state, bool value) {
        std::lock_guard lock(state->callback_mutex);
        state->claim_in_progress = value;
        if (!value) state->callback_cv.notify_all();
    }
};

}  // namespace impl
}  // namespace dmw

int main() {
    auto state = std::make_shared<dmw::impl::Context>(
        nullptr, nullptr, nullptr, nullptr, 17U, dmw::RuntimeMode::DDS,
        eprosima::fastdds::dds::DATAWRITER_QOS_DEFAULT,
        eprosima::fastdds::dds::DATAREADER_QOS_DEFAULT);
    int first_count = 0;
    int removed_count = 0;
    int last_count = 0;
    const auto first = state->register_shutdown_callback([&] { ++first_count; });
    const auto removed = state->register_shutdown_callback([&] { ++removed_count; });
    assert(first != 0);
    assert(removed != 0);
    state->unregister_shutdown_callback(removed);

    const auto reentrant = state->register_shutdown_callback([&] {
        state->unregister_shutdown_callback(first);
        throw 1;
    });
    const auto last = state->register_shutdown_callback([&] { ++last_count; });
    assert(reentrant != 0);
    assert(last != 0);

    auto creation = state->try_acquire_operation();
    bool retired = false;
    auto published = state->publish_created(creation, std::make_unique<RollbackProbe>(retired));
    assert(published);
    assert(!retired);
    published.value().reset();
    assert(retired);
    creation = {};

    assert(!state->is_shutdown_complete());
    state->shutdown();
    assert(state->is_shutdown());
    assert(state->is_shutdown_complete());
    assert(first_count == 1);
    assert(removed_count == 0);
    assert(last_count == 1);

    state->shutdown();
    assert(first_count == 1);
    assert(state->register_shutdown_callback([] {}) == 0);

    auto second_state = std::make_shared<dmw::impl::Context>(
        nullptr, nullptr, nullptr, nullptr, 18U, dmw::RuntimeMode::DDS,
        eprosima::fastdds::dds::DATAWRITER_QOS_DEFAULT,
        eprosima::fastdds::dds::DATAREADER_QOS_DEFAULT);
    auto operation = second_state->try_acquire_operation();
    assert(operation);
    std::promise<void> shutdown_requested;
    auto requested = shutdown_requested.get_future();
    std::atomic<unsigned> shutdown_notifications{0};
    const auto shutdown_observer = second_state->register_shutdown_callback([&] {
        shutdown_notifications.fetch_add(1, std::memory_order_relaxed);
        shutdown_requested.set_value();
    });
    assert(shutdown_observer != 0);
    std::atomic<bool> shutdown_complete{false};
    std::atomic<bool> concurrent_shutdown_complete{false};
    std::thread shutdown_thread([&] {
        second_state->shutdown();
        shutdown_complete.store(true, std::memory_order_release);
    });
    requested.wait();
    assert(second_state->is_shutdown());
    assert(!second_state->is_shutdown_complete());
    assert(!second_state->try_acquire_operation());
    assert(!shutdown_complete.load(std::memory_order_acquire));
    bool rolled_back = false;
    auto rejected =
        second_state->publish_created(operation, std::make_unique<RollbackProbe>(rolled_back));
    assert(!rejected);
    assert(rejected.error().code() == dmw::ErrorCode::ContextShutdown);
    assert(rolled_back);
    assert(!second_state->is_shutdown_complete());
    std::promise<void> concurrent_caller_started;
    auto concurrent_started = concurrent_caller_started.get_future();
    std::thread concurrent_shutdown_thread([&] {
        concurrent_caller_started.set_value();
        second_state->shutdown();
        concurrent_shutdown_complete.store(true, std::memory_order_release);
    });
    concurrent_started.wait();
    assert(!concurrent_shutdown_complete.load(std::memory_order_acquire));
    operation = {};
    shutdown_thread.join();
    concurrent_shutdown_thread.join();
    assert(shutdown_complete.load(std::memory_order_acquire));
    assert(concurrent_shutdown_complete.load(std::memory_order_acquire));
    assert(second_state->is_shutdown_complete());
    assert(shutdown_notifications.load(std::memory_order_relaxed) == 1);

    // Pure state coverage for a fault found during deferred cleanup after an
    // earlier logical shutdown. Safety transfer does not retire the actor.
    auto cleanup_outcome = std::make_shared<dmw::impl::ContextOutcome>();
    auto cleanup_state = std::make_shared<dmw::impl::Context>(
        nullptr, nullptr, nullptr, nullptr, 19U, dmw::RuntimeMode::DDS,
        eprosima::fastdds::dds::DATAWRITER_QOS_DEFAULT,
        eprosima::fastdds::dds::DATAREADER_QOS_DEFAULT,
        std::make_shared<dmw::impl::DiscoveryGraph>(), cleanup_outcome);
    cleanup_state->shutdown();
    auto cleanup = cleanup_state->acquire_cleanup();
    cleanup_state->record_native_fault();
    cleanup_outcome->retained();  // Simulated safety transfer; no native object exists.
    assert(!cleanup_state->is_logically_terminal());
    assert(!cleanup_state->is_shutdown_complete());
    cleanup = {};
    assert(cleanup_state->is_logically_terminal());
    assert(cleanup_state->shutdown_info().state == dmw::ShutdownState::FaultRetained);

    eprosima::fastrtps::rtps::GuidPrefix_t prefix;
    prefix.value[0] = 42;
    const auto graph = second_state->discovery_graph();
    graph->apply_participant(prefix, dmw::impl::DiscoveryChange::Added);
    graph->apply_participant(prefix, dmw::impl::DiscoveryChange::Removed);
    // Tombstones are terminal under the frozen GuidPrefix deployment constraint.
    graph->apply_participant(prefix, dmw::impl::DiscoveryChange::Added);
    assert(graph->health() == dmw::impl::DiscoveryHealth::Unavailable);

    auto reader_wait_state = std::make_shared<dmw::impl::ReaderWaitState>(second_state, nullptr);
    dmw::impl::ReaderWaitStateTestAccess::set_claim_in_progress(reader_wait_state, true);
    std::atomic<bool> reader_closed{false};
    std::thread reader_close_thread([&] {
        assert(reader_wait_state->close());
        reader_closed.store(true, std::memory_order_release);
    });
    while (!dmw::impl::ReaderWaitStateTestAccess::is_closing(reader_wait_state)) {
        std::this_thread::yield();
    }
    assert(!reader_closed.load(std::memory_order_acquire));
    dmw::impl::ReaderWaitStateTestAccess::set_claim_in_progress(reader_wait_state, false);
    reader_close_thread.join();
    assert(reader_closed.load(std::memory_order_acquire));
    return 0;
}
