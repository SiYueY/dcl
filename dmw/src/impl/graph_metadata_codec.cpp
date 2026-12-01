#include "impl/graph_metadata_codec.hpp"

#include <limits>
#include <fastcdr/Cdr.h>
#include <fastcdr/FastBuffer.h>
#include <fastcdr/config.h>
#include <fastcdr/exceptions/Exception.h>

#include "impl/graph_metadata.hpp"

namespace dmw::impl {
namespace {
using Cdr = eprosima::fastcdr::Cdr;
#if FASTCDR_VERSION_MAJOR >= 2
constexpr auto kCdrVersion = eprosima::fastcdr::DDS_CDR;
#else
constexpr auto kCdrVersion = eprosima::fastcdr::Cdr::DDS_CDR;
#endif

std::size_t position(const Cdr& cdr) {
#if FASTCDR_VERSION_MAJOR >= 2
    return cdr.get_serialized_data_length();
#else
    return cdr.getSerializedDataLength();
#endif
}

class WireSize {
public:
    bool bytes(std::size_t count) noexcept {
        if (count > Maximum - size_) return false;
        size_ += count;
        return true;
    }
    bool count() noexcept { return bytes((4 - size_ % 4) % 4 + 4); }
    bool string(const std::string& value) noexcept {
        return value.size() < Maximum && count() && bytes(value.size() + 1);
    }
    bool gids(const std::vector<RmwGid>& value) noexcept {
        return value.size() <= Maximum && count() &&
               value.size() <= (Maximum - size_) / kRmwGidSize && bytes(value.size() * kRmwGidSize);
    }
    std::uint32_t value() const noexcept { return static_cast<std::uint32_t>(size_); }
    static constexpr std::size_t Maximum = std::numeric_limits<std::uint32_t>::max();

private:
    std::size_t size_{4};  // CDR encapsulation.
};

void write_gid(Cdr& cdr, const RmwGid& gid) {
    for (auto byte : gid.data) cdr << byte;
}
void write_gids(Cdr& cdr, const std::vector<RmwGid>& gids) {
    cdr << static_cast<std::uint32_t>(gids.size());
    for (const auto& gid : gids) write_gid(cdr, gid);
}

// Every declared length is checked against remaining wire bytes before any
// string/vector resize. Malformed counts cannot trigger speculative allocation.
class Decoder {
public:
    Decoder(Cdr& cdr, std::size_t size) noexcept : cdr_(cdr), size_(size) {}
    std::size_t remaining() const {
        const auto used = position(cdr_);
        return used <= size_ ? size_ - used : 0;
    }
    bool count(std::uint32_t& value) {
        const auto padding = (4 - position(cdr_) % 4) % 4;
        if (remaining() < padding + 4) return false;
        cdr_ >> value;
        return true;
    }
    bool gid(RmwGid& value) {
        if (remaining() < kRmwGidSize) return false;
        for (auto& byte : value.data) cdr_ >> byte;
        return true;
    }
    bool string(std::string& value) {
        std::uint32_t size = 0;
        if (!count(size) || size == 0 || size > remaining()) return false;
        value.resize(size - 1);
        if (!value.empty()) {
#if FASTCDR_VERSION_MAJOR >= 2
            cdr_.deserialize_array(value.data(), value.size());
#else
            cdr_.deserializeArray(value.data(), value.size());
#endif
        }
        std::uint8_t terminator = 1;
        cdr_ >> terminator;
        return terminator == 0;
    }
    bool gids(std::vector<RmwGid>& value) {
        std::uint32_t size = 0;
        if (!count(size) || size > remaining() / kRmwGidSize) return false;
        value.resize(size);
        for (auto& item : value)
            if (!gid(item)) return false;
        return true;
    }
    bool participant(RmwParticipantEntitiesInfo& value) {
        if (!gid(value.gid)) return false;
        std::uint32_t size = 0;
        // A node has two strings (including NULs) and two Gid sequences;
        // even empty strings/sequences occupy at least 24 aligned CDR bytes.
        if (!count(size) || size > remaining() / 24) return false;
        value.node_entities_info_seq.resize(size);
        for (auto& node : value.node_entities_info_seq)
            if (!string(node.node_namespace) || !string(node.node_name) ||
                !gids(node.reader_gids) || !gids(node.writer_gids))
                return false;
        return true;
    }

private:
    Cdr& cdr_;
    const std::size_t size_;
};
}  // namespace

std::uint32_t graph_metadata_size(const RmwParticipantEntitiesInfo& value) noexcept {
    WireSize size;
    if (!size.bytes(kRmwGidSize) || value.node_entities_info_seq.size() > WireSize::Maximum ||
        !size.count())
        return WireSize::Maximum;
    for (const auto& node : value.node_entities_info_seq)
        if (!size.string(node.node_namespace) || !size.string(node.node_name) ||
            !size.gids(node.reader_gids) || !size.gids(node.writer_gids))
            return WireSize::Maximum;
    return size.value();
}

bool encode_graph_metadata(
    const RmwParticipantEntitiesInfo& value, eprosima::fastrtps::rtps::SerializedPayload_t& payload,
    std::size_t limit) {
    const auto size = graph_metadata_size(value);
    if (size > limit || size > payload.max_size || !payload.data) return false;
    try {
        eprosima::fastcdr::FastBuffer buffer(
            reinterpret_cast<char*>(payload.data), payload.max_size);
        Cdr cdr(buffer, Cdr::DEFAULT_ENDIAN, kCdrVersion);
        cdr.serialize_encapsulation();
        write_gid(cdr, value.gid);
        cdr << static_cast<std::uint32_t>(value.node_entities_info_seq.size());
        for (const auto& node : value.node_entities_info_seq) {
            cdr << node.node_namespace << node.node_name;
            write_gids(cdr, node.reader_gids);
            write_gids(cdr, node.writer_gids);
        }
        if (position(cdr) != size) return false;
        payload.length = size;
        return true;
    } catch (const eprosima::fastcdr::exception::Exception&) {
        return false;
    }
}

bool decode_graph_metadata(
    const eprosima::fastrtps::rtps::SerializedPayload_t& payload, RmwParticipantEntitiesInfo& value,
    std::size_t limit) {
    if (payload.length > limit || payload.length > payload.max_size || payload.length < 4 ||
        !payload.data)
        return false;
    try {
        eprosima::fastcdr::FastBuffer buffer(reinterpret_cast<char*>(payload.data), payload.length);
        Cdr cdr(buffer, Cdr::DEFAULT_ENDIAN, kCdrVersion);
        cdr.read_encapsulation();
        Decoder decoder(cdr, payload.length);
        return decoder.participant(value) && decoder.remaining() == 0;
    } catch (const eprosima::fastcdr::exception::Exception&) {
        return false;
    }
}

}  // namespace dmw::impl
