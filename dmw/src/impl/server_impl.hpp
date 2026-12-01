#ifndef DMW_IMPL__SERVER_IMPL_HPP_
#define DMW_IMPL__SERVER_IMPL_HPP_

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/rtps/common/SampleIdentity.h>

#include "dmw/server.hpp"
#include "impl/context.hpp"
#include "impl/reader_wait_state.hpp"
#include "impl/response.hpp"
#include "impl/temporary_sample.hpp"

namespace dmw {

namespace impl {

/// RC-05 authoritative disposition of one private Server response write path.
enum class ResponseDisposition {
    /// Native writer accepted the response sample; pending request is retired.
    Accepted,
    /// Target client response reader was confirmed Removed before native write;
    /// write was suppressed and pending request is retired.
    SuppressedTargetGone,
    /// Failure occurred strictly before native write() was entered; pending
    /// request has been restored to Pending and MAY be retried with the same
    /// RequestId and immutable response.
    ProvenPreCommitFailure,
    /// Native write() was entered and returned false or threw; commit outcome
    /// is unprovable. Request is moved to FaultCleanup (never Pending) and MUST
    /// NOT be retried.
    IndeterminateFailure
};

struct ResponseWriteOutcome {
    ResponseDisposition disposition{ResponseDisposition::ProvenPreCommitFailure};
    std::optional<Error> error;
};

}  // namespace impl

class Server::Impl {
public:
    Impl(
        std::shared_ptr<impl::Context> context, eprosima::fastdds::dds::DataReader* request_reader,
        eprosima::fastdds::dds::DataWriter* response_writer, std::string service_name,
        std::size_t max_pending_requests, MessageType request_type, MessageType response_type,
        std::shared_ptr<impl::ResponseState> response_state,
        std::unique_ptr<impl::ResponseWriterListener> response_listener, impl::Topic request_topic,
        impl::Topic response_topic, impl::LocalEndpointRegistration request_metadata,
        impl::LocalEndpointRegistration response_metadata)
    : context_(context),
      request_reader_(request_reader),
      response_writer_(response_writer),
      service_name_(std::move(service_name)),
      max_pending_requests_(max_pending_requests),
      request_type_(std::move(request_type)),
      response_type_(std::move(response_type)),
      response_state_(std::move(response_state)),
      response_listener_(std::move(response_listener)),
      request_wait_state_(
          std::make_shared<impl::ReaderWaitState>(std::move(context), request_reader)),
      request_topic_(std::move(request_topic)),
      response_topic_(std::move(response_topic)),
      request_metadata_(std::move(request_metadata)),
      response_metadata_(std::move(response_metadata)) {
        const std::weak_ptr<impl::ResponseState> weak_response = response_state_;
        shutdown_callback_id_ = context_->register_shutdown_callback([weak_response] {
            if (const auto state = weak_response.lock()) state->notify_shutdown();
        });
    }
    ~Impl() noexcept;

    void retain_node_entities(std::shared_ptr<impl::EntityReservation> reservation) noexcept {
        node_entities_ = std::move(reservation);
    }

    void adopt_entity_reservation(impl::EntityReservation reservation) noexcept {
        entities_ = std::move(reservation);
    }

    std::string_view service_name() const noexcept { return service_name_; }
    Result<bool> read_request(void* request, RequestId& request_id);
    Result<void> write_response(const RequestId& request_id, const void* response);
    Result<void> discard_request(const RequestId& request_id);

    // Internal claim/write split lets Action remove its result association at
    // the write claim's linearization point, without holding protocol locks
    // during discovery waits or DDS serialization.
    Result<eprosima::fastrtps::rtps::SampleIdentity> claim_response(const RequestId& request_id);
    impl::ResponseWriteOutcome write_claimed_response_detailed(
        const RequestId& request_id,
        const eprosima::fastrtps::rtps::SampleIdentity& sample_identity, const void* response);
    impl::ResponseWriteOutcome write_response_detailed(
        const RequestId& request_id, const void* response);
    Result<void> write_claimed_response(
        const RequestId& request_id,
        const eprosima::fastrtps::rtps::SampleIdentity& sample_identity, const void* response);
    /// Retire a FaultCleanup entry once its fault owner has completed safe cleanup.
    bool retire_fault_request(const RequestId& request_id) noexcept;
    Result<void> check_pending_request(const RequestId& request_id);
    Result<Qos> request_actual_qos() const;
    Result<Qos> response_actual_qos() const;
    const std::shared_ptr<impl::ReaderWaitState>& wait_state() const noexcept {
        return request_wait_state_;
    }

private:
    enum class PendingPhase { Pending, Responding, FaultCleanup };

    struct PendingRequest {
        eprosima::fastrtps::rtps::SampleIdentity sample_identity;
        PendingPhase phase{PendingPhase::Pending};
    };

    bool reserve_request_slot(bool& became_full) noexcept {
        std::lock_guard lock(pending_mutex_);
        if (pending_.size() + reservations_ >= max_pending_requests_) return false;
        ++reservations_;
        became_full = pending_.size() + reservations_ == max_pending_requests_;
        return true;
    }

    bool release_request_reservation() noexcept {
        std::lock_guard lock(pending_mutex_);
        --reservations_;
        return pending_.size() + reservations_ + 1 == max_pending_requests_;
    }

    bool release_pending_request(const RequestId& request_id) noexcept {
        std::lock_guard lock(pending_mutex_);
        const auto was_full = pending_.size() + reservations_ == max_pending_requests_;
        pending_.erase(request_id);
        return was_full;
    }

    void mark_fault_cleanup(const RequestId& request_id) noexcept {
        std::lock_guard lock(pending_mutex_);
        const auto found = pending_.find(request_id);
        if (found != pending_.end()) found->second.phase = PendingPhase::FaultCleanup;
    }

    std::shared_ptr<impl::Context> context_;
    impl::Context::OperationGuard cleanup_;
    std::shared_ptr<impl::EntityReservation> node_entities_;
    impl::EntityReservation entities_;
    eprosima::fastdds::dds::DataReader* request_reader_;
    eprosima::fastdds::dds::DataWriter* response_writer_;
    std::string service_name_;
    std::size_t max_pending_requests_;
    MessageType request_type_;
    MessageType response_type_;
    std::shared_ptr<impl::ResponseState> response_state_;
    std::unique_ptr<impl::ResponseWriterListener> response_listener_;
    std::shared_ptr<impl::ReaderWaitState> request_wait_state_;
    std::uint64_t shutdown_callback_id_{0};
    std::mutex request_read_mutex_;
    std::unique_ptr<impl::TemporarySample> request_scratch_;
    impl::Topic request_topic_;
    impl::Topic response_topic_;
    impl::LocalEndpointRegistration request_metadata_;
    impl::LocalEndpointRegistration response_metadata_;
    impl::RankedMutex<impl::LockRank::PendingRequest> pending_mutex_;
    std::size_t reservations_{0};
    std::unordered_map<RequestId, PendingRequest, RequestIdHash> pending_;
};

}  // namespace dmw

#endif  // DMW_IMPL__SERVER_IMPL_HPP_
