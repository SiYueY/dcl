#ifndef DMW_IMPL_MESSAGE_INFO_HPP_
#define DMW_IMPL_MESSAGE_INFO_HPP_

#include <algorithm>

#include <fastdds/dds/subscriber/SampleInfo.hpp>

#include "dmw/message_info.hpp"
#include "impl/identity.hpp"

namespace dmw::impl {

inline bool assign_timestamp(
    const eprosima::fastrtps::rtps::Time_t& source, std::int64_t& value) noexcept {
    using namespace eprosima::fastrtps;
    value = 0;
    if (source == c_TimeInvalid || source == c_TimeInfinite) return false;
    // RTPS seconds are signed 32-bit; every finite value fits int64 nanoseconds.
    value = static_cast<std::int64_t>(source.seconds()) * 1000000000LL + source.nanosec();
    return true;
}

inline MessageInfo to_message_info(
    const eprosima::fastdds::dds::SampleInfo& source, bool keyed,
    bool source_timestamp_available) noexcept {
    MessageInfo result;
    if (source_timestamp_available)
        result.writer_timestamp_valid =
            assign_timestamp(source.source_timestamp, result.writer_timestamp);
    result.reader_timestamp_valid =
        assign_timestamp(source.reception_timestamp, result.reader_timestamp);
    const auto& identity = source.sample_identity;
    if (identity.writer_guid() != eprosima::fastrtps::rtps::c_Guid_Unknown) {
        result.writer_gid = to_gid(identity.writer_guid());
    } else if (source.publication_handle.isDefined()) {
        result.writer_gid =
            to_gid(eprosima::fastrtps::rtps::iHandle2GUID(source.publication_handle));
    }
    const auto& sequence = identity.sequence_number();
    result.writer_sequence_valid = sequence.high >= 0;
    if (result.writer_sequence_valid) result.to_writer_sequence = to_writer_sequence(sequence);
    result.instance_handle_valid = keyed && source.instance_handle.isDefined();
    if (result.instance_handle_valid)
        std::copy_n(
            static_cast<const unsigned char*>(source.instance_handle.value),
            result.instance_handle.size(), result.instance_handle.begin());
    return result;
}

}  // namespace dmw::impl

#endif  // DMW_IMPL_MESSAGE_INFO_HPP_
