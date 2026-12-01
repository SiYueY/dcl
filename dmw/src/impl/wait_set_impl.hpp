#ifndef DMW_IMPL__WAIT_SET_IMPL_HPP_
#define DMW_IMPL__WAIT_SET_IMPL_HPP_

#include "dmw/wait_set.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <limits>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include <fastdds/dds/core/condition/GuardCondition.hpp>
#include <fastdds/dds/core/condition/StatusCondition.hpp>
#include <fastdds/dds/core/condition/WaitSet.hpp>
#include <fastdds/rtps/common/Time_t.h>

#include "dmw/client.hpp"
#include "dmw/error.hpp"
#include "dmw/event.hpp"
#include "dmw/graph_event.hpp"
#include "dmw/guard_condition.hpp"
#include "dmw/server.hpp"
#include "dmw/subscriber.hpp"
#include "impl/context_impl.hpp"
#include "impl/publisher_impl.hpp"
#include "impl/subscriber_impl.hpp"
#include "impl/event_impl.hpp"
#include "impl/context.hpp"
#include "impl/deadline.hpp"
#include "impl/return_code.hpp"
#include "impl/guard_condition_impl.hpp"
#include "impl/graph_impl.hpp"
#include "impl/lock_rank.hpp"
#include "impl/reader_wait_state.hpp"
#include "impl/client_impl.hpp"
#include "impl/server_impl.hpp"
#include "impl/timer_impl.hpp"
#include "impl/logical_wait_observer.hpp"
#include "impl/wait_set_wake.hpp"

namespace dmw {

namespace impl {

enum class RegistrationPhase { Attaching, Attached, Detaching, Detached };

enum class AttachResult { Attached, AlreadyRegistered, Closing, DDSError };

struct Registration {
    std::uint64_t id{0};
    WaitableKind kind{WaitableKind::Subscriber};
    std::shared_ptr<GuardConditionState> guard;
    std::shared_ptr<impl::TimerState> timer;
    std::shared_ptr<impl::GraphEventState> graph_event;
    /// One constituent reader for a single-endpoint waitable, or the whole set
    /// of channels behind one Action aggregate token.
    std::vector<std::shared_ptr<impl::ReaderWaitState>> readers;
    /// Native conditions attached for `readers`, parallel and possibly null.
    std::vector<eprosima::fastdds::dds::StatusCondition*> reader_conditions;
    /// Prepared before claiming any reader or invoking native operations.
    std::vector<ReaderWaitState::TopologyCallback> topology_callbacks;
    /// Optional logical sub-channel provider used by aggregates whose
    /// readiness is not limited to reader data availability.
    std::function<std::uint32_t()> logical_detail;
    /// Optional absolute steady deadline that must shorten a native wait.
    std::function<std::optional<std::chrono::steady_clock::time_point>()> runtime_deadline;
    // Protected by the owning WaitSet topology mutex, independently of
    // native retention during rollback of an unsuccessful public add.
    bool committed{false};
    std::atomic<RegistrationPhase> phase{RegistrationPhase::Attached};
    std::mutex publication_mutex;
    std::condition_variable publication_cv;

    void publish(RegistrationPhase value) noexcept {
        {
            std::lock_guard lock(publication_mutex);
            phase.store(value, std::memory_order_release);
        }
        publication_cv.notify_all();
    }

    void wait_for_publication() noexcept {
        std::unique_lock lock(publication_mutex);
        publication_cv.wait(lock, [this] {
            return phase.load(std::memory_order_acquire) != RegistrationPhase::Attaching;
        });
    }
    std::atomic<std::uint32_t> interest{std::numeric_limits<std::uint32_t>::max()};
    // Serializes condition-vector changes, including capacity callbacks and
    // concurrent remove/close. Never held while invoking application code.
    std::mutex conditions_mutex;

    bool reader_interested(std::size_t index) const noexcept {
        return (interest.load(std::memory_order_acquire) & reader_detail_bit(kind, index)) != 0;
    }

    bool is_closing() const noexcept {
        if (guard) return guard->closing.load(std::memory_order_acquire);
        if (timer) return timer->closing.load(std::memory_order_acquire);
        if (graph_event) return graph_event->closing.load(std::memory_order_acquire);
        for (const auto& reader : readers) {
            if (reader->closing.load(std::memory_order_acquire)) return true;
        }
        return false;
    }

