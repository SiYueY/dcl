#include "impl/server_impl.hpp"
#include "impl/native_profile.hpp"
#include "impl/native_payload_operation.hpp"

#include <chrono>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>

#include <fastdds/dds/subscriber/SampleInfo.hpp>
#include <fastdds/dds/publisher/qos/DataWriterQos.hpp>
#include <fastdds/rtps/common/Time_t.h>
#include <fastdds/rtps/common/WriteParams.h>

#include "dmw/error.hpp"
#include "impl/identity.hpp"
#include "impl/process_lifetime.hpp"
#include "impl/native_endpoint_cleanup.hpp"
#include "impl/qos.hpp"
#include "impl/return_code.hpp"
#include "impl/temporary_sample.hpp"

namespace dmw {

namespace {

bool is_reader_guid(const eprosima::fastrtps::rtps::GUID_t& guid) noexcept {
    constexpr std::uint8_t kReaderEntityIdMask = 0x04U;
    return guid != eprosima::fastrtps::rtps::GUID_t::unknown() &&
           (guid.entityId.value[3] & kReaderEntityIdMask) != 0U;
}

Result<std::chrono::steady_clock::time_point> response_target_deadline(
    eprosima::fastdds::dds::DataWriter& writer) {
    eprosima::fastdds::dds::DataWriterQos qos;
    const auto result = writer.get_qos(qos);
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<std::chrono::steady_clock::time_point>::failure(
            impl::to_error(result, "Fast DDS response writer QoS query failed"));
    }

    const auto duration = qos.reliability().max_blocking_time;
    if (duration.is_infinite()) {
        return Result<std::chrono::steady_clock::time_point>::success(
            std::chrono::steady_clock::time_point::max());
    }
    if (duration.seconds < 0 || duration.nanosec >= 1000000000U) {
        return Result<std::chrono::steady_clock::time_point>::failure(Error(
            ErrorCode::DDSError, "Fast DDS response writer has an invalid max blocking time"));
    }
    constexpr std::int64_t kNanosecondsPerSecond = 1000000000LL;
    const auto seconds = static_cast<std::int64_t>(duration.seconds);
    if (seconds > std::numeric_limits<std::int64_t>::max() / kNanosecondsPerSecond) {
        return Result<std::chrono::steady_clock::time_point>::success(
            std::chrono::steady_clock::time_point::max());
    }
    const auto wait_duration = std::chrono::nanoseconds(
        seconds * kNanosecondsPerSecond + static_cast<std::int64_t>(duration.nanosec));
    const auto now = std::chrono::steady_clock::now();
    if (std::chrono::steady_clock::time_point::max() - now < wait_duration) {
        return Result<std::chrono::steady_clock::time_point>::success(
            std::chrono::steady_clock::time_point::max());
    }
    return Result<std::chrono::steady_clock::time_point>::success(now + wait_duration);
}

}  // namespace

Server::Impl::~Impl() noexcept {
    cleanup_ = context_->acquire_cleanup();
    if (!impl::release_writer(
            *context_, response_writer_, [this] { response_listener_->close_and_drain(); })) {
        impl::ProcessLifetime::instance().retain_writer_listener(std::move(response_listener_));
    }
    response_writer_ = nullptr;
    if (!request_wait_state_->close()) context_->record_native_fault();
    (void)impl::release_reader(*context_, request_reader_, [] {});
    request_reader_ = nullptr;
}

Result<Qos> Server::Impl::request_actual_qos() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation)
        return Result<Qos>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    eprosima::fastdds::dds::DataReaderQos qos;
    const auto result = request_reader_->get_qos(qos);
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<Qos>::failure(
            impl::to_error(result, "Fast DDS server request reader QoS query failed"));
    }
    return impl::from_neutral_qos(qos);
}

Result<Qos> Server::Impl::response_actual_qos() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation)
        return Result<Qos>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    eprosima::fastdds::dds::DataWriterQos qos;
    const auto result = response_writer_->get_qos(qos);
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<Qos>::failure(
            impl::to_error(result, "Fast DDS server response writer QoS query failed"));
    }
    return impl::from_neutral_qos(qos);
}

