#ifndef DCLPY_OPERATION_BUDGET_HPP_
#define DCLPY_OPERATION_BUDGET_HPP_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

#include "error.hpp"

namespace dclpy {
enum class OperationKind { Ordinary, GoalControl, CancelControl };

// Shared by native tickets, response waits and await bridges. Shared leases
// transfer ownership across ACK without charging the same operation twice.
class OperationBudget {
public:
    OperationBudget(std::size_t total = 4096, std::size_t per_entity = 1024,
                    std::size_t control = 32, std::size_t cancel = 8)
        : total_(total), per_entity_(per_entity), control_(control), cancel_(cancel) {
        if (!per_entity || per_entity > total || !cancel || cancel >= control || control >= total)
            throw MiddlewareFailure(
                dmw::Error(dmw::ErrorCode::InvalidArgument, "Invalid operation budget"));
    }

    class Lease {
    public:
        ~Lease() noexcept {
            if (active_)
                owner_->release(entity_, kind_);
        }
        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;

    private:
        friend class OperationBudget;
        Lease(std::shared_ptr<OperationBudget> owner, std::uint64_t entity, OperationKind kind)
            : owner_(std::move(owner)), entity_(entity), kind_(kind) {}
        std::shared_ptr<OperationBudget> owner_;
        const std::uint64_t entity_;
        const OperationKind kind_;
        bool active_{false};
    };

    static std::shared_ptr<Lease> reserve(const std::shared_ptr<OperationBudget> &owner,
                                          std::uint64_t entity = 0,
                                          OperationKind kind = OperationKind::Ordinary) {
        if (!owner)
            throw std::logic_error("Operation budget is missing");
        std::lock_guard lock(owner->mutex_);
        const auto found = owner->entities_.find(entity);
        const auto entity_count = found == owner->entities_.end() ? 0 : found->second;
        if (owner->used_ == owner->total_ ||
            (kind == OperationKind::Ordinary &&
             owner->ordinary_used_ == owner->total_ - owner->control_) ||
            (kind != OperationKind::CancelControl &&
             owner->used_ - owner->cancel_used_ == owner->total_ - owner->cancel_) ||
            (kind == OperationKind::Ordinary && entity && entity_count == owner->per_entity_)) {
            if (owner->rejects_ != std::numeric_limits<std::size_t>::max())
                ++owner->rejects_;
            throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ResourceExhausted,
                                               "Pending operation capacity exhausted"));
        }
        // Inactive until every possibly allocating step has succeeded. Failure
        // destroys this lease without recursively locking the admission mutex.
        auto lease = std::shared_ptr<Lease>(new Lease(owner, entity, kind));
        if (entity && kind == OperationKind::Ordinary)
            ++owner->entities_[entity];
        ++owner->used_;
        if (kind == OperationKind::Ordinary)
            ++owner->ordinary_used_;
        if (kind == OperationKind::CancelControl)
            ++owner->cancel_used_;
        owner->high_watermark_ = std::max(owner->high_watermark_, owner->used_);
        lease->active_ = true;
        return lease;
    }

    bool available(std::uint64_t entity, OperationKind kind) const noexcept {
        std::lock_guard lock(mutex_);
        const auto found = entities_.find(entity);
        const auto count = found == entities_.end() ? 0 : found->second;
        return used_ < total_ &&
               (kind != OperationKind::Ordinary || ordinary_used_ < total_ - control_) &&
               (kind == OperationKind::CancelControl || used_ - cancel_used_ < total_ - cancel_) &&
               (kind != OperationKind::Ordinary || !entity || count < per_entity_);
    }

    std::array<std::size_t, 4> snapshot() const noexcept {
        std::lock_guard lock(mutex_);
        return {used_, high_watermark_, rejects_, 0};
    }

private:
    void release(std::uint64_t entity, OperationKind kind) noexcept {
        std::lock_guard lock(mutex_);
        --used_;
        if (kind == OperationKind::Ordinary) {
            --ordinary_used_;
            if (entity) {
                const auto found = entities_.find(entity);
                if (--found->second == 0)
                    entities_.erase(found);
            }
        }
        if (kind == OperationKind::CancelControl)
            --cancel_used_;
    }
    const std::size_t total_, per_entity_, control_, cancel_;
    mutable std::mutex mutex_;
    std::unordered_map<std::uint64_t, std::size_t> entities_;
    std::size_t used_{0}, ordinary_used_{0}, cancel_used_{0}, high_watermark_{0}, rejects_{0};
};
} // namespace dclpy
#endif // DCLPY_OPERATION_BUDGET_HPP_