    template <typename AttachCallback, typename DetachCallback>
    AttachResult claim(
        std::uint64_t wait_set_id, const std::shared_ptr<WaitSetWake>& wake,
        AttachCallback&& attach_callback, DetachCallback&& detach_callback) {
        if (guard) {
            return claim_logical_waitable(
                *guard, wait_set_id, wake, std::forward<AttachCallback>(attach_callback),
                std::function<void()>(std::forward<DetachCallback>(detach_callback)));
        }
        if (timer) {
            return claim_logical_waitable(
                *timer, wait_set_id, wake, std::forward<AttachCallback>(attach_callback),
                std::function<void()>(std::forward<DetachCallback>(detach_callback)));
        }
        if (graph_event) {
            return claim_logical_waitable(
                *graph_event, wait_set_id, wake, std::forward<AttachCallback>(attach_callback),
                std::function<void()>(std::forward<DetachCallback>(detach_callback)));
        }

        // Every constituent reader is claimed under the same public token.  A
        // reader is claimed one lock at a time because same-rank nesting is
        // forbidden by the lock hierarchy.
        const auto prepared_detach = std::make_shared<const std::function<bool()>>(
            std::forward<DetachCallback>(detach_callback));
        std::size_t claimed = 0;
        for (const auto& reader : readers) {
            auto result = AttachResult::Attached;
            {
                std::lock_guard lock(reader->callback_mutex);
                if (reader->closing.load(std::memory_order_acquire)) {
                    result = AttachResult::Closing;
                } else if (
                    reader->wait_set_id.load(std::memory_order_acquire) != 0 ||
                    reader->claim_in_progress) {
                    result = AttachResult::AlreadyRegistered;
                } else {
                    reader->claim_in_progress = true;
                    ++claimed;
                }
            }
            // Release the current lock before rollback, and only release
            // claims owned by this transaction, never a competing claim.
            if (result != AttachResult::Attached) {
                clear_reader_claims(claimed);
                return result;
            }
        }
        const auto attached = attach_callback();
        if (attached != AttachResult::Attached &&
            std::none_of(
                reader_conditions.begin(), reader_conditions.end(),
                [](const auto* condition) { return condition != nullptr; })) {
            clear_reader_claims(claimed);
            return attached;
        }
        bool closed_during_claim = false;
        for (std::size_t index = 0; index < readers.size(); ++index) {
            const auto& reader = readers[index];
            std::lock_guard lock(reader->callback_mutex);
            reader->claim_in_progress = false;
            reader->callback_cv.notify_all();
            reader->wait_set_id.store(wait_set_id, std::memory_order_release);
            reader->registration_id.store(id, std::memory_order_release);
            reader->wake_target = wake;
            reader->detach_callback = prepared_detach;
            if (!topology_callbacks.empty()) reader->topology_callback = topology_callbacks[index];
            if (reader->closing.load(std::memory_order_acquire)) {
                closed_during_claim = true;
            }
        }
        // The owner publishes the complete aggregate before performing the
        // rollback. A reader close may already be waiting for publication.
        if (closed_during_claim) return AttachResult::Closing;
        return attached;
    }

    template <typename DetachCallback>
    bool release(std::uint64_t wait_set_id, DetachCallback&& detach_callback) noexcept {
        if (guard) return release_logical_waitable(*guard, wait_set_id);
        if (timer) return release_logical_waitable(*timer, wait_set_id);
        if (graph_event) return release_logical_waitable(*graph_event, wait_set_id);

        for (std::size_t index = 0; index < readers.size(); ++index) {
            const auto& reader = readers[index];
            eprosima::fastdds::dds::StatusCondition* condition = nullptr;
            {
                std::lock_guard lock(reader->callback_mutex);
                if (reader->wait_set_id.load(std::memory_order_acquire) != wait_set_id ||
                    reader->registration_id.load(std::memory_order_acquire) != id) {
                    continue;  // a concurrent close already cleaned this reader
                }
                condition = reader_conditions[index];
            }
            // Native WaitSet reconciliation (rank 13) must not occur while the
            // waitable-local callback lock (rank 15) is held.
            if (condition != nullptr && !detach_callback(*condition)) return false;
            {
                std::lock_guard lock(reader->callback_mutex);
                // Detach owns the registration phase, so any changed identity
                // means a concurrent close already completed the cleanup.
                if (reader->wait_set_id.load(std::memory_order_acquire) != wait_set_id ||
                    reader->registration_id.load(std::memory_order_acquire) != id) {
                    continue;
                }
                reader->wake_target.reset();
                reader->detach_callback = {};
                reader->topology_callback = {};
                reader->quarantined_wait_set.reset();
                reader->registration_id.store(0, std::memory_order_release);
                reader->wait_set_id.store(0, std::memory_order_release);
                reader_conditions[index] = nullptr;
            }
            reader->complete_deferred_delete();
        }
        return true;
    }

