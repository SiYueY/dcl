#include "impl/generic_publisher_impl.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>

#include <fastdds/rtps/common/Time_t.h>

#include "dmw/error.hpp"
#include "impl/deadline.hpp"
#include "impl/event_impl.hpp"
#include "impl/generic_sample_access.hpp"
#include "impl/native_endpoint_cleanup.hpp"
#include "impl/native_payload_operation.hpp"
#include "impl/native_sample.hpp"
#include "impl/qos.hpp"
#include "impl/return_code.hpp"
#include "impl/runtime_type_access.hpp"
#include "impl/type_identity.hpp"

namespace dmw {

GenericPublisher::GenericPublisher(std::unique_ptr<Impl> impl) noexcept
: impl_(std::move(impl)) {}

GenericPublisher::~GenericPublisher() noexcept = default;

Result<void> GenericPublisher::write(const SerializedSample& sample) {
    return impl_->write(sample);
}

std::string_view GenericPublisher::topic_name() const noexcept { return impl_->topic_name(); }

const TopicIdentity& GenericPublisher::topic_identity() const noexcept {
    return impl_->topic_identity();
}

const RuntimeType& GenericPublisher::runtime_type() const noexcept {
    return impl_->runtime_type();
}

Result<Qos> GenericPublisher::actual_qos() const { return impl_->actual_qos(); }

Result<std::size_t> GenericPublisher::matched_subscriber_count() const {
    return impl_->matched_subscriber_count();
}

Result<bool> GenericPublisher::wait_for_all_acked(WaitTimeout timeout) {
    return impl_->wait_for_all_acked(timeout);
}

Result<void> GenericPublisher::assert_liveliness() { return impl_->assert_liveliness(); }

Result<std::unique_ptr<Event>> GenericPublisher::create_event(EventType type) {
    return impl_->create_event(type);
}

GenericPublisher::Impl::~Impl() noexcept {
    cleanup_ = context_->acquire_cleanup();
    event_parent_->close();
    if (!impl::release_writer(*context_, writer_, [this] { event_parent_->drain_listeners(); })) {
        event_parent_->quarantine_listeners();
    }
    writer_ = nullptr;
}

Result<void> GenericPublisher::Impl::write(const SerializedSample& sample) {
    if (!sample.valid()) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "SerializedSample is invalid"));
    }
    if (sample.kind() != SampleKind::Data) {
        return Result<void>::failure(Error(
            ErrorCode::Unsupported,
            "GenericPublisher::write only supports SampleKind::Data"));
    }
    if (detail::SerializedSampleAccess::is_from_static_bridge(sample)) {
        return Result<void>::failure(Error(
            ErrorCode::TypeMismatch,
            "Static typed bridge sample cannot be published via GenericPublisher"));
    }
    const auto& rels = detail::RuntimeTypeAccess::relations(runtime_type_);
    const auto& facts = detail::RuntimeTypeAccess::facts(runtime_type_);
    const TypeIdentityMatch match =
        (rels && facts) ? rels->compare(*facts, sample.type())
                        : impl::compare_type_identities(runtime_type_.identity(), sample.type());
    if (match != TypeIdentityMatch::Same) {
        return Result<void>::failure(
            Error(ErrorCode::TypeMismatch, "Sample TypeIdentity does not match GenericPublisher"));
    }
    if (sample.topic().topic_name != topic_identity_.topic_name ||
        sample.topic().wire_type_name != topic_identity_.wire_type_name) {
        return Result<void>::failure(Error(
            ErrorCode::TypeMismatch, "Sample TopicIdentity does not match GenericPublisher"));
    }

    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }

    const auto view = sample.payload().bytes();
    if (!view.valid() || view.size() < 4) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Sample payload is empty or invalid"));
    }
    if (view.size() > context_->effective_deployment().native_limits.max_serialized_bytes) {
        return Result<void>::failure(
            Error(ErrorCode::ResourceExhausted, "Serialized sample exceeds native payload limit"));
    }

    impl::RawSerializedInputView raw{view.data(), view.size()};
    impl::NativeSample native(
        runtime_type_.identity(), impl::NativeSample::Kind::RawSerializedInput, &raw,
        static_cast<std::uint32_t>(view.size()));
    impl::NativePayloadOperation payload_operation;
    const auto result = writer_->write(&native, eprosima::fastdds::dds::HANDLE_NIL);
    native.rethrow_allocation();
    payload_operation.rethrow_allocation();
    if (payload_operation.failure() == impl::NativePayloadOperation::Failure::Quota ||
        native.failure == impl::NativeSample::Failure::Resource) {
        return Result<void>::failure(
            Error(ErrorCode::ResourceExhausted, "Native payload budget exhausted"));
    }
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<void>::failure(impl::to_error(result, "Fast DDS GenericPublisher write failed"));
    }
    if (const auto& rt = context_->extension_runtime()) {
        rt->note_generic_sample_written();
    }
    return Result<void>::success();
}

