#ifndef DCLPY_OWNED_SAMPLE_BUDGET_HPP_
#define DCLPY_OWNED_SAMPLE_BUDGET_HPP_

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>

#include "error.hpp"

namespace dclpy {
enum class PayloadClass { Ordinary, GoalControl, CancelControl };

// Context-owned logical Provider storage, independent of DMW's immutable CDR
// budget. Leases contain no Python references and remain valid after shutdown.
class OwnedSampleBudget {
public:
    OwnedSampleBudget(std::size_t single = 16777216, std::size_t total = 134217728,
                      std::size_t control = 33554432, std::size_t control_single = 1048576,
                      std::size_t cancel = 8388608)
        : single_(single), total_(total), control_(control), control_single_(control_single),
          cancel_(cancel) {
        if (!single || !total || !control || !control_single || !cancel || single > total ||
            control >= total || control_single > single || cancel >= control)
            throw MiddlewareFailure(
                dmw::Error(dmw::ErrorCode::InvalidArgument, "Invalid owned sample budget"));
    }

    class Lease {
    public:
        Lease() noexcept = default;
        Lease(std::shared_ptr<OwnedSampleBudget> owner, std::size_t bytes) noexcept
            : owner_(std::move(owner)), bytes_(bytes) {}
        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;
        Lease(Lease &&other) noexcept
            : owner_(std::move(other.owner_)), bytes_(std::exchange(other.bytes_, 0)) {}
        Lease &operator=(Lease &&other) noexcept {
            if (this != &other) {
                release();
                owner_ = std::move(other.owner_);
                bytes_ = std::exchange(other.bytes_, 0);
            }
            return *this;
        }
        ~Lease() noexcept { release(); }
        void release() noexcept {
            if (!owner_)
                return;
            {
                std::lock_guard lock(owner_->mutex_);
                owner_->used_ -= bytes_;
            }
            owner_.reset();
            bytes_ = 0;
        }

    private:
        std::shared_ptr<OwnedSampleBudget> owner_;
        std::size_t bytes_{0};
    };

    static Lease reserve(const std::shared_ptr<OwnedSampleBudget> &owner, std::size_t bytes,
                         PayloadClass kind = PayloadClass::Ordinary) {
        if (!owner)
            throw std::logic_error("Owned sample budget is missing");
        std::lock_guard lock(owner->mutex_);
        const auto single =
            kind == PayloadClass::Ordinary ? owner->single_ : owner->control_single_;
        const auto limit = kind == PayloadClass::Ordinary      ? owner->total_ - owner->control_
                           : kind == PayloadClass::GoalControl ? owner->total_ - owner->cancel_
                                                               : owner->total_;
        if (bytes > single || owner->used_ > limit || bytes > limit - owner->used_) {
            if (owner->rejects_ != std::numeric_limits<std::size_t>::max())
                ++owner->rejects_;
            throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ResourceExhausted,
                                               "Provider owned sample capacity exhausted"));
        }
        owner->used_ += bytes;
        owner->high_watermark_ = std::max(owner->high_watermark_, owner->used_);
        return Lease(owner, bytes);
    }

    std::array<std::size_t, 4> snapshot() const noexcept {
        std::lock_guard lock(mutex_);
        return {used_, high_watermark_, rejects_, 0};
    }
    std::size_t max_sample() const noexcept { return single_; }

private:
    const std::size_t single_, total_, control_, control_single_, cancel_;
    mutable std::mutex mutex_;
    std::size_t used_{0}, high_watermark_{0}, rejects_{0};
};
} // namespace dclpy
#endif // DCLPY_OWNED_SAMPLE_BUDGET_HPP_
