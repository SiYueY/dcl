#ifndef DMW_IMPL_NATIVE_PROFILE_HPP_
#define DMW_IMPL_NATIVE_PROFILE_HPP_

#include <memory>
#include "dmw/message_type.hpp"
#include "dmw/result.hpp"

#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/rtps/history/IPayloadPool.h>

namespace dmw::impl {

class Context;
bool native_profile_enabled() noexcept;
bool native_profile_available() noexcept;
bool native_key_recovery_available() noexcept;
void report_native_key_failure(bool permanent) noexcept;
Result<std::uint32_t> preflight_payload(
    const Context& context, const MessageType& type, const void* data);

// Prepare before entering the indeterminate native create boundary: a local
// allocation failure must roll back without fault-retaining a healthy root.
std::shared_ptr<eprosima::fastrtps::rtps::IPayloadPool> prepare_payload_pool(
    Context& context, const eprosima::fastdds::dds::ResourceLimitsQosPolicy& limits,
    std::size_t payload_limit = 0);

eprosima::fastdds::dds::DataWriter* create_native_writer(
    Context& context, eprosima::fastdds::dds::Topic* topic,
    const eprosima::fastdds::dds::DataWriterQos& qos,
    const std::shared_ptr<eprosima::fastrtps::rtps::IPayloadPool>& pool,
    eprosima::fastdds::dds::DataWriterListener* listener = nullptr);
eprosima::fastdds::dds::DataReader* create_native_reader(
    Context& context, eprosima::fastdds::dds::TopicDescription* topic,
    const eprosima::fastdds::dds::DataReaderQos& qos,
    const std::shared_ptr<eprosima::fastrtps::rtps::IPayloadPool>& pool,
    eprosima::fastdds::dds::DataReaderListener* listener = nullptr);

}  // namespace dmw::impl

#endif  // DMW_IMPL_NATIVE_PROFILE_HPP_
