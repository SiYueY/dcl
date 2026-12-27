#include "request.hpp"

#include <utility>

namespace dds {

PendingRequest::PendingRequest(
    uint64_t id, std::chrono::steady_clock::time_point deadline,
    std::shared_ptr<ResponseFutureState> future,
    eprosima::fastrtps::rtps::GUID_t request_writer_guid,
    eprosima::fastrtps::rtps::GUID_t response_reader_guid)
: id_(id),
  deadline_(deadline),
  future_(std::move(future)),
  request_writer_guid_(request_writer_guid),
  response_reader_guid_(response_reader_guid) {}

void PendingRequest::commit(const eprosima::fastrtps::rtps::SampleIdentity& identity) noexcept {
    request_identity_ = identity;
    committed_ = true;
}

bool PendingRequest::matches_response(
    const eprosima::fastrtps::rtps::SampleIdentity& related) const noexcept {
    if (!committed_) return false;
    if (request_identity_.sequence_number() != related.sequence_number()) return false;
    const auto& related_writer_guid = related.writer_guid();
    return related_writer_guid == response_reader_guid_ ||
           related_writer_guid == request_writer_guid_;
}

}  // namespace dds