    /// Observe readiness without consuming a GuardCondition. The wait owner
    /// commits triggers only after validating its complete topology snapshot.
    std::uint32_t ready_mask(std::uint64_t* observed_guard = nullptr) noexcept {
        if (guard) {
            if (kind == WaitableKind::Event || kind == WaitableKind::TimeJumpEvent) {
                return guard->pending.load(std::memory_order_acquire) ? kWaitableReadyBit : 0U;
            }
            const auto triggered = guard->trigger_generation.load(std::memory_order_acquire);
            if (observed_guard) *observed_guard = triggered;
            return triggered != guard->consumed_generation.load(std::memory_order_acquire)
                       ? kWaitableReadyBit
                       : 0U;
        }
        if (timer) return timer->logically_ready() ? kWaitableReadyBit : 0U;
        if (graph_event) return graph_event->logically_ready() ? kWaitableReadyBit : 0U;
        std::uint32_t mask = 0;
        for (std::size_t index = 0; index < readers.size(); ++index) {
            if (!reader_interested(index) || !readers[index]->is_ready()) continue;
            mask |= reader_detail_bit(kind, index);
        }
        if (logical_detail) mask |= logical_detail();
        return mask & interest.load(std::memory_order_acquire);
    }

private:
    /// Map one constituent reader index to its aggregate sub-channel bit.
    static std::uint32_t reader_detail_bit(WaitableKind kind, std::size_t index) noexcept {
        if (kind == WaitableKind::ActionClient) {
            static constexpr std::uint32_t kBits[] = {
                kActionGoalResponseBit, kActionCancelResponseBit, kActionResultResponseBit,
                kActionFeedbackBit, kActionStatusBit};
            return index < 5 ? kBits[index] : kWaitableReadyBit;
        }
        if (kind == WaitableKind::ActionServer) {
            static constexpr std::uint32_t kBits[] = {
                kActionGoalRequestBit, kActionCancelRequestBit, kActionResultRequestBit};
            return index < 3 ? kBits[index] : kWaitableReadyBit;
        }
        return kWaitableReadyBit;
    }

    /// Drop claim markers taken by a claim attempt that did not commit.
    void clear_reader_claims(std::size_t claimed) noexcept {
        for (std::size_t index = 0; index < claimed; ++index) {
            const auto& reader = readers[index];
            std::lock_guard lock(reader->callback_mutex);
            if (!reader->claim_in_progress) continue;
            reader->claim_in_progress = false;
            reader->callback_cv.notify_all();
        }
    }

    /// GuardCondition and Timer share one non-native registration protocol:
    /// both are logical waitables with a clock/trigger wake path and no native
    /// condition of their own.
    template <typename State, typename AttachCallback>
    AttachResult claim_logical_waitable(
        State& state, std::uint64_t wait_set_id, const std::shared_ptr<WaitSetWake>& wake,
        AttachCallback&& attach_callback, std::function<void()> detach_callback) noexcept {
        std::lock_guard lock(state.callback_mutex);
        if (state.closing.load(std::memory_order_acquire)) return AttachResult::Closing;
        if (state.wait_set_id.load(std::memory_order_acquire) != 0) {
            return AttachResult::AlreadyRegistered;
        }
        const auto attached = attach_callback();
        if (attached != AttachResult::Attached) return attached;
        state.wait_set_id.store(wait_set_id, std::memory_order_release);
        state.registration_id.store(id, std::memory_order_release);
        state.wake_target = wake;
        state.detach_callback = std::move(detach_callback);
        return AttachResult::Attached;
    }

    template <typename State>
    bool release_logical_waitable(State& state, std::uint64_t wait_set_id) noexcept {
        std::lock_guard lock(state.callback_mutex);
        if (state.wait_set_id.load(std::memory_order_acquire) != wait_set_id ||
            state.registration_id.load(std::memory_order_acquire) != id) {
            return true;
        }
        state.wake_target.reset();
        state.detach_callback = {};
        state.registration_id.store(0, std::memory_order_release);
        state.wait_set_id.store(0, std::memory_order_release);
        return true;
    }
};

class WaitSetState final : public std::enable_shared_from_this<WaitSetState> {
public:
    WaitSetState(std::shared_ptr<impl::Context> context, std::uint64_t wait_set_id)
    : context_(std::move(context)), wait_set_id_(wait_set_id) {}

    ~WaitSetState() noexcept { close(); }

    Result<void> initialize_shutdown_callback() {
        {
            std::lock_guard lock(native_mutex_);
            try {
                const auto result = native_wait_set_.attach_condition(*wake_->control_condition);
                if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                    return Result<void>::failure(Error(
                        impl::to_error(result, "Fast DDS failed to attach the control condition")));
                }
                control_condition_attached_ = true;
            } catch (...) {
                return Result<void>::failure(
                    Error(ErrorCode::DDSError, "Fast DDS control condition attachment failed"));
            }
        }
        note_topology_mutation();
        const std::weak_ptr<WaitSetState> weak_state = weak_from_this();
        shutdown_callback_id_ = context_->register_shutdown_callback([weak_state] {
            if (const auto context = weak_state.lock()) context->wake_->wake();
        });
        if (shutdown_callback_id_ != 0) return Result<void>::success();

        {
            std::lock_guard lock(native_mutex_);
            try {
                (void)wake_->detach(native_wait_set_);
            } catch (...) {
                // The Context is already shut down.  The WaitSet destructor
                // will retain its private control condition until its own
                // native object is destroyed.
            }
            control_condition_attached_ = false;
        }
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }

