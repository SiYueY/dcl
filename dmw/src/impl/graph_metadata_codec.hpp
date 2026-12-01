#ifndef DMW_IMPL_GRAPH_METADATA_CODEC_HPP_
#define DMW_IMPL_GRAPH_METADATA_CODEC_HPP_

#include <cstddef>
#include <cstdint>
#include <fastdds/rtps/common/SerializedPayload.h>

namespace dmw::impl {
struct RmwParticipantEntitiesInfo;

std::uint32_t graph_metadata_size(const RmwParticipantEntitiesInfo& value) noexcept;
bool encode_graph_metadata(
    const RmwParticipantEntitiesInfo& value, eprosima::fastrtps::rtps::SerializedPayload_t& payload,
    std::size_t limit);
bool decode_graph_metadata(
    const eprosima::fastrtps::rtps::SerializedPayload_t& payload, RmwParticipantEntitiesInfo& value,
    std::size_t limit);

}  // namespace dmw::impl

#endif  // DMW_IMPL_GRAPH_METADATA_CODEC_HPP_
