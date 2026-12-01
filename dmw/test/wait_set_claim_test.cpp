#include <cassert>
#include <memory>
#include <new>
#include <future>
#include <thread>

#include "impl/wait_set_impl.hpp"

namespace dmw::impl {
class ReaderWaitStateTestAccess {
public:
    static void pending_claim(ReaderWaitState& state, bool value) {
        std::lock_guard lock(state.callback_mutex);
        state.claim_in_progress = value;
    }
    static bool pending_claim(ReaderWaitState& state) {
        std::lock_guard lock(state.callback_mutex);
        return state.claim_in_progress;
    }
    static void closing(ReaderWaitState& state, bool value) { state.closing.store(value); }
};
}  // namespace dmw::impl

namespace {
struct CopyCheckedDetach {
    std::shared_ptr<bool> fail_copy;
    std::shared_ptr<unsigned> calls;
    CopyCheckedDetach(std::shared_ptr<bool> fail, std::shared_ptr<unsigned> count)
    : fail_copy(std::move(fail)), calls(std::move(count)) {}
    CopyCheckedDetach(const CopyCheckedDetach& other)
    : fail_copy(other.fail_copy), calls(other.calls) {
        if (*fail_copy) throw std::bad_alloc();
    }
    bool operator()() const noexcept {
        ++*calls;
        return true;
    }
};
}  // namespace

int main() {
    using namespace dmw::impl;
    auto context =
        std::make_shared<Context>(nullptr, nullptr, nullptr, nullptr, 0, dmw::RuntimeMode::DDS);
    auto first = std::make_shared<ReaderWaitState>(context, nullptr);
    auto second = std::make_shared<ReaderWaitState>(context, nullptr);
    auto wake = std::make_shared<WaitSetWake>();
    Registration registration;
    registration.id = 1;
    registration.readers = {first, second};
    bool attached = false;
    auto attach = [&] {
        attached = true;
        return AttachResult::Attached;
    };
    auto detach = [] { return true; };

    // A competing transaction already owns the second reader. Rollback must
    // release our first reader only, without recursively locking the second
    // reader's mutex or clearing the competing transaction's claim.
    ReaderWaitStateTestAccess::pending_claim(*second, true);
    assert(registration.claim(1, wake, attach, detach) == AttachResult::AlreadyRegistered);
    assert(!attached);
    assert(!ReaderWaitStateTestAccess::pending_claim(*first));
    assert(ReaderWaitStateTestAccess::pending_claim(*second));

    ReaderWaitStateTestAccess::pending_claim(*second, false);
    ReaderWaitStateTestAccess::closing(*second, true);
    assert(registration.claim(1, wake, attach, detach) == AttachResult::Closing);
    assert(!attached && !ReaderWaitStateTestAccess::pending_claim(*first));

    ReaderWaitStateTestAccess::closing(*second, false);
    assert(
        registration.claim(
            1, wake, [] { return AttachResult::DDSError; }, detach) == AttachResult::DDSError);
    assert(!ReaderWaitStateTestAccess::pending_claim(*first));
    assert(!ReaderWaitStateTestAccess::pending_claim(*second));
    // Callback allocation/copy failure precedes every ownership mutation and
    // native operation. Once published, close snapshots only shared ownership;
    // it must never copy a potentially allocating std::function target.
    auto fail_copy = std::make_shared<bool>(true);
    auto calls = std::make_shared<unsigned>(0);
    CopyCheckedDetach checked(fail_copy, calls);
    bool allocation_failed = false;
    try {
        (void)registration.claim(1, wake, attach, checked);
    } catch (const std::bad_alloc&) {
        allocation_failed = true;
    }
    assert(allocation_failed && !attached);
    assert(!ReaderWaitStateTestAccess::pending_claim(*first));
    assert(!ReaderWaitStateTestAccess::pending_claim(*second));
    *fail_copy = false;
    assert(registration.claim(1, wake, attach, checked) == AttachResult::Attached);
    *fail_copy = true;
    assert(first->detach_wait_set());
    assert(first->close());
    assert(*calls == 2);
    // A topology retry must not consume a guard discovered by the rejected
    // snapshot. A later validated snapshot owns that trigger exactly once.
    auto state = std::make_shared<WaitSetState>(context, 2);
    auto guard = std::make_shared<dmw::GuardConditionState>(context);
    auto guard_registration = std::make_shared<Registration>();
    guard_registration->guard = guard;
    guard_registration->kind = dmw::WaitableKind::GuardCondition;
    assert(guard->trigger());
    const auto generation = state->topology_generation();
    std::uint64_t observed_guard = 0;
    assert(guard_registration->ready_mask(&observed_guard) != 0);
    state->topology_generation_.fetch_add(1);
    std::vector<std::pair<std::shared_ptr<Registration>, std::uint64_t>> ready{
        {guard_registration, observed_guard}};
    assert(!state->commit_ready(ready, generation));
    assert(guard_registration->ready_mask() != 0);
    // A trigger after this readiness snapshot belongs to a later consume.
    assert(guard->trigger());
    assert(state->commit_ready(ready, state->topology_generation()));
    assert(guard_registration->ready_mask(&observed_guard) != 0);
    ready.front().second = observed_guard;
    assert(state->commit_ready(ready, state->topology_generation()));
    assert(guard_registration->ready_mask() == 0);
    // Closing a WaitSet must drain an in-flight registration publication.
    // Pending entries are not readiness candidates and cannot be erased while
    // their native ownership is still being established.
    auto pending = std::make_shared<Registration>();
    pending->id = 7;
    pending->phase.store(RegistrationPhase::Attaching);
    state->registrations_.emplace(pending->id, pending);
    assert(state->snapshot().empty());
    auto closing = std::async(std::launch::async, [&] { state->close(); });
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!state->is_closing() && std::chrono::steady_clock::now() < limit)
        std::this_thread::yield();
    assert(state->is_closing());
    assert(closing.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout);
    pending->publish(RegistrationPhase::Attached);
    assert(closing.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    closing.get();
    assert(pending->phase.load() == RegistrationPhase::Detached);
    assert(state->registrations_.empty());
    // A reader close that meets another active detacher must await its
    // conclusive outcome, rather than manufacture deferred-delete state.
    auto drained_state = std::make_shared<WaitSetState>(context, 3);
    auto draining = std::make_shared<Registration>();
    draining->phase.store(RegistrationPhase::Detaching);
    std::promise<void> detach_entered;
    auto joined = std::async(std::launch::async, [&] {
        detach_entered.set_value();
        return drained_state->detach(draining);
    });
    detach_entered.get_future().wait();
    assert(joined.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout);
    draining->publish(RegistrationPhase::Detached);
    assert(joined.get());
    assert(!drained_state->detach(draining, false));
    // A pending native topology mutation must not make a finite caller wait
    // indefinitely for the handoff. Release it even if the timed assertion
    // fails, so a regression reports failure rather than hanging cleanup.
    auto deadline_state = std::make_shared<WaitSetState>(context, 4);
    {
        std::lock_guard lock(deadline_state->topology_handoff_mutex_);
        deadline_state->active_topology_mutations_ = 1;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(40);
    auto timed = std::async(
        std::launch::async, [&] { return deadline_state->wait_for_notification(deadline, 0); });
    const auto bounded = timed.wait_for(std::chrono::milliseconds(500));
    {
        std::lock_guard lock(deadline_state->topology_handoff_mutex_);
        deadline_state->active_topology_mutations_ = 0;
    }
    deadline_state->topology_handoff_cv_.notify_all();
    assert(timed.get());
    assert(bounded == std::future_status::ready);
}