    Result<std::uint64_t> add(
        std::shared_ptr<GuardConditionState> guard,
        std::vector<std::shared_ptr<impl::ReaderWaitState>> readers,
        std::shared_ptr<impl::TimerState> timer, std::shared_ptr<impl::GraphEventState> graph_event,
        WaitableKind kind, std::function<std::uint32_t()> logical_detail = {},
        std::function<std::optional<std::chrono::steady_clock::time_point>()> runtime_deadline =
            {}) {
        auto registration = std::make_shared<Registration>();
        registration->kind = kind;
        registration->guard = std::move(guard);
        registration->timer = std::move(timer);
        registration->graph_event = std::move(graph_event);
        registration->readers = std::move(readers);
        registration->reader_conditions.assign(registration->readers.size(), nullptr);
        registration->logical_detail = std::move(logical_detail);
        registration->runtime_deadline = std::move(runtime_deadline);

        const std::weak_ptr<WaitSetState> weak_state = weak_from_this();
        const std::weak_ptr<Registration> weak_registration = registration;
        registration->topology_callbacks.reserve(registration->readers.size());
        for (std::size_t index = 0; index < registration->readers.size(); ++index) {
            registration->topology_callbacks.push_back(
                std::make_shared<const std::function<void(bool)>>(
                    [weak_state, weak_registration, index](bool enabled) {
                        const auto context = weak_state.lock();
                        const auto current = weak_registration.lock();
                        if (context && current)
                            context->set_reader_blocking(*current, index, enabled);
                    }));
        }
        // Reserve registry ownership before native side effects. Pending
        // entries are invisible to readiness snapshots; close waits for their
        // publication without holding the topology or native mutex.
        {
            std::lock_guard lock(mutex_);
            if (closing_)
                return Result<std::uint64_t>::failure(
                    Error(ErrorCode::ParentDestroyed, "WaitSet is closing"));
            if (poisoned_)
                return Result<std::uint64_t>::failure(
                    Error(ErrorCode::DDSError, "WaitSet topology is poisoned"));
            if (next_registration_id_ == 0)
                return Result<std::uint64_t>::failure(
                    Error(ErrorCode::ResourceExhausted, "WaitSet registration IDs are exhausted"));
            registration->id = next_registration_id_;
            registration->phase.store(RegistrationPhase::Attaching, std::memory_order_release);
            registrations_.emplace(registration->id, registration);
            ++next_registration_id_;
        }

        const TopologyMutationGuard topology_mutation(*this);
        AttachResult attach;
        try {
            std::lock_guard conditions_lock(registration->conditions_mutex);
            attach = registration->claim(
                wait_set_id_, wake_,
                [this, registration] { return attach_reader_conditions(*registration); },
                [weak_state, weak_registration] {
                    const auto context = weak_state.lock();
                    const auto current = weak_registration.lock();
                    return context && current && context->detach(current);
                });
        } catch (...) {
            // claim only allocates during preparation, before any native
            // attachment or waitable ownership has been changed.
            {
                std::lock_guard lock(mutex_);
                registrations_.erase(registration->id);
            }
            registration->publish(RegistrationPhase::Detached);
            throw;
        }

        bool closing;
        {
            std::lock_guard lock(mutex_);
            closing = closing_;
            registration->committed = attach == AttachResult::Attached && !closing;
            registration->publish(RegistrationPhase::Attached);
        }
        if (attach != AttachResult::Attached || closing) {
            (void)detach(registration);
            if (attach == AttachResult::AlreadyRegistered)
                return Result<std::uint64_t>::failure(
                    Error(ErrorCode::AlreadyRegistered, "Waitable is already registered"));
            if (attach == AttachResult::DDSError)
                return Result<std::uint64_t>::failure(
                    Error(ErrorCode::DDSError, "Fast DDS failed to attach a reader condition"));
            return Result<std::uint64_t>::failure(
                Error(ErrorCode::ParentDestroyed, "Waitable is closing"));
        }
        return Result<std::uint64_t>::success(registration->id);
    }

    Result<void> remove(std::uint64_t id, WaitableKind kind) {
        std::shared_ptr<Registration> registration;
        {
            std::lock_guard lock(mutex_);
            const auto found = registrations_.find(id);
            if (found == registrations_.end() || found->second->kind != kind)
                return Result<void>::failure(
                    Error(ErrorCode::NotRegistered, "WaitSet registration is stale"));
            registration = found->second;
        }
        if (detach(registration, false)) return Result<void>::success();
        if (poisoned_.load(std::memory_order_acquire))
            return Result<void>::failure(
                Error(ErrorCode::DDSError, "Native WaitSet detach was not confirmed"));
        return Result<void>::failure(
            Error(ErrorCode::NotRegistered, "WaitSet registration is stale"));
    }

