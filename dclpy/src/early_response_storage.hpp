#ifndef DCLPY_EARLY_RESPONSE_STORAGE_HPP_
#define DCLPY_EARLY_RESPONSE_STORAGE_HPP_

#include <algorithm>
#include <limits>
#include <memory>

#include "dmw/request_id.hpp"
#include "owned_sample_budget.hpp"

namespace dclpy {

// An early response owns this fixed-capacity native candidate array. Reserve
// bytes before allocation; removing an ID never allocates/copies a Python set.
// The logical entry header includes RequestId and the response, kind,
// candidate and backing owner fields of the larger Action entry;
// it is a logical owned-storage model, not a CPython RSS accounting promise.
class EarlyResponseStorage {
public:
    EarlyResponseStorage(const std::shared_ptr<OwnedSampleBudget>& budget, std::size_t capacity)
        : bytes_(OwnedSampleBudget::reserve_metadata(budget, storage_bytes(capacity))),
          candidates_(std::make_unique<std::size_t[]>(capacity)), capacity_(capacity) {}
    EarlyResponseStorage(const EarlyResponseStorage&) = delete;
    EarlyResponseStorage& operator=(const EarlyResponseStorage&) = delete;

    static std::size_t storage_bytes(std::size_t capacity) {
        constexpr auto header = sizeof(EarlyResponseStorage) + sizeof(dmw::RequestId) + 4 * sizeof(std::size_t);
        if (!capacity || capacity > (std::numeric_limits<std::size_t>::max() - header) / sizeof(std::size_t))
            throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ResourceExhausted,
                                               "Early response candidate storage size is invalid"));
        return header + capacity * sizeof(std::size_t);
    }
    void append(std::size_t id) {
        if (size_ == capacity_)
            throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ProtocolFault,
                                               "Early response candidate reservation changed"));
        candidates_[size_++] = id;
    }
    bool contains(std::size_t id) const noexcept {
        return std::find(begin(), end(), id) != end();
    }
    void discard(std::size_t id) noexcept {
        const auto found = std::find(candidates_.get(), candidates_.get() + size_, id);
        if (found != candidates_.get() + size_) *found = candidates_[--size_];
    }
    std::size_t size() const noexcept { return size_; }
    std::size_t bytes() const noexcept { return bytes_.bytes(); }
    const std::size_t* begin() const noexcept { return candidates_.get(); }
    const std::size_t* end() const noexcept { return candidates_.get() + size_; }
private:
    OwnedSampleBudget::Lease bytes_;
    std::unique_ptr<std::size_t[]> candidates_;
    const std::size_t capacity_;
    std::size_t size_{0};
};
} // namespace dclpy
#endif // DCLPY_EARLY_RESPONSE_STORAGE_HPP_
