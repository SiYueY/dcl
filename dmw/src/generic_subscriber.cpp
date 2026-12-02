#include "impl/generic_subscriber_impl.hpp"

#include <cstring>
#include <vector>

#include <fastdds/dds/subscriber/SampleInfo.hpp>

#include "dmw/error.hpp"
#include "impl/event_impl.hpp"
#include "impl/generic_sample_access.hpp"
#include "impl/message_info.hpp"
#include "impl/native_endpoint_cleanup.hpp"
#include "impl/native_profile.hpp"
#include "impl/native_sample.hpp"
#include "impl/qos.hpp"
#include "impl/return_code.hpp"
#include "impl/runtime_type_access.hpp"

namespace dmw {

GenericSubscriber::GenericSubscriber(std::unique_ptr<Impl> impl) noexcept
: impl_(std::move(impl)) {}

GenericSubscriber::~GenericSubscriber() noexcept = default;

Result<bool> GenericSubscriber::read(SerializedSample& sample) { return impl_->read(sample); }

std::string_view GenericSubscriber::topic_name() const noexcept { return impl_->topic_name(); }

const TopicIdentity& GenericSubscriber::topic_identity() const noexcept {
    return impl_->topic_identity();
}

const RuntimeType& GenericSubscriber::runtime_type() const noexcept {
    return impl_->runtime_type();
}

Result<Qos> GenericSubscriber::actual_qos() const { return impl_->actual_qos(); }

Result<std::size_t> GenericSubscriber::matched_publisher_count() const {
    return impl_->matched_publisher_count();
}

Result<std::unique_ptr<Event>> GenericSubscriber::create_event(EventType type) {
    return impl_->create_event(type);
}

GenericSubscriber::Impl::~Impl() noexcept {
    cleanup_ = context_->acquire_cleanup();
    event_parent_->close();
    if (!wait_state_->close()) context_->record_native_fault();
    if (!impl::release_reader(*context_, reader_, [this] { event_parent_->drain_listeners(); })) {
        event_parent_->quarantine_listeners();
    }
    reader_ = nullptr;
}

Result<bool> GenericSubscriber::Impl::read(SerializedSample& output) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<bool>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }

    std::lock_guard<std::mutex> read_lock(read_mutex_);
    const bool keyed = detail::RuntimeTypeAccess::model(runtime_type_)->has_key_members();
    auto remaining = reader_->get_unread_count();
    while (remaining-- != 0U) {
        std::vector<std::uint8_t> raw_bytes;
        eprosima::fastdds::dds::SampleInfo sample_info;
        impl::NativeSample native(
            runtime_type_.identity(), impl::NativeSample::Kind::RawSerializedOutput, &raw_bytes);
        const auto result = reader_->take_next_sample(&native, &sample_info);
        native.rethrow_allocation();
        if (native.failure == impl::NativeSample::Failure::Resource) {
            return Result<bool>::failure(
                Error(ErrorCode::ResourceExhausted, "Received sample exceeds native payload limit"));
        }
        if (result == eprosima::fastrtps::types::ReturnCode_t::RETCODE_NO_DATA) {
            return Result<bool>::success(false);
        }
        if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
            return Result<bool>::failure(impl::to_error(result, "Fast DDS generic take failed"));
        }

        const bool source_available = impl::native_profile_enabled() ||
                                      sample_info.source_timestamp.seconds() != 0 ||
                                      sample_info.source_timestamp.fraction() != 0;
        const MessageInfo msg_info = impl::to_message_info(sample_info, keyed, source_available);

        GenericInstanceIdentity inst = detail::GenericInstanceKeyAccess::create_empty_identity();
        if (keyed && sample_info.instance_handle.isDefined()) {
            KeyHash hash{};
            std::memcpy(hash.bytes.data(), sample_info.instance_handle.value, KeyHash::Size);
            inst = detail::GenericInstanceKeyAccess::create_hash_identity(hash);
        }

        if (sample_info.valid_data) {
            if (!native.valid || raw_bytes.size() < 4) {
                return Result<bool>::failure(Error(
                    ErrorCode::ProtocolFault, "Native reader returned invalid serialized payload"));
            }
            const auto& ext_rt = context_->extension_runtime();
            auto payload = detail::OwnedPayloadAccess::create_from_vector(
                std::move(raw_bytes), ext_rt ? ext_rt->payload_pool() : nullptr);
            if (!payload) return Result<bool>::failure(std::move(payload.error()));

            output = detail::SerializedSampleAccess::create(
                SampleKind::Data, runtime_type_.identity(), topic_identity_,
                std::move(payload.value()), msg_info, std::move(inst));
            if (ext_rt) ext_rt->note_generic_sample_taken();
            return Result<bool>::success(true);
        }

        // Preserve keyed lifecycle notifications (Dispose / Unregister).
        if (sample_info.instance_state ==
            eprosima::fastdds::dds::NOT_ALIVE_DISPOSED_INSTANCE_STATE) {
            output = detail::SerializedSampleAccess::create(
                SampleKind::Dispose, runtime_type_.identity(), topic_identity_, OwnedPayload{},
                msg_info, std::move(inst));
            if (const auto& ext_rt = context_->extension_runtime()) {
                ext_rt->note_generic_sample_taken();
            }
            return Result<bool>::success(true);
        }
        if (sample_info.instance_state ==
            eprosima::fastdds::dds::NOT_ALIVE_NO_WRITERS_INSTANCE_STATE) {
            output = detail::SerializedSampleAccess::create(
                SampleKind::Unregister, runtime_type_.identity(), topic_identity_, OwnedPayload{},
                msg_info, std::move(inst));
            if (const auto& ext_rt = context_->extension_runtime()) {
                ext_rt->note_generic_sample_taken();
            }
            return Result<bool>::success(true);
        }
    }
    return Result<bool>::success(false);
}

Result<Qos> GenericSubscriber::Impl::actual_qos() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<Qos>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    eprosima::fastdds::dds::DataReaderQos qos;
    const auto result = reader_->get_qos(qos);
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<Qos>::failure(impl::to_error(result, "Fast DDS reader QoS query failed"));
    }
    return impl::from_neutral_qos(qos);
}

Result<std::size_t> GenericSubscriber::Impl::matched_publisher_count() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::size_t>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    eprosima::fastdds::dds::SubscriptionMatchedStatus status;
    const auto result = reader_->get_subscription_matched_status(status);
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<std::size_t>::failure(
            impl::to_error(result, "Fast DDS matched publication query failed"));
    }
    return Result<std::size_t>::success(static_cast<std::size_t>(status.current_count));
}

Result<std::unique_ptr<Event>> GenericSubscriber::Impl::create_event(EventType type) {
    if (type != EventType::LivelinessChanged && type != EventType::RequestedDeadlineMissed &&
        type != EventType::RequestedIncompatibleQos && type != EventType::MessageLost) {
        return Result<std::unique_ptr<Event>>::failure(
            Error(ErrorCode::InvalidArgument, "EventType is not valid for GenericSubscriber"));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<Event>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    if (!event_parent_->alive.load(std::memory_order_acquire)) {
        return Result<std::unique_ptr<Event>>::failure(
            Error(ErrorCode::ParentDestroyed, "GenericSubscriber is destroyed"));
    }
    auto wait_state = std::make_shared<GuardConditionState>(context_);
    auto attached = event_parent_->attach(*reader_);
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