Result<bool> Server::Impl::read_request(void* request, RequestId& request_id) {
    if (request == nullptr)
        return Result<bool>::failure(Error(ErrorCode::InvalidArgument, "Request must not be null"));
    const auto operation = context_->try_acquire_operation();
    if (!operation)
        return Result<bool>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    std::lock_guard read_lock(request_read_mutex_);
    auto remaining = request_reader_->get_unread_count();
    while (remaining-- != 0U) {
        bool became_full = false;
        if (!reserve_request_slot(became_full))
            return Result<bool>::failure(Error(
                ErrorCode::ResourceExhausted, "Server pending request capacity is exhausted"));
        if (became_full) request_wait_state_->set_blocking_enabled(false);
        struct Reservation {
            Impl* owner;
            bool active{true};
            ~Reservation() noexcept {
                if (active && owner->release_request_reservation())
                    owner->request_wait_state_->set_blocking_enabled(true);
            }
        } reservation{this};

        if (!request_scratch_) {
            auto sample = impl::TemporarySample::create(request_type_);
            if (!sample) {
                return Result<bool>::failure(std::move(sample.error()));
            }
            request_scratch_ = std::make_unique<impl::TemporarySample>(std::move(sample.value()));
        }
        eprosima::fastdds::dds::SampleInfo info;
        impl::NativeSample sample(
            request_type_, impl::NativeSample::Kind::TypedOutput, request_scratch_->data());
        const auto result = request_reader_->take_next_sample(&sample, &info);
        sample.rethrow_allocation();
        if (sample.failure == impl::NativeSample::Failure::Resource)
            return Result<bool>::failure(
                Error(ErrorCode::ResourceExhausted, "Received sample exceeds the payload limit"));
        if (result == eprosima::fastrtps::types::ReturnCode_t::RETCODE_NO_DATA) {
            return Result<bool>::success(false);
        }
        if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
            return Result<bool>::failure(impl::to_error(result, "Fast DDS request take failed"));
        }
        if (!info.valid_data) {
            continue;
        }

        if (!sample.valid)
            return Result<bool>::failure(Error(
                ErrorCode::ProtocolFault, "Native request reader returned an undecoded sample"));

        auto id = impl::to_request_id(info.sample_identity);
        if (!id) {
            return Result<bool>::failure(
                Error(ErrorCode::DDSError, "Fast DDS request has an unknown sequence"));
        }
        auto response_identity = info.sample_identity;
        const auto& response_reader_guid = info.related_sample_identity.writer_guid();
        if (response_reader_guid != eprosima::fastrtps::rtps::GUID_t::unknown()) {
            id->client_gid = impl::to_gid(response_reader_guid);
            response_identity.writer_guid() = response_reader_guid;
        }

        bool inserted = false;
        std::exception_ptr insertion_error;
        {
            std::lock_guard lock(pending_mutex_);
            try {
                inserted =
                    pending_.emplace(*id, PendingRequest{response_identity, PendingPhase::Pending})
                        .second;
            } catch (...) {
                insertion_error = std::current_exception();
            }
            --reservations_;
            reservation.active = false;
        }
        if (insertion_error) {
            if (became_full) request_wait_state_->set_blocking_enabled(true);
            std::rethrow_exception(insertion_error);
        }
        if (!inserted) {
            if (became_full) request_wait_state_->set_blocking_enabled(true);
            continue;
        }

        try {
            auto committed = request_scratch_->commit_to(request);
            if (committed) {
                request_id = *id;
                return Result<bool>::success(true);
            }
            if (release_pending_request(*id)) request_wait_state_->set_blocking_enabled(true);
            return Result<bool>::failure(std::move(committed.error()));
        } catch (...) {
            if (release_pending_request(*id)) request_wait_state_->set_blocking_enabled(true);
            throw;
        }
    }
    return Result<bool>::success(false);
}

