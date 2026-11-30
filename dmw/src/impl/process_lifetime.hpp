#ifndef DMW_IMPL__FASTDDS__PROCESS_RUNTIME_HPP_
#define DMW_IMPL__FASTDDS__PROCESS_RUNTIME_HPP_

#include <cassert>
#include <cstddef>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>
#include <utility>

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantListener.hpp>
#include <fastdds/dds/publisher/DataWriterListener.hpp>
#include <fastdds/dds/subscriber/DataReaderListener.hpp>

#include "impl/discovery_graph.hpp"
#include "impl/context_outcome.hpp"
#include "impl/retained_listener.hpp"

namespace dmw {

namespace impl {

class Context;

/// Process-lifetime owner for DDS objects whose deletion was not confirmed.
///
/// Fast DDS can retain callbacks and endpoint bindings after a failed delete.
/// Releasing the corresponding C++ listener in that state would turn a
/// recoverable DDS failure into a use-after-free.  The retention owner intentionally
/// has process lifetime: quarantined objects are only safe to release at the
/// Fast DDS process termination barrier.
class ProcessLifetime final {
    struct QuarantinedParticipant {
        // Null only when native creation threw before returning its handle.
        eprosima::fastdds::dds::DomainParticipant* participant{nullptr};
        std::unique_ptr<DiscoveryListener> listener;
        QuarantinedParticipant* next{nullptr};
        std::shared_ptr<ContextOutcome> outcome{std::make_shared<ContextOutcome>()};
        Context* backing{nullptr};
    };

public:
    class RootReservation {
    public:
        RootReservation() noexcept = default;
        ~RootReservation() noexcept { reset(); }
        RootReservation(const RootReservation&) = delete;
        RootReservation& operator=(const RootReservation&) = delete;
        RootReservation(RootReservation&& other) noexcept
        : owner_(std::exchange(other.owner_, nullptr)), node_(std::move(other.node_)) {}
        RootReservation& operator=(RootReservation&& other) noexcept {
            if (this != &other) {
                reset();
                owner_ = std::exchange(other.owner_, nullptr);
                node_ = std::move(other.node_);
            }
            return *this;
        }
        explicit operator bool() const noexcept { return owner_ != nullptr; }
        const std::shared_ptr<ContextOutcome>& outcome() const noexcept { return node_->outcome; }
        bool commit() const noexcept {
            if (owner_ == nullptr) return false;
            std::lock_guard<std::mutex> lock(owner_->mutex_);
            return !owner_->fault_latched_;
        }

    private:
        friend class ProcessLifetime;
        RootReservation(
            ProcessLifetime& owner, std::unique_ptr<QuarantinedParticipant> node) noexcept
        : owner_(&owner), node_(std::move(node)) {}
        void reset() noexcept {
            if (owner_ != nullptr) {
                {
                    std::lock_guard<std::mutex> lock(owner_->mutex_);
                    --owner_->live_roots_;
                }
                owner_ = nullptr;
            }
            node_.reset();
        }
        ProcessLifetime* owner_{nullptr};
        std::unique_ptr<QuarantinedParticipant> node_;
    };

    static ProcessLifetime& instance() noexcept {
        // Immortal storage without a first-use heap allocation in noexcept
        // cleanup. Its retained native objects must not run static destructors.
        alignas(ProcessLifetime) static unsigned char storage[sizeof(ProcessLifetime)];
        static auto* lifetime = new (static_cast<void*>(storage)) ProcessLifetime();
        return *lifetime;
    }

    RootReservation reserve_root() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (fault_latched_) return {};
        }
        auto node = std::make_unique<QuarantinedParticipant>();
        std::lock_guard<std::mutex> lock(mutex_);
        if (fault_latched_) return {};
        ++live_roots_;
        return RootReservation(*this, std::move(node));
    }

    void retain_participant(
        RootReservation reservation, eprosima::fastdds::dds::DomainParticipant* participant,
        std::unique_ptr<DiscoveryListener> listener = {}, Context* backing = nullptr) noexcept {
        if (participant == nullptr) return;
        retain_reserved_root(std::move(reservation), participant, std::move(listener), backing);
    }

    /// A throwing native create may lose its handle before returning. Preserve
    /// the borrowed listener and the admitted root slot without attempting an
    /// unprovable delete. Unknown native allocations remain accounted for at
    /// the process boundary; no native ownership is guessed from an exception.
    void retain_unknown_participant(
        RootReservation reservation, std::unique_ptr<DiscoveryListener> listener) noexcept {
        auto outcome = reservation.outcome();
        auto* callbacks = listener.get();
        retain_reserved_root(std::move(reservation), nullptr, std::move(listener), nullptr);
        if (callbacks) callbacks->close_and_drain();
        outcome->complete_shutdown();
    }

    std::size_t quarantined_participant_count() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return retained_roots_;
    }

    template <class Listener>
    void retain_writer_listener(std::unique_ptr<Listener> listener) noexcept {
        retain_listener(std::move(listener));
    }

    template <class Listener>
    void retain_reader_listener(std::unique_ptr<Listener> listener) noexcept {
        retain_listener(std::move(listener));
    }

private:
    friend class ProcessLifetimeTestAccess;
    ProcessLifetime() = default;

    mutable std::mutex mutex_;
    bool fault_latched_{false};
    std::size_t live_roots_{0};
    std::size_t retained_roots_{0};
    QuarantinedParticipant* participants_{nullptr};
    RetainedListener* listeners_{nullptr};

    void retain_reserved_root(
        RootReservation reservation, eprosima::fastdds::dds::DomainParticipant* participant,
        std::unique_ptr<DiscoveryListener> listener, Context* backing) noexcept {
        assert(reservation.owner_ == this && reservation.node_);
        auto outcome = reservation.node_->outcome;
        outcome->record_fault();
        reservation.node_->participant = participant;
        reservation.node_->listener = std::move(listener);
        reservation.node_->backing = backing;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            fault_latched_ = true;
            reservation.node_->next = participants_;
            participants_ = reservation.node_.release();
            reservation.owner_ = nullptr;
            ++retained_roots_;
        }
        outcome->retained();
    }

    template <class Listener>
    void retain_listener(std::unique_ptr<Listener> listener) noexcept {
        static_assert(std::is_base_of_v<RetainedListener, Listener>);
        if (!listener) return;
        auto* node = static_cast<RetainedListener*>(listener.get());
        std::lock_guard<std::mutex> lock(mutex_);
        node->next_ = listeners_;
        listeners_ = node;
        (void)listener.release();
    }
};

}  // namespace impl
}  // namespace dmw

#endif  // DMW_IMPL__FASTDDS__PROCESS_RUNTIME_HPP_