    Result<void> set_interest(std::uint64_t id, WaitableKind kind, std::uint32_t mask) {
        std::shared_ptr<Registration> registration;
        {
            std::lock_guard lock(mutex_);
            const auto found = registrations_.find(id);
            if (found == registrations_.end() || found->second->kind != kind)
                return Result<void>::failure(
                    Error(ErrorCode::NotRegistered, "Registration is stale"));
            registration = found->second;
        }
        std::lock_guard conditions_lock(registration->conditions_mutex);
        if (registration->phase.load(std::memory_order_acquire) != RegistrationPhase::Attached)
            return Result<void>::failure(Error(ErrorCode::NotRegistered, "Registration is stale"));
        if (kind != WaitableKind::ActionServer)
            return Result<void>::failure(
                Error(ErrorCode::Unsupported, "Interest requires ActionServer"));
        constexpr auto allowed = kActionGoalRequestBit | kActionCancelRequestBit |
                                 kActionResultRequestBit | kActionGoalExpiredBit;
        if ((mask & ~allowed) != 0)
            return Result<void>::failure(
                Error(ErrorCode::InvalidArgument, "Unknown ActionServer interest bit"));
        const TopologyMutationGuard topology_mutation(*this);
        registration->interest.store(mask, std::memory_order_release);
        for (std::size_t index = 0; index < registration->readers.size(); ++index) {
            if (!reconcile_reader_condition(*registration, index))
                return Result<void>::failure(
                    Error(ErrorCode::DDSError, "Interest reconciliation failed"));
        }
        return Result<void>::success();
    }

    bool detach(
        const std::shared_ptr<Registration>& registration, bool accept_detached = true) noexcept {
        registration->wait_for_publication();
        auto expected = RegistrationPhase::Attached;
        if (!registration->phase.compare_exchange_strong(
                expected, RegistrationPhase::Detaching, std::memory_order_acq_rel)) {
            // A close callback needs the completed outcome of the exclusive
            // detacher, not a transient failure that can strand deferred
            // deletion after the successful owner has already returned.
            std::unique_lock lock(registration->publication_mutex);
            registration->publication_cv.wait(lock, [&] {
                return registration->phase.load(std::memory_order_acquire) !=
                       RegistrationPhase::Detaching;
            });
            return accept_detached && registration->phase.load(std::memory_order_acquire) ==
                                          RegistrationPhase::Detached;
        }

        // See add(): the mutation guard wakes a blocking native wait before
        // attempting the detach and prevents it from re-entering early.
        std::lock_guard conditions_lock(registration->conditions_mutex);
        const TopologyMutationGuard topology_mutation(*this);

        if (!registration->release(
                wait_set_id_, [this](eprosima::fastdds::dds::Condition& condition) {
                    return detach_native_condition(condition);
                })) {
            for (const auto& reader : registration->readers) {
                reader->quarantine_wait_set(shared_from_this());
            }
            registration->publish(RegistrationPhase::Attached);
            {
                std::lock_guard lock(mutex_);
                poisoned_ = true;
            }
            return false;
        }
        {
            std::lock_guard lock(mutex_);
            const auto found = registrations_.find(registration->id);
            if (found != registrations_.end() && found->second == registration) {
                registrations_.erase(found);
            }
        }
        registration->publish(RegistrationPhase::Detached);
        return true;
    }

    /// Attach or detach one constituent reader of a registration.  A Server
    /// uses this to drop an unread request reader while its capacity is full.
    void set_reader_blocking(
        Registration& registration, std::size_t index, bool /* enabled */) noexcept {
        registration.wait_for_publication();
        std::lock_guard conditions_lock(registration.conditions_mutex);
        if (index >= registration.readers.size() ||
            registration.phase.load(std::memory_order_acquire) != RegistrationPhase::Attached)
            return;
        const TopologyMutationGuard topology_mutation(*this);
        (void)reconcile_reader_condition(registration, index);
    }

    // Read current capacity and interest rather than a callback's stale value.
    bool reconcile_reader_condition(Registration& registration, std::size_t index) noexcept {
        const auto& reader = registration.readers[index];
        const bool enabled = registration.reader_interested(index) &&
                             reader->blocking_enabled.load(std::memory_order_acquire) &&
                             !reader->closing.load(std::memory_order_acquire);
        if (!enabled) {
            auto* condition = registration.reader_conditions[index];
            if (condition != nullptr && !detach_native_condition(*condition)) {
                std::lock_guard lock(mutex_);
                poisoned_ = true;
                return false;
            }
            registration.reader_conditions[index] = nullptr;
        } else if (registration.reader_conditions[index] == nullptr) {
            if (attach_single_reader_condition(registration, index) != AttachResult::Attached) {
                std::lock_guard lock(mutex_);
                poisoned_ = true;
                return false;
            }
        }
        return true;
    }

    void close() noexcept {
        std::uint64_t shutdown_callback_id = 0;
        {
            std::lock_guard lock(mutex_);
            if (closing_) return;
            closing_ = true;
            shutdown_callback_id = shutdown_callback_id_;
            shutdown_callback_id_ = 0;
        }
        if (shutdown_callback_id != 0) context_->unregister_shutdown_callback(shutdown_callback_id);
        wake_->wake();
        while (true) {
            std::shared_ptr<Registration> registration;
            {
                std::lock_guard lock(mutex_);
                if (registrations_.empty()) break;
                registration = registrations_.begin()->second;
            }
            if (!detach(registration)) {
                // A failed native detach leaves the registration in place so
                // its reader remains retained until this WaitSet is gone.
                break;
            }
        }
        {
            std::lock_guard lock(native_mutex_);
            wake_->stop();
            if (control_condition_attached_) {
                if (!wake_->detach(native_wait_set_)) {
                    // No public object owns this private control condition.
                    // Keep it alive with the WaitSet context on teardown.
                }
                control_condition_attached_ = false;
            }
        }
        wake_->wake();
    }