Result<void> Server::Impl::check_pending_request(const RequestId& request_id) {
    std::lock_guard lock(pending_mutex_);
    const auto pending = pending_.find(request_id);
    if (pending == pending_.end())
        return Result<void>::failure(Error(ErrorCode::NotFound, "Request is not pending"));
    if (pending->second.phase == PendingPhase::Responding)
        return Result<void>::failure(Error(ErrorCode::Busy, "Response is in progress"));
    return Result<void>::success();
}

Result<void> Server::Impl::discard_request(const RequestId& request_id) {
    const auto operation = context_->try_acquire_operation();
    if (!operation)
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    bool was_full;
    {
        std::lock_guard lock(pending_mutex_);
        const auto pending = pending_.find(request_id);
        if (pending == pending_.end())
            return Result<void>::failure(Error(ErrorCode::NotFound, "Request is not pending"));
        if (pending->second.phase == PendingPhase::Responding)
            return Result<void>::failure(Error(ErrorCode::Busy, "Response is in progress"));
        was_full = pending_.size() + reservations_ == max_pending_requests_;
        pending_.erase(pending);
    }
    if (was_full) request_wait_state_->set_blocking_enabled(true);
    return Result<void>::success();
}

Result<eprosima::fastrtps::rtps::SampleIdentity> Server::Impl::claim_response(
    const RequestId& request_id) {
    using Identity = eprosima::fastrtps::rtps::SampleIdentity;
    const auto operation = context_->try_acquire_operation();
    if (!operation)
        return Result<Identity>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    std::lock_guard lock(pending_mutex_);
    const auto pending = pending_.find(request_id);
    if (pending == pending_.end())
        return Result<Identity>::failure(Error(ErrorCode::NotFound, "Request is not pending"));
    if (pending->second.phase == PendingPhase::Responding)
        return Result<Identity>::failure(Error(ErrorCode::Busy, "Response is in progress"));
    pending->second.phase = PendingPhase::Responding;
    return Result<Identity>::success(pending->second.sample_identity);
}

Result<void> Server::Impl::write_response(const RequestId& request_id, const void* response) {
    if (response == nullptr)
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Response must not be null"));
    auto claimed = claim_response(request_id);
    if (!claimed) return Result<void>::failure(std::move(claimed.error()));
    return write_claimed_response(request_id, claimed.value(), response);
}

