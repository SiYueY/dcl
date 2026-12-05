#include "impl/client_impl.hpp"
#include "impl/payload_admission.hpp"
#include "impl/native_payload_operation.hpp"

#include <memory>
#include <new>
#include <string_view>
#include <utility>
#include <fastdds/dds/subscriber/SampleInfo.hpp>
#include <fastdds/rtps/common/WriteParams.h>

#include "dmw/error.hpp"
#include "impl/identity.hpp"
#include "impl/deadline.hpp"
#include "impl/process_lifetime.hpp"
#include "impl/native_endpoint_cleanup.hpp"
#include "impl/qos.hpp"
#include "impl/return_code.hpp"
#include "impl/temporary_sample.hpp"

namespace dmw {

Client::Impl::~Impl() noexcept {
    cleanup_ = context_->acquire_cleanup();
    service_subscription_.close_and_drain();
    if (shutdown_callback_id_ != 0) {
        context_->unregister_shutdown_callback(shutdown_callback_id_);
        shutdown_callback_id_ = 0;
    }
    if (!response_wait_state_->close()) context_->record_native_fault();
    if (!impl::release_reader(
            *context_, response_reader_, [this] { response_listener_->close_and_drain(); })) {
        impl::ProcessLifetime::instance().retain_reader_listener(std::move(response_listener_));
    }
    response_reader_ = nullptr;
    if (!impl::release_writer(
            *context_, request_writer_, [this] { request_listener_->close_and_drain(); })) {
        impl::ProcessLifetime::instance().retain_writer_listener(std::move(request_listener_));
    }
    request_writer_ = nullptr;
}

Result<RequestId> Client::Impl::write_request(const void* request) {
    if (request == nullptr)
        return Result<RequestId>::failure(
            Error(ErrorCode::InvalidArgument, "Request must not be null"));
    const auto operation = context_->try_acquire_operation();
    if (!operation)
        return Result<RequestId>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    eprosima::fastrtps::rtps::WriteParams params;
    // ROS 2 Fast DDS service requests carry the response reader GUID in the
    // related identity.  It lets the Server correlate a response with the
    // exact reader instead of merely with the Client's request writer.
    params.related_sample_identity().writer_guid() = response_reader_->guid();
    auto admitted = impl::preflight_payload(*context_, request_type_, request);
    if (!admitted) return Result<RequestId>::failure(std::move(admitted.error()));
    impl::NativeSample sample(
        request_type_, impl::NativeSample::Kind::TypedInput, request, admitted.value());
    impl::NativePayloadOperation payload_operation;
    const auto written = request_writer_->write(&sample, params);
    sample.rethrow_allocation();
    payload_operation.rethrow_allocation();
    if (payload_operation.failure() == impl::NativePayloadOperation::Failure::Quota)
        return Result<RequestId>::failure(
            Error(ErrorCode::ResourceExhausted, "Native payload budget exhausted"));
    if (!written)
        return Result<RequestId>::failure(
            Error(ErrorCode::DDSError, "Fast DDS request write failed"));
    auto request_id = impl::to_request_id(params.sample_identity());
    if (!request_id) {
        return Result<RequestId>::failure(
            Error(ErrorCode::DDSError, "Fast DDS request write returned an unknown sequence"));
    }
    request_id->client_gid = impl::to_gid(response_reader_->guid());
    return Result<RequestId>::success(*request_id);
}

Result<bool> Client::Impl::read_response(void* response, RequestId& request_id) {
    if (response == nullptr)
        return Result<bool>::failure(
            Error(ErrorCode::InvalidArgument, "Response must not be null"));
    const auto operation = context_->try_acquire_operation();
    if (!operation)
        return Result<bool>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    std::lock_guard read_lock(response_read_mutex_);
    auto remaining = response_reader_->get_unread_count();
    while (remaining-- != 0U) {
        if (!response_scratch_) {
            auto sample = impl::TemporarySample::create(response_type_);
            if (!sample) return Result<bool>::failure(std::move(sample.error()));
            response_scratch_ = std::make_unique<impl::TemporarySample>(std::move(sample.value()));
        }
        eprosima::fastdds::dds::SampleInfo info;
        impl::NativeSample sample(
            response_type_, impl::NativeSample::Kind::TypedOutput, response_scratch_->data());
        const auto result = response_reader_->take_next_sample(&sample, &info);
        sample.rethrow_allocation();
        if (sample.failure == impl::NativeSample::Failure::Resource)
            return Result<bool>::failure(
                Error(ErrorCode::ResourceExhausted, "Received sample exceeds the payload limit"));
        if (result == eprosima::fastrtps::types::ReturnCode_t::RETCODE_NO_DATA)
            return Result<bool>::success(false);
        if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK)
            return Result<bool>::failure(impl::to_error(result, "Fast DDS response take failed"));
        if (!info.valid_data) continue;
        if (!sample.valid)
            return Result<bool>::failure(Error(
                ErrorCode::ProtocolFault, "Native response reader returned an undecoded sample"));
        const auto& related_guid = info.related_sample_identity.writer_guid();
        if (related_guid != request_writer_->guid() && related_guid != response_reader_->guid()) {
            continue;
        }
        const auto response_id = impl::to_request_id(info.related_sample_identity);
        if (!response_id) continue;
        auto committed = response_scratch_->commit_to(response);
        if (!committed) {
            return Result<bool>::failure(std::move(committed.error()));
        }
        request_id = *response_id;
        return Result<bool>::success(true);
    }
    return Result<bool>::success(false);
}