    Result<void> begin_wait() {
        std::lock_guard lock(mutex_);
        if (closing_) {
            return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "WaitSet is closing"));
        }
        if (poisoned_) {
            return Result<void>::failure(
                Error(ErrorCode::DDSError, "WaitSet topology is poisoned"));
        }
        if (waiting_) {
            return Result<void>::failure(
                Error(ErrorCode::Busy, "WaitSet already has an active wait"));
        }
        waiting_ = true;
        return Result<void>::success();
    }

    void end_wait() noexcept {
        std::lock_guard lock(mutex_);
        waiting_ = false;
    }

    std::uint64_t topology_generation() const noexcept {
        return topology_generation_.load(std::memory_order_acquire);
    }

    Result<void> wait_for_notification(
        std::chrono::steady_clock::time_point deadline, std::uint64_t observed_wake_generation) {
        eprosima::fastdds::dds::ConditionSeq active_conditions;
        eprosima::fastrtps::types::ReturnCode_t result;
        {
            std::unique_lock topology_lock(topology_handoff_mutex_);
            const auto reconciled = [this] { return active_topology_mutations_ == 0; };
            if (deadline == std::chrono::steady_clock::time_point::max()) {
                topology_handoff_cv_.wait(topology_lock, reconciled);
            } else if (!topology_handoff_cv_.wait_until(topology_lock, deadline, reconciled)) {
                // Do not clear the control wake for an unfinished mutation.
                return Result<void>::success();
            }
            if (poisoned_.load(std::memory_order_acquire) || context_->is_shutdown() ||
                is_closing()) {
                return Result<void>::success();
            }
            std::lock_guard lock(native_mutex_);
            if (!wake_->clear_if_unchanged(observed_wake_generation))
                return Result<void>::success();
            topology_lock.unlock();
            auto timeout = eprosima::fastrtps::c_TimeInfinite;
            if (deadline != std::chrono::steady_clock::time_point::max()) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) return Result<void>::success();
                // Recompute after the handoff; its duration must not extend
                // the caller's absolute deadline. Clamp only the native slice.
                const auto max_native =
                    std::chrono::seconds(std::numeric_limits<std::int32_t>::max());
                const auto remaining = std::min(
                    deadline - now,
                    std::chrono::duration_cast<std::chrono::steady_clock::duration>(max_native));
                const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(remaining);
                constexpr std::int64_t kNanosPerSecond = 1000000000LL;
                timeout = eprosima::fastrtps::Duration_t(
                    static_cast<std::int32_t>(ns.count() / kNanosPerSecond),
                    static_cast<std::uint32_t>(ns.count() % kNanosPerSecond));
            }
            result = native_wait_set_.wait(active_conditions, timeout);
        }
        if (result == eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK ||
            result == eprosima::fastrtps::types::ReturnCode_t::RETCODE_TIMEOUT)
            return Result<void>::success();
        return Result<void>::failure(impl::to_error(result, "Fast DDS WaitSet wait failed"));
    }

    Result<void> wait_for_notification(std::uint64_t observed_wake_generation) {
        return wait_for_notification(
            std::chrono::steady_clock::time_point::max(), observed_wake_generation);
    }

    Result<void> repair_control_guard_if_needed() {
        if (wake_->exhausted.load(std::memory_order_acquire))
            return Result<void>::failure(
                Error(ErrorCode::ResourceExhausted, "WaitSet wake generation exhausted"));
        if (wake_->allocation_failed.exchange(false, std::memory_order_acq_rel))
            throw std::bad_alloc();
        if (!wake_->broken.load(std::memory_order_acquire)) return Result<void>::success();
        std::lock_guard lock(native_mutex_);
        if (!wake_->broken.load(std::memory_order_acquire)) return Result<void>::success();
        bool replaced;
        try {
            replaced = wake_->replace(native_wait_set_);
        } catch (...) {
            if (wake_->repair_failed.load(std::memory_order_acquire))
                poisoned_.store(true, std::memory_order_release);
            throw;
        }
        if (!replaced) {
            poisoned_.store(true, std::memory_order_release);
            return Result<void>::failure(
                Error(ErrorCode::DDSError, "Fast DDS control guard replacement failed"));
        }
        note_topology_mutation();
        return Result<void>::success();
    }

