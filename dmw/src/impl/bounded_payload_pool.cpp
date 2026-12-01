#include "impl/bounded_payload_pool.hpp"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

#include <fastdds/rtps/common/CacheChange.h>

#include "impl/native_payload_operation.hpp"

namespace dmw::impl {

bool HistoryPayloadBudget::reserve(std::size_t bytes) noexcept {
    auto used = used_.load(std::memory_order_relaxed);
    do {
        if (used > limit_ || bytes > limit_ - used) return false;
    } while (!used_.compare_exchange_weak(used, used + bytes, std::memory_order_relaxed));
    return true;
}

void HistoryPayloadBudget::release(std::size_t bytes) noexcept {
    const auto previous = used_.fetch_sub(bytes, std::memory_order_relaxed);
    assert(previous >= bytes);
    (void)previous;
}

struct alignas(std::max_align_t) BoundedPayloadPool::Block {
    BoundedPayloadPool* owner;
    std::size_t bytes;
};

BoundedPayloadPool::BoundedPayloadPool(
    std::shared_ptr<HistoryPayloadBudget> context_budget, std::uint32_t max_capacity,
    std::size_t max_blocks, std::size_t max_bytes) noexcept
: context_budget_(std::move(context_budget)),
  max_capacity_(max_capacity),
  max_blocks_(max_blocks),
  max_bytes_(max_bytes) {}

BoundedPayloadPool::~BoundedPayloadPool() noexcept {
    // The native owner must retire every change before releasing its pool.
    assert(state_.blocks == 0 && state_.bytes == 0);
}

std::size_t BoundedPayloadPool::allocation_size(std::uint32_t capacity) noexcept {
    constexpr auto alignment = alignof(Block);
    const auto size = static_cast<std::size_t>(capacity);
    if (size > std::numeric_limits<std::size_t>::max() - sizeof(Block) - (alignment - 1)) return 0;
    return sizeof(Block) + ((size + alignment - 1) / alignment) * alignment;
}

bool BoundedPayloadPool::get_payload(
    std::uint32_t size, eprosima::fastrtps::rtps::CacheChange_t& change) noexcept {
    if (change.payload_owner() || change.serializedPayload.data) return false;
    const auto bytes = allocation_size(size);
    std::lock_guard lock(mutex_);
    if (size == 0 || size > max_capacity_ || bytes == 0 || state_.blocks >= max_blocks_ ||
        bytes > max_bytes_ || state_.bytes > max_bytes_ - bytes || !context_budget_ ||
        !context_budget_->reserve(bytes)) {
        ++state_.quota_rejections;
        NativePayloadOperation::record(NativePayloadOperation::Failure::Quota);
        return false;
    }
    void* storage = nullptr;
    try {
        storage = ::operator new(bytes);
    } catch (const std::bad_alloc&) {
        context_budget_->release(bytes);
        ++state_.allocation_failures;
        NativePayloadOperation::record(NativePayloadOperation::Failure::Allocation);
        return false;
    }
    auto* block = new (storage) Block{this, bytes};
    auto& payload = change.serializedPayload;
    payload.data = reinterpret_cast<unsigned char*>(block + 1);
    // Report the requested native capacity, not allocator/header slack. Logical
    // CDR admission is separate from the native fragment/alignment capacity.
    payload.max_size = size;
    payload.length = 0;
    payload.pos = 0;
    payload.encapsulation = CDR_BE;
    change.payload_owner(this);
    ++state_.blocks;
    state_.bytes += bytes;
    state_.peak_bytes = std::max(state_.peak_bytes, state_.bytes);
    state_.largest_capacity = std::max(state_.largest_capacity, size);
    return true;
}

bool BoundedPayloadPool::get_payload(
    eprosima::fastrtps::rtps::SerializedPayload_t& source,
    eprosima::fastrtps::rtps::IPayloadPool*& source_owner,
    eprosima::fastrtps::rtps::CacheChange_t& change) noexcept {
    (void)source_owner;
    if (!source.data || source.length == 0 || source.length > source.max_size) return false;
    if (!get_payload(source.length, change)) return false;
    auto& target = change.serializedPayload;
    std::memcpy(target.data, source.data, source.length);
    target.length = source.length;
    target.encapsulation = source.encapsulation;
    target.pos = source.pos;
    {
        std::lock_guard lock(mutex_);
        ++state_.copied_payloads;
    }
    return true;
}

bool BoundedPayloadPool::release_payload(eprosima::fastrtps::rtps::CacheChange_t& change) noexcept {
    if (change.payload_owner() != this || !change.serializedPayload.data) return false;
    auto* block = reinterpret_cast<Block*>(change.serializedPayload.data) - 1;
    if (block->owner != this) return false;
    const auto bytes = block->bytes;
    {
        std::lock_guard lock(mutex_);
        assert(state_.blocks > 0 && state_.bytes >= bytes);
        // Return memory before its charge, so concurrent admission cannot
        // transiently exceed the Context's retained allocation budget.
        block->~Block();
        ::operator delete(block);
        --state_.blocks;
        state_.bytes -= bytes;
        context_budget_->release(bytes);
    }
    auto& payload = change.serializedPayload;
    payload.data = nullptr;
    payload.max_size = 0;
    payload.length = 0;
    payload.pos = 0;
    payload.encapsulation = CDR_BE;
    change.payload_owner(nullptr);
    return true;
}

BoundedPayloadPool::Snapshot BoundedPayloadPool::snapshot() const noexcept {
    std::lock_guard lock(mutex_);
    return state_;
}

}  // namespace dmw::impl
