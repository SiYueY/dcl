#ifndef DMW_TYPE_ARCHIVE_HPP_
#define DMW_TYPE_ARCHIVE_HPP_

#include <cstdint>
#include <memory>
#include <vector>

#include "dmw/byte_view.hpp"
#include "dmw/extension_resource_policy.hpp"
#include "dmw/result.hpp"
#include "dmw/type_identity.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {

namespace detail {
class TypeArchiveAccess;
}  // namespace detail

enum class TypeArchiveCodec : std::uint16_t {
    FastDds2CompatDdsCdrLe = 1
};

struct TypeArchiveEntry {
    TypeIdentifierValue identifier;
    std::vector<std::uint8_t> type_object_bytes;
};

class DMW_PUBLIC TypeArchive {
public:
    TypeArchive() noexcept = default;

    TypeArchive(const TypeArchive&) noexcept = default;
    TypeArchive& operator=(const TypeArchive&) noexcept = default;
    TypeArchive(TypeArchive&&) noexcept = default;
    TypeArchive& operator=(TypeArchive&&) noexcept = default;

    bool valid() const noexcept;

    std::uint16_t format_major() const noexcept;

    std::uint16_t format_minor() const noexcept;

    TypeArchiveCodec codec() const noexcept;

    const TypeIdentity& root_identity() const noexcept;

    const std::vector<TypeArchiveEntry>& entries() const noexcept;

private:
    friend class detail::TypeArchiveAccess;

    class Impl;

    explicit TypeArchive(std::shared_ptr<const Impl> impl) noexcept
    : impl_(std::move(impl)) {}

    std::shared_ptr<const Impl> impl_;
};

DMW_PUBLIC Result<std::vector<std::uint8_t>> encode_type_archive(
    const TypeArchive& archive);

DMW_PUBLIC Result<TypeArchive> decode_type_archive(
    ByteView bytes, const ExtensionResourcePolicy& limits);

}  // namespace dmw

#endif  // DMW_TYPE_ARCHIVE_HPP_
