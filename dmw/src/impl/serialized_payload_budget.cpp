#include "impl/serialized_payload_budget.hpp"

namespace dmw::impl {

Result<SerializedPayloadBudget::Lease>
SerializedPayloadBudget::reserve(const std::shared_ptr<SerializedPayloadBudget> &pool,
                                 std::size_t bytes) {
    if (!pool) {
        return Result<Lease>::failure(
            Error(ErrorCode::InvalidState, "Missing serialized payload budget"));
    }
    std::lock_guard<std::mutex> lock(pool->mutex_);
    if (bytes > pool->max_single_) {
        return Result<Lease>::failure(
            Error(ErrorCode::ResourceExhausted, "Single object exceeds serialized payload limit"));
    }
    const std::uint64_t add = static_cast<std::uint64_t>(bytes);
    if (add > static_cast<std::uint64_t>(pool->max_total_) - pool->current_) {
        return Result<Lease>::failure(
            Error(ErrorCode::ResourceExhausted, "Aggregate serialized payload budget exhausted"));
    }
    pool->current_ += add;
    return Result<Lease>::success(Lease(pool, bytes));
}

void SerializedPayloadBudget::release(std::size_t bytes) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t sub = static_cast<std::uint64_t>(bytes);
    current_ = (sub >= current_) ? 0 : (current_ - sub);
}

} // namespace dmw::impl