private:
    class TopologyMutationGuard {
    public:
        explicit TopologyMutationGuard(WaitSetState& state) noexcept : state_(state) {
            {
                std::lock_guard lock(state_.topology_handoff_mutex_);
                ++state_.active_topology_mutations_;
            }
            // This notification is intentionally after publication.  A
            // waiter that consumes it must observe the in-flight mutation.
            state_.wake_->wake();
        }

        ~TopologyMutationGuard() noexcept {
            state_.note_topology_mutation();
            {
                std::lock_guard lock(state_.topology_handoff_mutex_);
                --state_.active_topology_mutations_;
            }
            state_.topology_handoff_cv_.notify_all();
            state_.wake_->wake();
        }

        TopologyMutationGuard(const TopologyMutationGuard&) = delete;
        TopologyMutationGuard& operator=(const TopologyMutationGuard&) = delete;

    private:
        WaitSetState& state_;
    };

    void note_topology_mutation() noexcept {
        auto generation = topology_generation_.load(std::memory_order_acquire);
        while (true) {
            if (generation == std::numeric_limits<std::uint64_t>::max()) {
                poisoned_.store(true, std::memory_order_release);
                return;
            }
            if (topology_generation_.compare_exchange_weak(
                    generation, generation + 1, std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                return;
            }
        }
    }

    /// Attach one constituent reader's StatusCondition to the native WaitSet.
    AttachResult attach_single_reader_condition(
        Registration& registration, std::size_t index) noexcept {
        const auto& reader = registration.readers[index];
        if (!registration.reader_interested(index) ||
            !reader->blocking_enabled.load(std::memory_order_acquire)) {
            return AttachResult::Attached;
        }
        std::unique_lock<std::mutex> reader_lock(reader->reader_mutex);
        if (reader->closing.load(std::memory_order_acquire) || reader->reader == nullptr) {
            return AttachResult::Closing;
        }
        auto* condition = &reader->reader->get_statuscondition();
        bool attached = false;
        {
            std::lock_guard lock(native_mutex_);
            try {
                if (condition->set_enabled_statuses(
                        eprosima::fastdds::dds::StatusMask::data_available()) !=
                    eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK)
                    return AttachResult::DDSError;
                // Keep every condition whose attach was attempted until a
                // conclusive detach, including errors after native mutation.
                registration.reader_conditions[index] = condition;
                attached = native_wait_set_.attach_condition(*condition) ==
                           eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
            } catch (...) {
                attached = false;
            }
        }
        reader_lock.unlock();
        if (!attached) return AttachResult::DDSError;
        return AttachResult::Attached;
    }

    /// Attach every constituent reader that currently blocks on data.
    AttachResult attach_reader_conditions(Registration& registration) noexcept {
        AttachResult outcome = AttachResult::Attached;
        for (std::size_t index = 0; index < registration.readers.size(); ++index) {
            const auto result = attach_single_reader_condition(registration, index);
            if (result == AttachResult::Attached) continue;
            outcome = result;
            break;
        }
        return outcome;
    }

    bool detach_native_condition(eprosima::fastdds::dds::Condition& condition) noexcept {
        std::lock_guard lock(native_mutex_);
        try {
            return native_wait_set_.detach_condition(condition) ==
                   eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
        } catch (...) {
            return false;
        }
    }

public:
    std::vector<std::shared_ptr<Registration>> snapshot() const {
        std::vector<std::shared_ptr<Registration>> registrations;
        std::lock_guard lock(mutex_);
        registrations.reserve(registrations_.size());
        for (const auto& entry : registrations_) {
            if (entry.second->committed &&
                entry.second->phase.load(std::memory_order_acquire) == RegistrationPhase::Attached)
                registrations.push_back(entry.second);
        }
        return registrations;
    }

    bool commit_ready(
        const std::vector<std::pair<std::shared_ptr<Registration>, std::uint64_t>>& ready,
        std::uint64_t observed_topology) noexcept {
        std::lock_guard lock(topology_handoff_mutex_);
        if (active_topology_mutations_ != 0 || topology_generation() != observed_topology)
            return false;
        // begin_wait() guarantees one consumer. No allocation or topology
        // mutation may intervene between validation and consuming triggers.
        for (const auto& candidate : ready) {
            const auto& registration = candidate.first;
            if (registration->guard && registration->kind != WaitableKind::Event &&
                registration->kind != WaitableKind::TimeJumpEvent)
                (void)registration->guard->consume_trigger(candidate.second);
        }
        return true;
    }

    bool is_closing() const noexcept {
        std::lock_guard lock(mutex_);
        return closing_;
    }

    std::shared_ptr<impl::Context> context_;
    const std::uint64_t wait_set_id_;
    std::shared_ptr<WaitSetWake> wake_{std::make_shared<WaitSetWake>()};

    mutable impl::RankedMutex<impl::LockRank::WaitSetTopology> mutex_;
    impl::RankedMutex<impl::LockRank::WaitSetReconciliation> native_mutex_;
    std::uint64_t next_registration_id_{1};
    std::uint64_t shutdown_callback_id_{0};
    bool control_condition_attached_{false};
    bool closing_{false};
    bool waiting_{false};
    std::atomic<bool> poisoned_{false};
    std::atomic<std::uint64_t> topology_generation_{1};
    std::mutex topology_handoff_mutex_;
    std::condition_variable topology_handoff_cv_;
    std::size_t active_topology_mutations_{0};
    std::unordered_map<std::uint64_t, std::shared_ptr<Registration>> registrations_;
    // Destroy native references before the registrations/control guards they
    // can still reference after an indeterminate detach or repair failure.
    eprosima::fastdds::dds::WaitSet native_wait_set_;
};

