#include "impl/native_profile.hpp"
#include "impl/message_type_access.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>

#include "impl/bounded_payload_pool.hpp"
#include "impl/context.hpp"
#include "dmw/fastdds/message_type.hpp"

#if DMW_USE_CONTROLLED_NATIVE_PROFILE
extern "C" std::uint64_t dcl_fastdds_profile_v1() noexcept;
#endif

namespace dmw::impl {

bool native_profile_enabled() noexcept { return DMW_USE_CONTROLLED_NATIVE_PROFILE != 0; }

bool native_profile_available() noexcept {
#if DMW_USE_CONTROLLED_NATIVE_PROFILE
    return dcl_fastdds_profile_v1() == 0x44434c000000001fULL;
#else
    return false;
#endif
}

namespace {

using ReportKeyFailureFn = void (*)(bool) noexcept;

ReportKeyFailureFn resolve_report_key_failure() noexcept {
    static const ReportKeyFailureFn fn = []() noexcept {
        ReportKeyFailureFn resolved = nullptr;
        void* raw = dlsym(RTLD_DEFAULT, "dcl_fastdds_report_key_failure_v1");
        if (raw != nullptr) {
            std::memcpy(&resolved, &raw, sizeof(resolved));
        }
        return resolved;
    }();
    return fn;
}

}  // namespace

bool native_key_recovery_available() noexcept {
    return native_profile_available() && resolve_report_key_failure() != nullptr;
}

void report_native_key_failure(bool permanent) noexcept {
    if (const auto fn = resolve_report_key_failure()) {
        fn(permanent);
    }
}

Result<std::uint32_t> preflight_payload(
    const Context& context, const MessageType& type, const void* data) {
    const auto& codec = dmw::impl::MessageTypeAccess::codec(type);
    const auto size = codec->getSerializedSizeProvider(const_cast<void*>(data))();
    if (size < 4)
        return Result<std::uint32_t>::failure(
            Error(ErrorCode::ProtocolFault, "Provider returned an invalid CDR size"));
    if (size > context.effective_deployment().native_limits.max_serialized_bytes)
        return Result<std::uint32_t>::failure(
            Error(ErrorCode::ResourceExhausted, "Serialized sample exceeds the payload limit"));
    return Result<std::uint32_t>::success(size);
}

std::shared_ptr<eprosima::fastrtps::rtps::IPayloadPool> prepare_payload_pool(
    Context& context, const eprosima::fastdds::dds::ResourceLimitsQosPolicy& resource,
    std::size_t payload_limit) {
    if (!native_profile_enabled()) return {};
    const auto& limits = context.effective_deployment().native_limits;
    // Native fragment reassembly may need up to seven bytes beyond wire size
    // to store an aligned fragment index. These bytes remain fully charged.
    return std::make_shared<BoundedPayloadPool>(
        context.history_payload_budget(),
        static_cast<std::uint32_t>(
            std::min(
                limits.max_serialized_bytes,
                payload_limit ? payload_limit : limits.max_serialized_bytes) +
            7),
        static_cast<std::size_t>(resource.max_samples) +
            static_cast<std::size_t>(resource.extra_samples),
        limits.max_history_payload_bytes);
}

eprosima::fastdds::dds::DataWriter* create_native_writer(
    Context& context, eprosima::fastdds::dds::Topic* topic,
    const eprosima::fastdds::dds::DataWriterQos& qos,
    const std::shared_ptr<eprosima::fastrtps::rtps::IPayloadPool>& pool,
    eprosima::fastdds::dds::DataWriterListener* listener) {
#if DMW_USE_CONTROLLED_NATIVE_PROFILE
    return context.publisher()->create_datawriter(
        topic, qos, listener, eprosima::fastdds::dds::StatusMask::all(), pool);
#else
    (void)pool;
    return context.publisher()->create_datawriter(topic, qos, listener);
#endif
}

eprosima::fastdds::dds::DataReader* create_native_reader(
    Context& context, eprosima::fastdds::dds::TopicDescription* topic,
    const eprosima::fastdds::dds::DataReaderQos& qos,
    const std::shared_ptr<eprosima::fastrtps::rtps::IPayloadPool>& pool,
    eprosima::fastdds::dds::DataReaderListener* listener) {
#if DMW_USE_CONTROLLED_NATIVE_PROFILE
    return context.subscriber()->create_datareader(
        topic, qos, listener, eprosima::fastdds::dds::StatusMask::all(), pool);
#else
    (void)pool;
    return context.subscriber()->create_datareader(topic, qos, listener);
#endif
}

}  // namespace dmw::impl
