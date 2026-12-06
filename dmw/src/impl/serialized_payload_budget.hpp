#ifndef DMW_IMPL_SERIALIZED_PAYLOAD_BUDGET_HPP_
#define DMW_IMPL_SERIALIZED_PAYLOAD_BUDGET_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

#include "dmw/result.hpp"

namespace dmw::impl {

class SerializedPayloadBudget {
public:
    SerializedPayloadBudget(std::size_t max_single, std::size_t max_total) noexcept
        : max_single_(max_single), max_total_(max_total) {}

    class Lease {
    public:
        Lease() noexcept = default;
        Lease(std::shared_ptr<SerializedPayloadBudget> pool, std::size_t bytes) noexcept
            : pool_(std::move(pool)), bytes_(bytes) {}
        ~Lease() noexcept { release(); }

        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;

        Lease(Lease &&other) noexcept : pool_(std::move(other.pool_)), bytes_(other.bytes_) {
            other.bytes_ = 0;
        }
        Lease &operator=(Lease &&other) noexcept {
            if (this != &other) {
                release();
                pool_ = std::move(other.pool_);
                bytes_ = other.bytes_;
                other.bytes_ = 0;
            }
            return *this;
        }

        void release() noexcept {
            if (pool_ && bytes_ > 0) {
                pool_->release(bytes_);
            }
            pool_.reset();
            bytes_ = 0;
        }

        std::size_t bytes() const noexcept { return bytes_; }

    private:
        std::shared_ptr<SerializedPayloadBudget> pool_;
        std::size_t bytes_{0};
    };

    static Result<Lease> reserve(const std::shared_ptr<SerializedPayloadBudget> &pool,
                                 std::size_t bytes);

    std::size_t max_single() const noexcept { return max_single_; }
    std::size_t max_total() const noexcept { return max_total_; }

private:
    void release(std::size_t bytes) noexcept;

    const std::size_t max_single_;
    const std::size_t max_total_;
    mutable std::mutex mutex_;
    std::uint64_t current_{0};
};

} // namespace dmw::impl

#endif
