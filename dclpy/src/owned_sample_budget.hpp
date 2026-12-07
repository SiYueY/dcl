#ifndef DCLPY_OWNED_SAMPLE_BUDGET_HPP_
#define DCLPY_OWNED_SAMPLE_BUDGET_HPP_

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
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
        Lease(std::shared_ptr<OwnedSampleBudget> owner, std::size_t bytes,
              PayloadClass kind) noexcept
            : owner_(std::move(owner)), bytes_(bytes), kind_(kind) {}
        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;
        Lease(Lease &&other) noexcept
            : owner_(std::move(other.owner_)), bytes_(std::exchange(other.bytes_, 0)),
              kind_(other.kind_) {}
        Lease &operator=(Lease &&other) noexcept {
            if (this != &other) {
                release();
                owner_ = std::move(other.owner_);
                bytes_ = std::exchange(other.bytes_, 0);
                kind_ = other.kind_;
            }
            return *this;
        }
        ~Lease() noexcept { release(); }
        std::size_t bytes() const noexcept { return bytes_; }
        PayloadClass kind() const noexcept { return kind_; }
        const std::shared_ptr<OwnedSampleBudget>& owner() const noexcept { return owner_; }
        void shrink(std::size_t bytes) {
            if (!owner_ || bytes > bytes_) throw std::logic_error("Invalid receive reservation shrink");
            std::shared_ptr<const std::function<void()>> wake;
            {
                std::lock_guard lock(owner_->mutex_);
                const auto difference = bytes_ - bytes;
                owner_->used_ -= difference;
                if (kind_ == PayloadClass::Ordinary) owner_->ordinary_used_ -= difference;
                if (kind_ == PayloadClass::CancelControl) owner_->cancel_used_ -= difference;
                bytes_ = bytes;
                wake = owner_->wake_;
            }
            if (wake) (*wake)();
        }
        void release() noexcept {
            if (!owner_)
                return;
            std::shared_ptr<const std::function<void()>> wake;
            {
                std::lock_guard lock(owner_->mutex_);
                owner_->used_ -= bytes_;
                if (kind_ == PayloadClass::Ordinary)
                    owner_->ordinary_used_ -= bytes_;
                if (kind_ == PayloadClass::CancelControl)
                    owner_->cancel_used_ -= bytes_;
                wake = owner_->wake_;
            }
            owner_.reset();
            bytes_ = 0;
            if (wake) (*wake)();
        }

    private:
        std::shared_ptr<OwnedSampleBudget> owner_;
        std::size_t bytes_{0};
        PayloadClass kind_{PayloadClass::Ordinary};
    };

    static Lease reserve(const std::shared_ptr<OwnedSampleBudget> &owner, std::size_t bytes,
                         PayloadClass kind = PayloadClass::Ordinary) {
        return reserve_impl(owner, bytes, kind, false);
    }

    // Internal tracking records are not samples, but share the ordinary
    // aggregate byte budget and cannot consume protocol control reserves.
    static Lease reserve_metadata(const std::shared_ptr<OwnedSampleBudget>& owner, std::size_t bytes) {
        return reserve_impl(owner, bytes, PayloadClass::Ordinary, true);
    }

private:
    static Lease reserve_impl(const std::shared_ptr<OwnedSampleBudget>& owner, std::size_t bytes,
                              PayloadClass kind, bool metadata) {
        if (!owner)
            throw std::logic_error("Owned sample budget is missing");
        std::lock_guard lock(owner->mutex_);
        const auto single =
            kind == PayloadClass::Ordinary ? owner->single_ : owner->control_single_;
        const auto ordinary_limit = owner->total_ - owner->control_;
        const auto noncancel_limit = owner->total_ - owner->cancel_;
        const auto noncancel_used = owner->used_ - owner->cancel_used_;
        if ((!metadata && bytes > single) || bytes > owner->total_ - owner->used_ ||
            (kind == PayloadClass::Ordinary && bytes > ordinary_limit - owner->ordinary_used_) ||
            (kind != PayloadClass::CancelControl && bytes > noncancel_limit - noncancel_used)) {
            if (owner->rejects_ != std::numeric_limits<std::size_t>::max())
                ++owner->rejects_;
            throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ResourceExhausted,
                                               "Provider owned sample capacity exhausted"));
        }
        owner->used_ += bytes;
        if (kind == PayloadClass::Ordinary)
            owner->ordinary_used_ += bytes;
        if (kind == PayloadClass::CancelControl)
            owner->cancel_used_ += bytes;
        owner->high_watermark_ = std::max(owner->high_watermark_, owner->used_);
        return Lease(owner, bytes, kind);
    }

public:
    std::array<std::size_t, 4> snapshot() const noexcept {
        std::lock_guard lock(mutex_);
        return {used_, high_watermark_, rejects_, drops_};
    }
    std::size_t max_sample() const noexcept { return single_; }
    std::size_t max_control_sample() const noexcept { return control_single_; }
    bool available(std::size_t bytes, PayloadClass kind = PayloadClass::Ordinary) const noexcept {
        std::lock_guard lock(mutex_);
        const auto single = kind == PayloadClass::Ordinary ? single_ : control_single_;
        return bytes <= single && bytes <= total_ - used_ &&
               (kind != PayloadClass::Ordinary || bytes <= total_ - control_ - ordinary_used_) &&
               (kind == PayloadClass::CancelControl || bytes <= total_ - cancel_ - (used_ - cancel_used_));
    }
    void set_wake(std::shared_ptr<const std::function<void()>> wake) {
        std::lock_guard lock(mutex_);
        wake_ = std::move(wake);
    }
    void record_drop() noexcept {
        std::lock_guard lock(mutex_);
        if (drops_ != std::numeric_limits<std::size_t>::max()) ++drops_;
    }

private:
    const std::size_t single_, total_, control_, control_single_, cancel_;
    mutable std::mutex mutex_;
    std::size_t used_{0}, ordinary_used_{0}, cancel_used_{0}, high_watermark_{0}, rejects_{0}, drops_{0};
    std::shared_ptr<const std::function<void()>> wake_;
};
} // namespace dclpy
#endif // DCLPY_OWNED_SAMPLE_BUDGET_HPP_