class WaitActivityGuard {
public:
    explicit WaitActivityGuard(std::shared_ptr<WaitSetState> context) noexcept
    : context_(std::move(context)) {}
    ~WaitActivityGuard() noexcept { context_->end_wait(); }

    WaitActivityGuard(const WaitActivityGuard&) = delete;
    WaitActivityGuard& operator=(const WaitActivityGuard&) = delete;

private:
    std::shared_ptr<WaitSetState> context_;
};

inline Result<std::uint64_t> add_guard(
    const std::shared_ptr<WaitSetState>& context, const std::shared_ptr<GuardConditionState>& guard,
    WaitableKind kind) {
    if (guard->context() != context->context_) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::InvalidArgument, "Waitable belongs to another Context"));
    }
    const auto operation = context->context_->try_acquire_operation();
    if (!operation) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto registration = context->add(guard, {}, nullptr, nullptr, kind);
    if (!registration) return Result<std::uint64_t>::failure(std::move(registration.error()));
    return registration;
}

inline Result<std::uint64_t> add_timer(
    const std::shared_ptr<WaitSetState>& context, const std::shared_ptr<impl::TimerState>& timer) {
    if (timer->context() != context->context_) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::InvalidArgument, "Waitable belongs to another Context"));
    }
    const auto operation = context->context_->try_acquire_operation();
    if (!operation) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto registration = context->add(nullptr, {}, timer, nullptr, WaitableKind::Timer);
    if (!registration) return Result<std::uint64_t>::failure(std::move(registration.error()));
    return registration;
}

inline Result<std::uint64_t> add_graph_event(
    const std::shared_ptr<WaitSetState>& context,
    const std::shared_ptr<impl::GraphEventState>& graph_event) {
    if (graph_event->context() != context->context_) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::InvalidArgument, "Waitable belongs to another Context"));
    }
    const auto operation = context->context_->try_acquire_operation();
    if (!operation) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto registration = context->add(nullptr, {}, nullptr, graph_event, WaitableKind::GraphEvent);
    if (!registration) return Result<std::uint64_t>::failure(std::move(registration.error()));
    return registration;
}

/// Register one composite token backed by one or more reader channels.
inline Result<std::uint64_t> add_readers(
    const std::shared_ptr<WaitSetState>& context,
    std::vector<std::shared_ptr<impl::ReaderWaitState>> readers, WaitableKind kind,
    std::function<std::uint32_t()> logical_detail = {},
    std::function<std::optional<std::chrono::steady_clock::time_point>()> runtime_deadline = {}) {
    if (readers.empty()) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::InvalidArgument, "Waitable has no readable channel"));
    }
    for (const auto& reader : readers) {
        if (reader->context() != context->context_) {
            return Result<std::uint64_t>::failure(
                Error(ErrorCode::InvalidArgument, "Waitable belongs to another Context"));
        }
    }
    const auto operation = context->context_->try_acquire_operation();
    if (!operation) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto registration = context->add(
        nullptr, std::move(readers), nullptr, nullptr, kind, std::move(logical_detail),
        std::move(runtime_deadline));
    if (!registration) return Result<std::uint64_t>::failure(std::move(registration.error()));
    return registration;
}

inline Result<std::uint64_t> add_reader(
    const std::shared_ptr<WaitSetState>& context,
    const std::shared_ptr<impl::ReaderWaitState>& reader, WaitableKind kind) {
    return add_readers(context, {reader}, kind);
}

}  // namespace impl

class WaitSet::Impl {
public:
    explicit Impl(std::shared_ptr<impl::WaitSetState> context) noexcept
    : context_(std::move(context)) {}

    ~Impl() noexcept { context_->close(); }
    Result<WaitableRegistration> add(const std::shared_ptr<GuardConditionState>&, WaitableKind);
    Result<WaitableRegistration> add(const std::shared_ptr<impl::ReaderWaitState>&, WaitableKind);
    Result<WaitableRegistration> add(const std::shared_ptr<impl::TimerState>&, WaitableKind);
    Result<WaitableRegistration> add(const std::shared_ptr<impl::GraphEventState>&, WaitableKind);
    /// Register one Action aggregate token backed by several reader channels.
    Result<WaitableRegistration> add_composite(
        const std::vector<std::shared_ptr<impl::ReaderWaitState>>&, WaitableKind,
        std::function<std::uint32_t()> logical_detail = {},
        std::function<std::optional<std::chrono::steady_clock::time_point>()> runtime_deadline =
            {});
    Result<void> remove(WaitableRegistration registration);
    Result<void> set_interest(WaitableRegistration registration, std::uint32_t detail_mask);
    Result<WaitResult> wait(WaitTimeout);
    std::shared_ptr<impl::LogicalWaitObserver> logical_observer() const { return context_->wake_; }

private:
    std::shared_ptr<impl::WaitSetState> context_;
};

}  // namespace dmw

#endif  // DMW_IMPL__WAIT_SET_IMPL_HPP_
