#include "impl/subscriber_impl.hpp"
#include "impl/message_type_access.hpp"

#include <cstdint>
#include <limits>
#include <vector>

#include <fastdds/dds/subscriber/SampleInfo.hpp>

#include "dmw/error.hpp"
#include "impl/event_impl.hpp"
#include "impl/identity.hpp"
#include "impl/message_info.hpp"
#include "impl/native_profile.hpp"
#include "impl/process_lifetime.hpp"
#include "impl/native_endpoint_cleanup.hpp"
#include "impl/qos.hpp"
#include "impl/return_code.hpp"
#include "impl/temporary_sample.hpp"

namespace dmw {

#define impl_ this

Subscriber::Impl::~Impl() noexcept {
    cleanup_ = context_->acquire_cleanup();
    event_parent_->close();
    if (!wait_state_->close()) context_->record_native_fault();
    if (!impl::release_reader(*context_, reader_, [this] { event_parent_->drain_listeners(); })) {
        event_parent_->quarantine_listeners();
    }
    reader_ = nullptr;
}

Result<bool> Subscriber::Impl::read(void* message, MessageInfo& info) {
    if (message == nullptr)
        return Result<bool>::failure(Error(ErrorCode::InvalidArgument, "Message must not be null"));
    const auto operation = context_->try_acquire_operation();
    if (!operation)
        return Result<bool>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    std::lock_guard read_lock(read_mutex_);
    auto remaining = reader_->get_unread_count();
    while (remaining-- != 0U) {
        if (!receive_scratch_) {
            auto sample = impl::TemporarySample::create(type_);
            if (!sample) return Result<bool>::failure(std::move(sample.error()));
            receive_scratch_ = std::make_unique<impl::TemporarySample>(std::move(sample.value()));
        }
        eprosima::fastdds::dds::SampleInfo sample_info;
        impl::NativeSample sample(
            type_, impl::NativeSample::Kind::TypedOutput, receive_scratch_->data());
        const auto result = reader_->take_next_sample(&sample, &sample_info);
        sample.rethrow_allocation();
        if (sample.failure == impl::NativeSample::Failure::Resource)
            return Result<bool>::failure(
                Error(ErrorCode::ResourceExhausted, "Received sample exceeds the payload limit"));
        if (result == eprosima::fastrtps::types::ReturnCode_t::RETCODE_NO_DATA)
            return Result<bool>::success(false);
        if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK)
            return Result<bool>::failure(impl::to_error(result, "Fast DDS take failed"));
        if (!sample_info.valid_data) continue;
        if (!sample.valid)
            return Result<bool>::failure(
                Error(ErrorCode::ProtocolFault, "Native reader returned an undecoded sample"));

        auto committed = receive_scratch_->commit_to(message);
        if (!committed) return Result<bool>::failure(std::move(committed.error()));

        // The controlled native profile preserves absent InfoTS. Stock 2.x
        // reports zero for both absence and an explicit zero timestamp; keep
        // that ambiguous stock value conservatively unavailable.
        const bool source_available = impl::native_profile_enabled() ||
                                      sample_info.source_timestamp.seconds() != 0 ||
                                      sample_info.source_timestamp.fraction() != 0;
        info = impl::to_message_info(
            sample_info, dmw::impl::MessageTypeAccess::codec(type_)->m_isGetKeyDefined,
            source_available);
        return Result<bool>::success(true);
    }
    return Result<bool>::success(false);
}

Result<std::size_t> Subscriber::Impl::matched_publisher_count() const {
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

Result<Qos> Subscriber::Impl::actual_qos() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation)
        return Result<Qos>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    eprosima::fastdds::dds::DataReaderQos qos;
    const auto result = reader_->get_qos(qos);
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<Qos>::failure(impl::to_error(result, "Fast DDS reader QoS query failed"));
    }
    return impl::from_neutral_qos(qos);
}

Result<std::unique_ptr<Event>> Subscriber::Impl::create_event(EventType type) {
    if (type != EventType::LivelinessChanged && type != EventType::RequestedDeadlineMissed &&
        type != EventType::RequestedIncompatibleQos && type != EventType::MessageLost) {
        return Result<std::unique_ptr<Event>>::failure(
            Error(ErrorCode::InvalidArgument, "EventType is not valid for Subscriber"));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<Event>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    if (!event_parent_->alive.load(std::memory_order_acquire)) {
        return Result<std::unique_ptr<Event>>::failure(
            Error(ErrorCode::ParentDestroyed, "Subscriber is destroyed"));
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

#undef impl_
}  // namespace dmw
