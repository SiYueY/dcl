#ifndef DMW_MESSAGE_INFO_HPP_
#define DMW_MESSAGE_INFO_HPP_

#include <array>
#include <cstdint>
#include "dmw/gid.hpp"

namespace dmw {

/// Metadata associated with a taken topic sample.
struct MessageInfo {
    Gid writer_gid{};
    std::int64_t writer_timestamp{0};
    std::uint64_t to_writer_sequence{0};
    std::int64_t reader_timestamp{0};
    bool writer_timestamp_valid{false};
    bool reader_timestamp_valid{false};
    bool writer_sequence_valid{false};
    std::array<std::uint8_t, 16> instance_handle{};
    bool instance_handle_valid{false};
};

}  // namespace dmw

#endif  // DMW_MESSAGE_INFO_HPP_
