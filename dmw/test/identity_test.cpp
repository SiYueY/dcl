#include <cassert>
#include <cstdint>
#include <cstring>

#include <fastdds/rtps/common/Guid.h>
#include <fastdds/rtps/common/SequenceNumber.h>

#include "impl/identity.hpp"
#include "impl/message_info.hpp"

int main() {
    eprosima::fastrtps::rtps::GUID_t guid;
    for (std::size_t index = 0; index < 12; ++index) {
        guid.guidPrefix.value[index] = static_cast<eprosima::fastrtps::rtps::octet>(index);
    }
    for (std::size_t index = 0; index < 4; ++index) {
        guid.entityId.value[index] = static_cast<eprosima::fastrtps::rtps::octet>(index + 12);
    }
    const auto gid = dmw::impl::to_gid(guid);
    for (std::size_t index = 0; index < gid.data.size(); ++index) {
        assert(gid.data[index] == index);
    }

    assert(dmw::impl::to_writer_sequence(eprosima::fastrtps::rtps::c_SequenceNumber_Unknown) == 0U);
    const eprosima::fastrtps::rtps::SequenceNumber_t sequence(2, 17);
    const auto converted = dmw::impl::to_writer_sequence(sequence);
    assert(converted == static_cast<std::uint64_t>(sequence.to64long()));

    const eprosima::fastrtps::rtps::SequenceNumber_t negative_sequence(-2, 23);
    const auto value = dmw::impl::from_sequence(negative_sequence);
    const auto round_trip = dmw::impl::to_sequence(value);
    assert(round_trip.high == negative_sequence.high);
    assert(round_trip.low == negative_sequence.low);

    eprosima::fastrtps::rtps::SampleIdentity identity;
    identity.sequence_number(sequence);
    const auto request_id = dmw::impl::to_request_id(identity);
    assert(request_id);
    assert(request_id->sequence_number == dmw::impl::from_sequence(sequence));
    identity.sequence_number(eprosima::fastrtps::rtps::c_SequenceNumber_Unknown);
    assert(!dmw::impl::to_request_id(identity));

    using namespace eprosima::fastrtps::rtps;
    eprosima::fastdds::dds::SampleInfo native{};
    native.source_timestamp = Time_t(0, 0);
    native.reception_timestamp = Time_t(0, 0);
    native.sample_identity.sequence_number(SequenceNumber_t(0, 0));
    auto info = dmw::impl::to_message_info(native, false, true);
    assert(info.writer_timestamp_valid && info.writer_timestamp == 0);
    assert(info.reader_timestamp_valid && info.reader_timestamp == 0);
    assert(info.writer_sequence_valid && info.to_writer_sequence == 0);
    assert(!info.instance_handle_valid);
    assert(info.writer_gid == dmw::Gid{});

    // Handle definedness is independent of its bytes: a defined zero key is valid.
    native.instance_handle.value[0] = 0;
    info = dmw::impl::to_message_info(native, true, false);
    assert(info.instance_handle_valid);
    assert((info.instance_handle == std::array<std::uint8_t, 16>{}));
    assert(!info.writer_timestamp_valid && info.writer_timestamp == 0);
    native.instance_handle.value[3] = 91;
    info = dmw::impl::to_message_info(native, true, true);
    assert(info.instance_handle_valid && info.instance_handle[3] == 91);
    info = dmw::impl::to_message_info(native, false, true);
    assert(!info.instance_handle_valid);
    assert((info.instance_handle == std::array<std::uint8_t, 16>{}));

    native.source_timestamp = eprosima::fastrtps::c_TimeInvalid;
    native.reception_timestamp = eprosima::fastrtps::c_TimeInfinite;
    native.sample_identity.sequence_number(c_SequenceNumber_Unknown);
    info = dmw::impl::to_message_info(native, true, true);
    assert(!info.writer_timestamp_valid && info.writer_timestamp == 0);
    assert(!info.reader_timestamp_valid && info.reader_timestamp == 0);
    assert(!info.writer_sequence_valid && info.to_writer_sequence == 0);
    native.source_timestamp = Time_t(-2, 0);
    native.reception_timestamp = Time_t(INT32_MAX - 1, 0);
    native.sample_identity.sequence_number(SequenceNumber_t(-2, 23));
    info = dmw::impl::to_message_info(native, false, true);
    assert(info.writer_timestamp_valid && info.writer_timestamp == -2000000000LL);
    assert(info.reader_timestamp_valid);
    assert(info.reader_timestamp == static_cast<std::int64_t>(INT32_MAX - 1) * 1000000000LL);
    assert(!info.writer_sequence_valid && info.to_writer_sequence == 0);
    native.sample_identity.writer_guid(guid);
    info = dmw::impl::to_message_info(native, false, true);
    assert(info.writer_gid == gid);
    return 0;
}