Result<void> Server::Impl::write_claimed_response(
    const RequestId& request_id, const eprosima::fastrtps::rtps::SampleIdentity& sample_identity,
    const void* response) {
    // Restore the claim on every failure, including exceptions before DDS
    // write. Successful writes erase the entry before this guard runs.
    struct RestorePending {
        Impl& owner;
        const RequestId& id;
        ~RestorePending() noexcept {
            std::lock_guard lock(owner.pending_mutex_);
            const auto found = owner.pending_.find(id);
            if (found != owner.pending_.end()) found->second.phase = PendingPhase::Pending;
        }
    } restore{*this, request_id};
    if (response == nullptr)
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Response must not be null"));
    const auto operation = context_->try_acquire_operation();
    if (!operation)
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));

    const bool has_target_reader = is_reader_guid(sample_identity.writer_guid());
    auto deadline = response_target_deadline(*response_writer_);
    if (!deadline) {
        std::lock_guard lock(pending_mutex_);
        const auto pending = pending_.find(request_id);
        if (pending != pending_.end()) pending->second.phase = PendingPhase::Pending;
        return Result<void>::failure(std::move(deadline.error()));
    }
    const auto response_deadline = deadline.value();
    if (has_target_reader) {
        impl::ResponseState::TargetStatus target;
        try {
            target =
                response_state_->wait_for_target(sample_identity.writer_guid(), response_deadline);
        } catch (...) {
            std::lock_guard lock(pending_mutex_);
            const auto pending = pending_.find(request_id);
            if (pending != pending_.end()) pending->second.phase = PendingPhase::Pending;
            throw;
        }
        if (target != impl::ResponseState::TargetStatus::Ready) {
            if (target == impl::ResponseState::TargetStatus::Removed) {
                if (release_pending_request(request_id))
                    request_wait_state_->set_blocking_enabled(true);
                return Result<void>::success();
            }
            std::lock_guard lock(pending_mutex_);
            const auto pending = pending_.find(request_id);
            if (pending != pending_.end()) pending->second.phase = PendingPhase::Pending;
            if (target == impl::ResponseState::TargetStatus::Unavailable) {
                return Result<void>::failure(
                    Error(ErrorCode::DDSError, "Response reader discovery context is unavailable"));
            }
            return Result<void>::failure(
                Error(ErrorCode::Timeout, "Response reader did not match before the deadline"));
        }
    }

    // Commit-point recheck: an operation guard only prevents destruction, not
    // transition to Context shutdown or a terminal discovery update while the
    // response target wait was in progress.
    if (context_->is_shutdown()) {
        std::lock_guard lock(pending_mutex_);
        const auto pending = pending_.find(request_id);
        if (pending != pending_.end()) pending->second.phase = PendingPhase::Pending;
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    if (has_target_reader) {
        auto final_target = response_state_->check_target(sample_identity.writer_guid());
        if (final_target == impl::ResponseState::TargetStatus::TimedOut) {
            try {
                // A target may disappear transiently between the first wait
                // and the write commit.  Continue only until the original
                // absolute deadline; never start a second 100 ms interval.
                final_target = response_state_->wait_for_target(
                    sample_identity.writer_guid(), response_deadline);
            } catch (...) {
                std::lock_guard lock(pending_mutex_);
                const auto pending = pending_.find(request_id);
                if (pending != pending_.end()) pending->second.phase = PendingPhase::Pending;
                throw;
            }
        }
        if (final_target == impl::ResponseState::TargetStatus::Removed) {
            if (release_pending_request(request_id))
                request_wait_state_->set_blocking_enabled(true);
            return Result<void>::success();
        }
        if (final_target != impl::ResponseState::TargetStatus::Ready) {
            std::lock_guard lock(pending_mutex_);
            const auto pending = pending_.find(request_id);
            if (pending != pending_.end()) pending->second.phase = PendingPhase::Pending;
            if (final_target == impl::ResponseState::TargetStatus::Unavailable) {
                return Result<void>::failure(
                    Error(ErrorCode::DDSError, "Response reader discovery context is unavailable"));
            }
            return Result<void>::failure(
                Error(ErrorCode::Timeout, "Response reader is unavailable before write"));
        }
    }

    eprosima::fastrtps::rtps::WriteParams params;
    params.related_sample_identity(sample_identity);
    try {
        auto admitted = impl::preflight_payload(*context_, response_type_, response);
        if (!admitted) {
            std::lock_guard lock(pending_mutex_);
            const auto pending = pending_.find(request_id);
            if (pending != pending_.end()) pending->second.phase = PendingPhase::Pending;
            return Result<void>::failure(std::move(admitted.error()));
        }
        impl::NativeSample sample(
            response_type_, impl::NativeSample::Kind::TypedInput, response, admitted.value());
        impl::NativePayloadOperation payload_operation;
        const auto written = response_writer_->write(&sample, params);
        sample.rethrow_allocation();
        payload_operation.rethrow_allocation();
        if (written) {
            if (release_pending_request(request_id))
                request_wait_state_->set_blocking_enabled(true);
            return Result<void>::success();
        }
        std::lock_guard lock(pending_mutex_);
        const auto pending = pending_.find(request_id);
        if (pending != pending_.end()) pending->second.phase = PendingPhase::Pending;
        return Result<void>::failure(Error(
            payload_operation.failure() == impl::NativePayloadOperation::Failure::Quota
                ? ErrorCode::ResourceExhausted
                : ErrorCode::DDSError,
            "Fast DDS response write failed"));
    } catch (...) {
        std::lock_guard lock(pending_mutex_);
        const auto pending = pending_.find(request_id);
        if (pending != pending_.end()) pending->second.phase = PendingPhase::Pending;
        throw;
    }
}

}  // namespace dmw
