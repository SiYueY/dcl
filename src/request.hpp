#pragma once

#include "response.hpp"

#include <fastrtps/rtps/common/Guid.h>
#include <fastrtps/rtps/common/SampleIdentity.h>

#include <chrono>
#include <cstdint>
#include <memory>

namespace dds {

class PendingRequest {
public:
    PendingRequest(
        uint64_t id, std::chrono::steady_clock::time_point deadline,
        std::shared_ptr<ResponseFutureState> future,
        eprosima::fastrtps::rtps::GUID_t request_writer_guid,
        eprosima::fastrtps::rtps::GUID_t response_reader_guid);

    uint64_t id() const noexcept { return id_; }
    std::chrono::steady_clock::time_point deadline() const noexcept { return deadline_; }
    const std::shared_ptr<ResponseFutureState>& future() const noexcept { return future_; }
    bool is_committed() const noexcept { return committed_; }
    void commit(const eprosima::fastrtps::rtps::SampleIdentity& identity) noexcept;
    bool matches_response(const eprosima::fastrtps::rtps::SampleIdentity& related) const noexcept;

private:
    uint64_t id_ = 0;
    std::chrono::steady_clock::time_point deadline_;
    std::shared_ptr<ResponseFutureState> future_;
    eprosima::fastrtps::rtps::SampleIdentity request_identity_{};
    eprosima::fastrtps::rtps::GUID_t request_writer_guid_{};
    eprosima::fastrtps::rtps::GUID_t response_reader_guid_{};
    bool committed_ = false;
};

}  // namespace dds
