#include "dmw/type_archive.hpp"

#include "dmw/error.hpp"

namespace dmw {

class TypeArchive::Impl {
public:
    std::uint16_t major{1};
    std::uint16_t minor{0};
    TypeArchiveCodec codec{TypeArchiveCodec::FastDds2CompatDdsCdrLe};
    TypeIdentity root_identity;
    std::vector<TypeArchiveEntry> entries;
};

bool TypeArchive::valid() const noexcept {
    return impl_ != nullptr && impl_->root_identity.valid() && !impl_->entries.empty();
}

std::uint16_t TypeArchive::format_major() const noexcept { return impl_ ? impl_->major : 0; }

std::uint16_t TypeArchive::format_minor() const noexcept { return impl_ ? impl_->minor : 0; }

TypeArchiveCodec TypeArchive::codec() const noexcept {
    return impl_ ? impl_->codec : TypeArchiveCodec::FastDds2CompatDdsCdrLe;
}

const TypeIdentity& TypeArchive::root_identity() const noexcept {
    static const TypeIdentity empty;
    return impl_ ? impl_->root_identity : empty;
}

const std::vector<TypeArchiveEntry>& TypeArchive::entries() const noexcept {
    static const std::vector<TypeArchiveEntry> empty;
    return impl_ ? impl_->entries : empty;
}

Result<std::vector<std::uint8_t>> encode_type_archive(const TypeArchive& archive) {
    if (!archive.valid()) {
        return Result<std::vector<std::uint8_t>>::failure(
            Error(ErrorCode::InvalidArgument, "TypeArchive is invalid"));
    }
    return Result<std::vector<std::uint8_t>>::failure(
        Error(ErrorCode::Unsupported, "TypeArchive codec is pending S2-12"));
}

Result<TypeArchive> decode_type_archive(
    ByteView bytes, const ExtensionResourcePolicy& limits) {
    (void)bytes;
    (void)limits;
    return Result<TypeArchive>::failure(
        Error(ErrorCode::Unsupported, "TypeArchive codec is pending S2-12"));
}

}  // namespace dmw
