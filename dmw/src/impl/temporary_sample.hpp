#ifndef DMW_IMPL__TEMPORARY_SAMPLE_HPP_
#define DMW_IMPL__TEMPORARY_SAMPLE_HPP_

#include "impl/message_type_access.hpp"

#include <utility>
#include <atomic>
#include <cstdint>
#include <memory>
#include <new>

#include "dmw/error.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "dmw/result.hpp"

namespace dmw {

namespace impl {

class TemporarySample {
public:
    struct AllocationCounters {
        std::uint64_t sample_creations;
        std::uint64_t payload_allocations;
    };

    static AllocationCounters allocation_counters() noexcept {
        return {sample_creations_.load(std::memory_order_relaxed), 0};
    }

    static Result<TemporarySample> create(const MessageType& type) {
        const auto commit = dmw::fastdds::MessageTypeAdapter::receive_commit(type);
        if (!commit)
            return Result<TemporarySample>::failure(
                Error(ErrorCode::Unsupported, "Typed receive requires a safe provider commit"));
        const auto support = dmw::impl::MessageTypeAccess::codec(type);
        void* data = support->createData();
        if (data == nullptr) {
            return Result<TemporarySample>::failure(
                Error(ErrorCode::DDSError, "Fast DDS type support failed to allocate a sample"));
        }
        sample_creations_.fetch_add(1, std::memory_order_relaxed);
        return Result<TemporarySample>::success(TemporarySample(support, data, commit));
    }

    TemporarySample(const TemporarySample&) = delete;
    TemporarySample& operator=(const TemporarySample&) = delete;
    TemporarySample(TemporarySample&& other) noexcept
    : support_(std::move(other.support_)),
      data_(std::exchange(other.data_, nullptr)),
      receive_commit_(std::exchange(other.receive_commit_, nullptr)) {}
    TemporarySample& operator=(TemporarySample&& other) noexcept {
        if (this != &other) {
            reset();
            support_ = std::move(other.support_);
            data_ = std::exchange(other.data_, nullptr);
            receive_commit_ = std::exchange(other.receive_commit_, nullptr);
        }
        return *this;
    }
    ~TemporarySample() noexcept { reset(); }

    void* data() const noexcept { return data_; }

    Result<void> commit_to(void* destination) {
        if (receive_commit_ != nullptr) {
            using Status = dmw::fastdds::MessageTypeAdapter::ReceiveCommitStatus;
            switch (receive_commit_(data_, destination)) {
                case Status::Success:
                    return Result<void>::success();
                case Status::AllocationFailure:
                    throw std::bad_alloc();
                case Status::ResourceExhausted:
                    return Result<void>::failure(Error(
                        ErrorCode::ResourceExhausted,
                        "Receive commit provider resource exhausted"));
                case Status::Failed:
                    return Result<void>::failure(
                        Error(ErrorCode::DDSError, "Receive commit provider failed"));
            }
            return Result<void>::failure(
                Error(ErrorCode::ProtocolFault, "Invalid receive commit provider status"));
        }
        return Result<void>::failure(
            Error(ErrorCode::Unsupported, "Typed receive has no provider commit"));
    }

private:
    TemporarySample(
        eprosima::fastdds::dds::TypeSupport support, void* data,
        dmw::fastdds::MessageTypeAdapter::ReceiveCommit receive_commit) noexcept
    : support_(std::move(support)), data_(data), receive_commit_(receive_commit) {}
    void reset() noexcept {
        if (data_ != nullptr) {
            try {
                support_->deleteData(data_);
            } catch (...) {
            }
            data_ = nullptr;
        }
    }
    eprosima::fastdds::dds::TypeSupport support_;
    void* data_{nullptr};
    dmw::fastdds::MessageTypeAdapter::ReceiveCommit receive_commit_{nullptr};
    inline static std::atomic<std::uint64_t> sample_creations_{0};
};

}  // namespace impl
}  // namespace dmw

#endif  // DMW_IMPL__TEMPORARY_SAMPLE_HPP_