Result<Qos> GenericPublisher::Impl::actual_qos() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<Qos>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    eprosima::fastdds::dds::DataWriterQos qos;
    const auto result = writer_->get_qos(qos);
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<Qos>::failure(impl::to_error(result, "Fast DDS writer QoS query failed"));
    }
    return impl::from_neutral_qos(qos);
}

Result<std::size_t> GenericPublisher::Impl::matched_subscriber_count() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::size_t>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    eprosima::fastdds::dds::PublicationMatchedStatus status;
    const auto result = writer_->get_publication_matched_status(status);
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<std::size_t>::failure(
            impl::to_error(result, "Fast DDS matched subscription query failed"));
    }
    return Result<std::size_t>::success(static_cast<std::size_t>(status.current_count));
}

Result<bool> GenericPublisher::Impl::wait_for_all_acked(WaitTimeout timeout) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<bool>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    const auto deadline = impl::steady_deadline(timeout);
    const auto shutdown_check_interval =
        std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::milliseconds(20));
    while (true) {
        if (context_->is_shutdown()) {
            return Result<bool>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
        }
        const auto remaining = timeout.kind() == WaitTimeout::Kind::Finite
                                   ? deadline - std::chrono::steady_clock::now()
                                   : shutdown_check_interval;
        if (timeout.kind() == WaitTimeout::Kind::Finite &&
            remaining <= std::chrono::steady_clock::duration::zero()) {
            return Result<bool>::success(false);
        }
        const auto wait_duration = timeout.kind() == WaitTimeout::Kind::Poll
                                       ? std::chrono::nanoseconds::zero()
                                       : std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::min(remaining, shutdown_check_interval));
        constexpr std::int64_t kNanosecondsPerSecond = 1000000000LL;
        const auto seconds = wait_duration.count() / kNanosecondsPerSecond;
        const auto nanoseconds = wait_duration.count() % kNanosecondsPerSecond;
        if (seconds > std::numeric_limits<std::int32_t>::max()) {
            return Result<bool>::failure(
                Error(ErrorCode::Unsupported, "Acknowledgment timeout exceeds Fast DDS range"));
        }
        const auto duration = eprosima::fastrtps::Duration_t(
            static_cast<std::int32_t>(seconds), static_cast<std::uint32_t>(nanoseconds));
        const auto result = writer_->wait_for_acknowledgments(duration);
        if (result == eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
            return Result<bool>::success(true);
        }
        if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_TIMEOUT) {
            return Result<bool>::failure(
                impl::to_error(result, "Fast DDS acknowledgment wait failed"));
        }
        if (timeout.kind() == WaitTimeout::Kind::Poll) return Result<bool>::success(false);
    }
}

Result<void> GenericPublisher::Impl::assert_liveliness() {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto qos = actual_qos();
    if (!qos) return Result<void>::failure(std::move(qos.error()));
    if (qos.value().liveliness() != LivelinessKind::ManualByTopic) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidState, "assert_liveliness requires ManualByTopic liveliness"));
    }
    const auto result = writer_->assert_liveliness();
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<void>::failure(impl::to_error(result, "Fast DDS assert_liveliness failed"));
    }
    return Result<void>::success();
}

Result<std::unique_ptr<Event>> GenericPublisher::Impl::create_event(EventType type) {
    if (type != EventType::LivelinessLost && type != EventType::OfferedDeadlineMissed &&
        type != EventType::OfferedIncompatibleQos) {
        return Result<std::unique_ptr<Event>>::failure(
            Error(ErrorCode::InvalidArgument, "EventType is not valid for GenericPublisher"));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<Event>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    if (!event_parent_->alive.load(std::memory_order_acquire)) {
        return Result<std::unique_ptr<Event>>::failure(
            Error(ErrorCode::ParentDestroyed, "GenericPublisher is destroyed"));
    }
    auto wait_state = std::make_shared<GuardConditionState>(context_);
    auto attached = event_parent_->attach(*writer_);
    if (!attached) return Result<std::unique_ptr<Event>>::failure(std::move(attached.error()));
    const auto cursor = event_parent_->snapshot(type);
    const auto registration_id = event_parent_->register_event(type, wait_state);
    if (registration_id == 0) {
        return Result<std::unique_ptr<Event>>::failure(
            Error(ErrorCode::ResourceExhausted, "Event registration IDs are exhausted"));
    }
    std::unique_ptr<Event::Impl> event_impl;
    try {
        event_impl = std::make_unique<Event::Impl>(
            event_parent_, type, std::move(wait_state), cursor, registration_id);
    } catch (...) {
        event_parent_->unregister_event(registration_id);
        throw;
    }
    return Result<std::unique_ptr<Event>>::success(
        std::unique_ptr<Event>(new Event(std::move(event_impl))));
}

}  // namespace dmw
