#include <array>
#include <atomic>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <thread>
#include <vector>

#include <fastdds/rtps/common/CacheChange.h>

#include "impl/bounded_payload_pool.hpp"
#include "impl/native_payload_operation.hpp"

namespace {
thread_local bool reject_allocation = false;
}

void* operator new(std::size_t size) {
    if (reject_allocation) throw std::bad_alloc();
    if (auto* storage = std::malloc(size == 0 ? 1 : size)) return storage;
    throw std::bad_alloc();
}
void operator delete(void* data) noexcept { std::free(data); }
void operator delete(void* data, std::size_t) noexcept { std::free(data); }

int main() {
    using dmw::impl::BoundedPayloadPool;
    using dmw::impl::HistoryPayloadBudget;
    using eprosima::fastrtps::rtps::CacheChange_t;
    const auto block_size = BoundedPayloadPool::allocation_size(33);
    assert(block_size > 33);
    auto context = std::make_shared<HistoryPayloadBudget>(3 * block_size);
    BoundedPayloadPool first(context, 33, 2, 2 * block_size);
    BoundedPayloadPool second(context, 33, 2, 2 * block_size);
    CacheChange_t a, b, c, refused;
    assert(!first.get_payload(0, refused));
    assert(!first.get_payload(34, refused));
    assert(!refused.payload_owner() && !refused.serializedPayload.data);
    assert(context->used() == 0);
    assert(first.get_payload(33, a));
    assert(first.get_payload(33, b));
    assert(!first.get_payload(1, refused));
    assert(second.get_payload(33, c));
    assert(context->used() == context->limit());
    assert(!second.get_payload(1, refused));
    assert(!second.release_payload(a));
    assert(a.payload_owner() == &first);
    assert(context->used() == 3 * block_size);
    assert(first.release_payload(a));
    assert(!first.release_payload(a));
    assert(!a.payload_owner() && !a.serializedPayload.data);
    assert(second.release_payload(c));
    assert(first.release_payload(b));
    assert(context->used() == 0);

    using dmw::impl::NativePayloadOperation;
    {
        NativePayloadOperation outer;
        {
            NativePayloadOperation operation;
            reject_allocation = true;
            assert(!first.get_payload(33, a));
            reject_allocation = false;
            assert(operation.failure() == NativePayloadOperation::Failure::Allocation);
            bool threw = false;
            try {
                operation.rethrow_allocation();
            } catch (const std::bad_alloc&) {
                threw = true;
            }
            assert(threw);
        }
        assert(outer.failure() == NativePayloadOperation::Failure::None);
    }
    assert(first.snapshot().allocation_failures == 1);
    assert(first.snapshot().blocks == 0 && context->used() == 0);
    // Known quota failures must not attempt allocation or consume an OOM slot.
    {
        NativePayloadOperation operation;
        reject_allocation = true;
        assert(!first.get_payload(34, a));
        reject_allocation = false;
        assert(operation.failure() == NativePayloadOperation::Failure::Quota);
        operation.rethrow_allocation();
    }
    assert(first.snapshot().allocation_failures == 1);

    assert(first.get_payload(33, a));
    std::memset(a.serializedPayload.data, 57, 33);
    a.serializedPayload.length = 33;
    a.serializedPayload.encapsulation = CDR_LE;
    auto* source_data = a.serializedPayload.data;
    eprosima::fastrtps::rtps::IPayloadPool* owner = &first;
    assert(second.get_payload(a.serializedPayload, owner, b));
    assert(owner == &first && a.serializedPayload.data == source_data);
    assert(b.serializedPayload.data != source_data);
    assert(b.serializedPayload.length == 33 && b.serializedPayload.encapsulation == CDR_LE);
    assert(std::memcmp(source_data, b.serializedPayload.data, 33) == 0);
    assert(first.release_payload(a));
    assert(b.serializedPayload.data[32] == 57);
    assert(second.release_payload(b));
    assert(context->used() == 0);

    eprosima::fastrtps::rtps::SerializedPayload_t stack_source;
    std::array<unsigned char, 8> bytes{0, 1, 2, 3, 4, 5, 6, 7};
    stack_source.data = bytes.data();
    stack_source.length = stack_source.max_size = bytes.size();
    owner = nullptr;
    assert(first.get_payload(stack_source, owner, a));
    assert(!owner && stack_source.data == bytes.data());
    assert(first.release_payload(a));
    // SerializedPayload_t normally owns its buffer; the input here was borrowed.
    stack_source.data = nullptr;

    std::atomic<std::size_t> successes{0};
    std::vector<std::thread> workers;
    for (std::size_t index = 0; index < 8; ++index) {
        workers.emplace_back([&, index] {
            auto& pool = index % 2 == 0 ? first : second;
            for (int iteration = 0; iteration < 1000; ++iteration) {
                CacheChange_t change;
                if (pool.get_payload(33, change)) {
                    ++successes;
                    assert(context->used() <= context->limit());
                    assert(pool.release_payload(change));
                }
            }
        });
    }
    for (auto& worker : workers) worker.join();
    assert(successes > 0);
    assert(context->used() == 0);
    for (auto* pool : {&first, &second}) {
        auto state = pool->snapshot();
        assert(state.blocks == 0 && state.bytes == 0 && state.peak_bytes <= 2 * block_size);
    }
    HistoryPayloadBudget boundary(std::numeric_limits<std::size_t>::max());
    assert(boundary.reserve(std::numeric_limits<std::size_t>::max()));
    assert(!boundary.reserve(1));
    boundary.release(std::numeric_limits<std::size_t>::max());
    assert(boundary.used() == 0);
}