Result<bool> Client::Impl::service_is_available() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<bool>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }

    if (context_->runtime_mode() == RuntimeMode::ROS2) {
        const auto& metadata = context_->graph_metadata();
        if (!metadata) {
            return Result<bool>::failure(
                Error(ErrorCode::DDSError, "ROS 2 graph metadata transport is unavailable"));
        }
        metadata->ingest_pending();
    }

    if (request_state_->is_degraded()) {
        return Result<bool>::failure(
            Error(ErrorCode::DDSError, "Service discovery context is unavailable"));
    }
    return Result<bool>::success(request_state_->is_available());
}

Result<Qos> Client::Impl::request_actual_qos() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation)
        return Result<Qos>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    eprosima::fastdds::dds::DataWriterQos qos;
    const auto result = request_writer_->get_qos(qos);
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<Qos>::failure(
            impl::to_error(result, "Fast DDS client request writer QoS query failed"));
    }
    return impl::from_neutral_qos(qos);
}

Result<Qos> Client::Impl::response_actual_qos() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation)
        return Result<Qos>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    eprosima::fastdds::dds::DataReaderQos qos;
    const auto result = response_reader_->get_qos(qos);
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<Qos>::failure(
            impl::to_error(result, "Fast DDS client response reader QoS query failed"));
    }
    return impl::from_neutral_qos(qos);
}

Result<AvailabilityWaitToken> Client::Impl::prepare_availability_wait() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<AvailabilityWaitToken>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return Result<AvailabilityWaitToken>::success(service_wait_state_->prepare());
}

Result<void> Client::Impl::interrupt_waits() {
    service_wait_state_->interrupt();
    return Result<void>::success();
}

Result<bool> Client::Impl::wait_for_service(WaitTimeout timeout) const {
    auto token = prepare_availability_wait();
    if (!token) return Result<bool>::failure(std::move(token.error()));
    return wait_for_service(timeout, token.value());
}

Result<bool> Client::Impl::wait_for_service(
    WaitTimeout timeout, const AvailabilityWaitToken& token) const {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<bool>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    const auto state = service_wait_state_;
    if (!state->owns(token)) {
        return Result<bool>::failure(
            Error(ErrorCode::InvalidArgument, "Availability token belongs to another endpoint"));
    }
    const auto deadline = impl::steady_deadline(timeout);

    while (true) {
        std::uint64_t observed_revision = 0;
        {
            std::lock_guard lock(state->mutex);
            if (context_->is_shutdown()) {
                return Result<bool>::failure(
                    Error(ErrorCode::ContextShutdown, "Context is shut down"));
            }
            if (state->interrupted(token)) {
                return Result<bool>::failure(
                    Error(ErrorCode::Interrupted, "Availability wait interrupted"));
            }
            observed_revision = state->revision;
        }

        // The ROS graph metadata reader is drained by service_is_available().
        // Keep this check outside the wait-state mutex because folding metadata
        // into DiscoveryGraph may synchronously wake this same wait state.
        auto available = service_is_available();
        if (!available || available.value() || timeout.kind() == WaitTimeout::Kind::Poll) {
            return available;
        }

        std::unique_lock lock(state->mutex);
        if (context_->is_shutdown()) {
            return Result<bool>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
        }
        if (state->interrupted(token)) {
            return Result<bool>::failure(
                Error(ErrorCode::Interrupted, "Availability wait interrupted"));
        }
        if (state->revision != observed_revision) continue;

        const auto changed = [&] {
            return context_->is_shutdown() || state->interrupted(token) ||
                   state->revision != observed_revision;
        };
        const auto now = std::chrono::steady_clock::now();
        if (timeout.kind() == WaitTimeout::Kind::Finite && now >= deadline) {
            return Result<bool>::success(false);
        }
        // DDS historical data/match notifications are wake hints, not a
        // guarantee that every pending graph snapshot will wake this waiter.
        // Reconcile on the caller's thread while waiting, preserving the
        // original absolute deadline and immediate interruption/shutdown.
        auto next_check = now + std::chrono::milliseconds(20);
        if (timeout.kind() == WaitTimeout::Kind::Finite && deadline < next_check) {
            next_check = deadline;
        }
        state->cv.wait_until(lock, next_check, changed);
    }
}

}  // namespace dmw
