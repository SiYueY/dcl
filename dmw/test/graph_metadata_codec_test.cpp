#include <cassert>
#include <cstdlib>
#include <cstring>
#include <new>
#include <fastcdr/Cdr.h>
#include <fastcdr/FastBuffer.h>
#include <fastcdr/config.h>

#include "impl/graph_metadata.hpp"
#include "impl/graph_metadata_codec.hpp"

namespace {
thread_local std::size_t allocation_limit = static_cast<std::size_t>(-1);
thread_local std::size_t rejected_allocations = 0;
}  // namespace
void* operator new(std::size_t size) {
    if (size > allocation_limit) {
        ++rejected_allocations;
        throw std::bad_alloc();
    }
    if (auto* result = std::malloc(size ? size : 1)) return result;
    throw std::bad_alloc();
}
void operator delete(void* data) noexcept { std::free(data); }
void operator delete(void* data, std::size_t) noexcept { std::free(data); }

namespace {
std::size_t legacy_encode(
    const dmw::impl::RmwParticipantEntitiesInfo& input,
    eprosima::fastrtps::rtps::SerializedPayload_t& payload) {
    using Cdr = eprosima::fastcdr::Cdr;
    eprosima::fastcdr::FastBuffer buffer(reinterpret_cast<char*>(payload.data), payload.max_size);
#if FASTCDR_VERSION_MAJOR >= 2
    Cdr cdr(buffer, Cdr::DEFAULT_ENDIAN, eprosima::fastcdr::DDS_CDR);
#else
    Cdr cdr(buffer, Cdr::DEFAULT_ENDIAN, Cdr::DDS_CDR);
#endif
    cdr.serialize_encapsulation();
    for (auto byte : input.gid.data) cdr << byte;
    cdr << static_cast<std::uint32_t>(input.node_entities_info_seq.size());
    for (const auto& node : input.node_entities_info_seq) {
        cdr << node.node_namespace << node.node_name;
        cdr << static_cast<std::uint32_t>(node.reader_gids.size());
        for (const auto& gid : node.reader_gids)
            for (auto byte : gid.data) cdr << byte;
        cdr << static_cast<std::uint32_t>(node.writer_gids.size());
        for (const auto& gid : node.writer_gids)
            for (auto byte : gid.data) cdr << byte;
    }
#if FASTCDR_VERSION_MAJOR >= 2
    return cdr.get_serialized_data_length();
#else
    return cdr.getSerializedDataLength();
#endif
}
}  // namespace

int main() {
    using namespace dmw::impl;
    RmwParticipantEntitiesInfo input;
    input.gid.data[0] = 37;
    for (std::size_t length = 0; length < 9; ++length) {
        input.node_entities_info_seq.resize(3);
        for (auto& node : input.node_entities_info_seq) {
            node.node_namespace = std::string(length, 'a');
            node.node_name = std::string(length + 1, 'b');
            node.reader_gids.resize(length % 3);
            node.writer_gids.resize((length + 1) % 3);
        }
        const auto size = graph_metadata_size(input);
        eprosima::fastrtps::rtps::SerializedPayload_t wire(size), oracle(size + 32);
        assert(legacy_encode(input, oracle) == size);
        assert(encode_graph_metadata(input, wire, size));
        assert(wire.length == size && std::memcmp(wire.data, oracle.data, size) == 0);
        RmwParticipantEntitiesInfo output;
        assert(decode_graph_metadata(wire, output, size));
        assert(output.gid.data == input.gid.data);
        assert(output.node_entities_info_seq.size() == 3);
        assert(
            output.node_entities_info_seq[1].node_name ==
            input.node_entities_info_seq[1].node_name);
        assert(output.node_entities_info_seq[2].reader_gids.size() == length % 3);
        assert(!decode_graph_metadata(wire, output, size - 1));
        assert(!encode_graph_metadata(input, wire, size - 1));
    }
    input.node_entities_info_seq.resize(64);
    for (auto& node : input.node_entities_info_seq) {
        node.node_namespace.assign(1024, 'n');
        node.node_name.assign(1024, 's');
    }
    auto size = graph_metadata_size(input);
    assert(size > 65536);
    eprosima::fastrtps::rtps::SerializedPayload_t large(size);
    assert(encode_graph_metadata(input, large, size));
    RmwParticipantEntitiesInfo decoded;
    assert(decode_graph_metadata(large, decoded, size));
    assert(decoded.node_entities_info_seq.size() == 64);

    input.node_entities_info_seq.resize(1);
    auto& node = input.node_entities_info_seq[0];
    node.node_namespace = "/";
    node.node_name = "n";
    node.reader_gids.clear();
    node.writer_gids.clear();
    size = graph_metadata_size(input);
    eprosima::fastrtps::rtps::SerializedPayload_t valid(size), malformed(size);
    assert(encode_graph_metadata(input, valid, size));
    const auto nodes_offset = 4 + kRmwGidSize;
    // Corrupt each independently declared count/length, preserving valid CDR.
    for (auto offset :
         {nodes_offset, nodes_offset + 4, nodes_offset + 12, nodes_offset + 20,
          nodes_offset + 24}) {
        std::memcpy(malformed.data, valid.data, size);
        malformed.length = size;
        std::memset(malformed.data + offset, 255, 4);
        RmwParticipantEntitiesInfo output;
        allocation_limit = 4096;
        assert(!decode_graph_metadata(malformed, output, size));
        allocation_limit = static_cast<std::size_t>(-1);
        assert(rejected_allocations == 0);
    }
    for (std::uint32_t truncated = 0; truncated < size; ++truncated) {
        malformed.length = truncated;
        std::memcpy(malformed.data, valid.data, size);
        RmwParticipantEntitiesInfo output;
        assert(!decode_graph_metadata(malformed, output, size));
    }
}
