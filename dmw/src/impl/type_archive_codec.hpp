#ifndef DMW_IMPL__TYPE_ARCHIVE_CODEC_HPP_
#define DMW_IMPL__TYPE_ARCHIVE_CODEC_HPP_

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <fastrtps/types/TypeIdentifier.h>
#include <fastrtps/types/TypeObject.h>

#include "dmw/byte_view.hpp"
#include "dmw/extension_resource_policy.hpp"
#include "dmw/result.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/type_archive.hpp"

namespace dmw::impl {

struct DecodedTypeArchive {
    TypeIdentity root_identity;
    eprosima::fastrtps::types::TypeIdentifier complete_id;
    std::optional<eprosima::fastrtps::types::TypeIdentifier> minimal_id;
    /// Canonical identifier bytes -> decoded TypeIdentifier.
    std::map<std::vector<std::uint8_t>, eprosima::fastrtps::types::TypeIdentifier> identifiers;
    /// Canonical identifier bytes -> decoded TypeObject.
    std::map<std::vector<std::uint8_t>, eprosima::fastrtps::types::TypeObject> objects;
    /// Canonical identifier bytes -> raw canonical TypeObject bytes.
    std::map<std::vector<std::uint8_t>, std::vector<std::uint8_t>> raw_objects;
    /// Bottom-up topological dependency order (dependencies before dependents).
    std::vector<std::vector<std::uint8_t>> topological_order;
    /// Optional minimal counterpart mapping (complete key -> minimal id) when both exist.
    std::map<std::vector<std::uint8_t>, eprosima::fastrtps::types::TypeIdentifier>
        complete_to_minimal;
    std::size_t total_object_bytes{0};
};

Result<std::vector<std::uint8_t>> encode_type_identifier_compat(
    const eprosima::fastrtps::types::TypeIdentifier& id, std::size_t max_bytes);

Result<std::vector<std::uint8_t>> encode_type_object_compat(
    const eprosima::fastrtps::types::TypeObject& obj, std::size_t max_bytes);

Result<eprosima::fastrtps::types::TypeIdentifier> decode_type_identifier_compat(
    ByteView bytes, const ExtensionResourcePolicy& limits);

Result<eprosima::fastrtps::types::TypeObject> decode_type_object_compat(
    ByteView bytes, const ExtensionResourcePolicy& limits);

/// Pure Stage-A zero-mutation validation & topological closure decode of a TypeArchive.
Result<DecodedTypeArchive> validate_and_decode_archive(
    const TypeArchive& archive, const ExtensionResourcePolicy& limits);

/// Export a RuntimeType into a canonical self-contained TypeArchive Format 1.0 value.
Result<TypeArchive> export_runtime_type_archive(const RuntimeType& type);

/// Compute binary size of an archive if encoded in Format 1.0.
std::size_t estimate_archive_encoded_bytes(const TypeArchive& archive) noexcept;

}  // namespace dmw::impl

#endif  // DMW_IMPL__TYPE_ARCHIVE_CODEC_HPP_
