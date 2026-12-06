#include <cassert>
#include <cstdlib>
#include <future>
#include <new>
#include <thread>

#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "impl/process_lifetime.hpp"

namespace {
thread_local bool reject_allocation = false;

struct CommitValue {
    explicit CommitValue(int input) : value(input) {}
    CommitValue(const CommitValue& other) {
        // A direct allocation-function call cannot be elided like a new
        // expression in optimized Release builds, so the fault is real.
        auto* storage = ::operator new(sizeof(int));
        auto staged = std::unique_ptr<int>(new (storage) int(other.value));
        value = *staged;
    }
    friend void swap(CommitValue& left, CommitValue& right) noexcept {
        std::swap(left.value, right.value);
    }
    int value;
};
}  // namespace

void* operator new(std::size_t size) {
    if (reject_allocation) throw std::bad_alloc();
    if (void* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}

void operator delete(void* value) noexcept { std::free(value); }
void operator delete(void* value, std::size_t) noexcept { std::free(value); }

namespace dmw::impl {

class TestListener final : public eprosima::fastdds::dds::DataWriterListener,
                           public RetainedListener {};

class ProcessLifetimeTestAccess {
public:
    static void run() {
        // A private isolated domain exercises irreversible fault behavior
        // without resetting or faulting the production singleton.
        ProcessLifetime owner;
        auto first = owner.reserve_root();
        assert(first);
        auto outcome = first.outcome();
        assert(first.commit());
        {
            auto temporary = owner.reserve_root();
            assert(temporary);
            assert(owner.live_roots_ == 2);
        }
        assert(owner.live_roots_ == 1);

        std::promise<void> admitted;
        auto ready = admitted.get_future();
        std::promise<void> faulted;
        auto resume = faulted.get_future();
        bool published = true;
        std::thread creator([&] {
            auto pending = owner.reserve_root();
            admitted.set_value();
            resume.wait();
            published = pending.commit();
        });
        ready.wait();
        assert(owner.live_roots_ == 2);
        // The retention owner stores but never dereferences the native pointer.
        // Use an opaque sentinel: this is state testing, not DDS fault injection.
        auto* participant = reinterpret_cast<eprosima::fastdds::dds::DomainParticipant*>(1);
        auto listener = std::make_unique<TestListener>();
        auto* retained_listener = listener.get();
        reject_allocation = true;
        owner.retain_writer_listener(std::move(listener));
        owner.retain_participant(std::move(first), participant);
        outcome->record_fault();
        auto blocked = owner.reserve_root();
        reject_allocation = false;
        assert(owner.listeners_ == static_cast<RetainedListener*>(retained_listener));
        assert(owner.quarantined_participant_count() == 1);
        assert(!blocked);
        auto failure = outcome->snapshot();
        assert(failure.state == ShutdownState::ShuttingDown);
        assert(failure.first_error);
        assert(failure.first_error->code() == ErrorCode::DDSError);
        assert(failure.retained_native_roots == 1);
        outcome->complete_shutdown();
        assert(outcome->snapshot().state == ShutdownState::FaultRetained);
        faulted.set_value();
        creator.join();
        assert(!published);
        assert(owner.live_roots_ == 1);
        assert(owner.retained_roots_ == 1);
        assert(!first);

        // Only the isolated test domain is reclaimed; no real native object
        // or callback exists. Production retained roots remain immortal.
        auto* retained = owner.participants_;
        owner.participants_ = nullptr;
        delete retained;
        owner.listeners_ = nullptr;
        delete retained_listener;
    }
};

}  // namespace dmw::impl

int main() {
    const CommitValue input(7);
    CommitValue output(17);
    reject_allocation = true;
    const auto status =
        dmw::fastdds::detail::transactional_receive_commit<CommitValue>(&input, &output);
    reject_allocation = false;
    assert(status == dmw::fastdds::MessageTypeAdapter::ReceiveCommitStatus::AllocationFailure);
    assert(output.value == 17);
    dmw::impl::ProcessLifetimeTestAccess::run();
    // This executable owns its process. Fault the production admission domain
    // once, without a reset API, and verify the public factory rejects it.
    auto& lifetime = dmw::impl::ProcessLifetime::instance();
    auto root = lifetime.reserve_root();
    assert(root);
    auto* participant = reinterpret_cast<eprosima::fastdds::dds::DomainParticipant*>(1);
    lifetime.retain_participant(std::move(root), participant);
    auto rejected = dmw::Context::create({});
    assert(!rejected);
    assert(rejected.error().code() == dmw::ErrorCode::ProtocolFault);
    assert(lifetime.quarantined_participant_count() == 1);
}
