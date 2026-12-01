#ifndef DMW_IMPL_BOUNDED_PAYLOAD_POOL_HPP_
#define DMW_IMPL_BOUNDED_PAYLOAD_POOL_HPP_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>

#include <fastdds/rtps/history/IPayloadPool.h>

namespace dmw::impl {

/// Shared by all endpoint pools in one Context. Charges actual retained blocks,
/// including their headers and padding, before allocation is attempted.
class HistoryPayloadBudget {
public:
    explicit HistoryPayloadBudget(std::size_t limit) noexcept : limit_(limit) {}
    bool reserve(std::size_t bytes) noexcept;
    void release(std::size_t bytes) noexcept;
    std::size_t used() const noexcept { return used_.load(std::memory_order_relaxed); }
    std::size_t limit() const noexcept { return limit_; }

private:
    const std::size_t limit_;
    std::atomic<std::size_t> used_{0};
};

/// Private candidate for a bounded equivalent of fixed native payload history.
/// Each cache change owns a distinct block; foreign payloads are copied rather
/// than sharing another endpoint's allocation or accounting. Not factory-enabled
/// until both supported native lines pass the controlled pool qualification.
class BoundedPayloadPool final : public eprosima::fastrtps::rtps::IPayloadPool {
public:
    struct Snapshot {
        std::size_t blocks;
        std::size_t bytes;
        std::size_t peak_bytes;
        std::uint64_t quota_rejections;
        std::uint64_t allocation_failures;
        std::uint32_t largest_capacity;
        std::uint64_t copied_payloads;
    };

    BoundedPayloadPool(
        std::shared_ptr<HistoryPayloadBudget> context_budget, std::uint32_t max_capacity,
        std::size_t max_blocks, std::size_t max_bytes) noexcept;
    ~BoundedPayloadPool() noexcept override;

    bool get_payload(
        std::uint32_t size, eprosima::fastrtps::rtps::CacheChange_t& change) noexcept override;
    bool get_payload(
        eprosima::fastrtps::rtps::SerializedPayload_t& source,
        eprosima::fastrtps::rtps::IPayloadPool*& source_owner,
        eprosima::fastrtps::rtps::CacheChange_t& change) noexcept override;
    bool release_payload(eprosima::fastrtps::rtps::CacheChange_t& change) noexcept override;
    Snapshot snapshot() const noexcept;

    static std::size_t allocation_size(std::uint32_t capacity) noexcept;

private:
    struct Block;
    std::shared_ptr<HistoryPayloadBudget> context_budget_;
    const std::uint32_t max_capacity_;
    const std::size_t max_blocks_;
    const std::size_t max_bytes_;
    mutable std::mutex mutex_;
    Snapshot state_{};
};

}  // namespace dmw::impl

#endif  // DMW_IMPL_BOUNDED_PAYLOAD_POOL_HPP_
