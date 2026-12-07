#ifndef DCLPY_GOAL_STORAGE_BUDGET_HPP_
#define DCLPY_GOAL_STORAGE_BUDGET_HPP_

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "error.hpp"

namespace dclpy {

// Long-lived Action storage is independent of transient response/control
// capacity. A lease follows one physical backing, including delivery owners.
class GoalStorageBudget {
public:
    GoalStorageBudget(std::size_t total = 134217728, std::size_t per_server = 33554432)
        : total_(total), per_server_(per_server) {
        if (!per_server || per_server > total)
            throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidArgument, "Invalid Goal storage budget"));
    }

    class Lease {
    public:
        Lease() noexcept = default;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&& other) noexcept
            : owner_(std::move(other.owner_)), server_(other.server_), bytes_(other.bytes_) {}
        Lease& operator=(Lease&& other) noexcept {
            if (this != &other) {
                release();
                owner_ = std::move(other.owner_);
                server_ = other.server_;
                bytes_ = other.bytes_;
            }
            return *this;
        }
        ~Lease() noexcept { release(); }
        const std::shared_ptr<GoalStorageBudget>& owner() const noexcept { return owner_; }
        std::uint64_t server() const noexcept { return server_; }
        std::size_t bytes() const noexcept { return bytes_; }
        void shrink(std::size_t bytes) {
            if (!owner_ || !bytes || bytes > bytes_) throw std::logic_error("Invalid Goal receive shrink");
            std::shared_ptr<const std::function<void()>> wake;
            {
                std::lock_guard lock(owner_->mutex_);
                const auto difference = bytes_ - bytes;
                owner_->used_ -= difference;
                owner_->servers_.find(server_)->second -= difference;
                bytes_ = bytes;
                wake = owner_->wake_;
            }
            if (wake) (*wake)();
        }
    private:
        friend class GoalStorageBudget;
        void release() noexcept {
            if (!owner_) return;
            std::shared_ptr<const std::function<void()>> wake;
            {
                std::lock_guard lock(owner_->mutex_);
                auto found = owner_->servers_.find(server_);
                owner_->used_ -= bytes_;
                found->second -= bytes_;
                if (!found->second) owner_->servers_.erase(found);
                wake = owner_->wake_;
            }
            owner_.reset();
            if (wake) (*wake)();
        }
        std::shared_ptr<GoalStorageBudget> owner_;
        std::uint64_t server_{0};
        std::size_t bytes_{0};
    };

    static Lease reserve(const std::shared_ptr<GoalStorageBudget>& owner,
                         std::uint64_t server, std::size_t bytes) {
        if (!owner || !server || !bytes)
            throw std::logic_error("Missing Goal storage owner or size");
        std::lock_guard lock(owner->mutex_);
        const auto found = owner->servers_.find(server);
        const auto current = found == owner->servers_.end() ? 0 : found->second;
        if (bytes > owner->total_ - owner->used_ || bytes > owner->per_server_ - current) {
            if (owner->rejects_ != std::numeric_limits<std::size_t>::max()) ++owner->rejects_;
            throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ResourceExhausted, "Goal storage capacity exhausted"));
        }
        // Allocate the map entry before activating the lease/counters.
        owner->servers_[server] = current + bytes;
        owner->used_ += bytes;
        owner->high_watermark_ = std::max(owner->high_watermark_, owner->used_);
        Lease lease;
        lease.owner_ = owner;
        lease.server_ = server;
        lease.bytes_ = bytes;
        return lease;
    }

    std::array<std::size_t, 4> snapshot() const noexcept {
        std::lock_guard lock(mutex_);
        return {used_, high_watermark_, rejects_, drops_};
    }
    bool available(std::uint64_t server, std::size_t bytes) const noexcept {
        std::lock_guard lock(mutex_);
        const auto found = servers_.find(server);
        const auto current = found == servers_.end() ? 0 : found->second;
        return server && bytes && bytes <= total_ - used_ && bytes <= per_server_ - current;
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
    const std::size_t total_, per_server_;
    mutable std::mutex mutex_;
    std::unordered_map<std::uint64_t, std::size_t> servers_;
    std::size_t used_{0}, high_watermark_{0}, rejects_{0}, drops_{0};
    std::shared_ptr<const std::function<void()>> wake_;
};
} // namespace dclpy
#endif // DCLPY_GOAL_STORAGE_BUDGET_HPP_
