#include "dmw/type_archive.hpp"

#include <cstring>
#include <utility>

#include "dmw/error.hpp"
#include "impl/extension_runtime.hpp"
#include "impl/type_archive_access.hpp"
#include "impl/type_archive_codec.hpp"
#include "impl/type_identity.hpp"

namespace dmw {

namespace {

constexpr std::uint8_t kMagic[8] = {'D', 'C', 'L', 'T', 'A', 'R', 'C', 'H'};

void write_u16_le(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void write_u32_le(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFU));
    }
}

void write_field(std::vector<std::uint8_t>& out, const std::uint8_t* data, std::size_t len) {
    write_u32_le(out, static_cast<std::uint32_t>(len));
    if (len > 0) {
        out.insert(out.end(), data, data + len);
    }
}

class BinaryReader {
public:
    explicit BinaryReader(ByteView view) noexcept : data_(view.data()), size_(view.size()) {}

    Result<std::uint16_t> read_u16() {
        if (pos_ > size_ || size_ - pos_ < 2) {
            return Result<std::uint16_t>::failure(
                Error(ErrorCode::ProtocolFault, "TypeArchive header is truncated"));
        }
        const std::uint16_t v = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(data_[pos_]) |
            (static_cast<std::uint16_t>(data_[pos_ + 1]) << 8U));
        pos_ += 2;
        return Result<std::uint16_t>::success(v);
    }

    Result<std::uint32_t> read_u32() {
        if (pos_ > size_ || size_ - pos_ < 4) {
            return Result<std::uint32_t>::failure(
                Error(ErrorCode::ProtocolFault, "TypeArchive length field is truncated"));
        }
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            v |= static_cast<std::uint32_t>(data_[pos_++]) << (8 * i);
        }
        return Result<std::uint32_t>::success(v);
    }

    Result<std::vector<std::uint8_t>> read_field(std::size_t max_len) {
        auto len_res = read_u32();
        if (!len_res) return Result<std::vector<std::uint8_t>>::failure(len_res.error());
        const std::size_t len = len_res.value();
        if (len > max_len) {
            return Result<std::vector<std::uint8_t>>::failure(
                Error(ErrorCode::ResourceExhausted, "TypeArchive field exceeds resource limit"));
        }
        if (pos_ > size_ || len > size_ - pos_) {
            return Result<std::vector<std::uint8_t>>::failure(
                Error(ErrorCode::ProtocolFault, "TypeArchive field payload is truncated"));
        }
        std::vector<std::uint8_t> out(data_ + pos_, data_ + pos_ + len);
        pos_ += len;
        return Result<std::vector<std::uint8_t>>::success(std::move(out));
    }

    void advance(std::size_t n) noexcept { pos_ += n; }
    std::size_t pos() const noexcept { return pos_; }
    std::size_t size() const noexcept { return size_; }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_{0};
};

}  // namespace

class TypeArchive::Impl {
public:
    Impl(
        std::uint16_t maj, std::uint16_t min, TypeArchiveCodec c, TypeIdentity root,
        std::vector<TypeArchiveEntry> ent, impl::BudgetPool::Lease l) noexcept
    : major(maj),
      minor(min),
      codec(c),
      root_identity(std::move(root)),
      entries(std::move(ent)),
      lease(std::move(l)) {}

    std::uint16_t major{1};
    std::uint16_t minor{0};
    TypeArchiveCodec codec{TypeArchiveCodec::FastDds2CompatDdsCdrLe};
    TypeIdentity root_identity;
    std::vector<TypeArchiveEntry> entries;
    impl::BudgetPool::Lease lease;
};

namespace detail {

TypeArchive TypeArchiveAccess::create(
    std::uint16_t major, std::uint16_t minor, TypeArchiveCodec codec, TypeIdentity root_identity,
    std::vector<TypeArchiveEntry> entries, dmw::impl::BudgetPool::Lease lease) {
    return TypeArchive(std::make_shared<const TypeArchive::Impl>(
        major, minor, codec, std::move(root_identity), std::move(entries), std::move(lease)));
}

}  // namespace detail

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
    if (archive.format_major() != 1 || archive.format_minor() != 0) {
        return Result<std::vector<std::uint8_t>>::failure(
            Error(ErrorCode::Unsupported, "Unsupported TypeArchive format version"));
    }
    if (archive.codec() != TypeArchiveCodec::FastDds2CompatDdsCdrLe) {
        return Result<std::vector<std::uint8_t>>::failure(
            Error(ErrorCode::Unsupported, "Unsupported TypeArchive codec"));
    }

    const auto& root = archive.root_identity();
    const auto& entries = archive.entries();
    const std::size_t est = impl::estimate_archive_encoded_bytes(archive);
    std::vector<std::uint8_t> out;
    out.reserve(est);

    out.insert(out.end(), std::begin(kMagic), std::end(kMagic));
    write_u16_le(out, archive.format_major());
    write_u16_le(out, archive.format_minor());
    write_u16_le(out, static_cast<std::uint16_t>(archive.codec()));
    write_u16_le(out, 0U);  // reserved flags

    const auto name = root.wire_type_name();
    write_field(out, reinterpret_cast<const std::uint8_t*>(name.data()), name.size());

    if (root.minimal_identifier().valid()) {
        const auto mb = root.minimal_identifier().bytes();
        write_field(out, mb.data(), mb.size());
    } else {
        write_u32_le(out, 0U);
    }

    if (root.complete_identifier().valid()) {
        const auto cb = root.complete_identifier().bytes();
        write_field(out, cb.data(), cb.size());
    } else {
        write_u32_le(out, 0U);
    }

    write_u32_le(out, static_cast<std::uint32_t>(entries.size()));
    for (const auto& e : entries) {
        const auto ib = e.identifier.bytes();
        write_field(out, ib.data(), ib.size());
        write_field(out, e.type_object_bytes.data(), e.type_object_bytes.size());
    }

    return Result<std::vector<std::uint8_t>>::success(std::move(out));
}

Result<TypeArchive> decode_type_archive(
    ByteView bytes, const ExtensionResourcePolicy& limits) {
    auto pol_ok = impl::validate_extension_resource_policy(limits);
    if (!pol_ok) return Result<TypeArchive>::failure(pol_ok.error());

    if (!bytes.valid() || bytes.size() < 16) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::ProtocolFault, "TypeArchive binary buffer is too small"));
    }
    if (bytes.size() > limits.max_type_archive_bytes) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::ResourceExhausted, "TypeArchive exceeds max_type_archive_bytes"));
    }
    if (std::memcmp(bytes.data(), kMagic, sizeof(kMagic)) != 0) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::ProtocolFault, "TypeArchive magic header mismatch"));
    }

    BinaryReader reader(bytes);
    reader.advance(sizeof(kMagic));
    auto major = reader.read_u16();
    auto minor = reader.read_u16();
    auto codec_raw = reader.read_u16();
    auto flags = reader.read_u16();
    if (!major || !minor || !codec_raw || !flags) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::ProtocolFault, "TypeArchive header is truncated"));
    }
    if (major.value() != 1 || minor.value() != 0) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::Unsupported, "Unsupported TypeArchive format version"));
    }
    if (codec_raw.value() != static_cast<std::uint16_t>(TypeArchiveCodec::FastDds2CompatDdsCdrLe)) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::Unsupported, "Unsupported TypeArchive codec identifier"));
    }
    if (flags.value() != 0) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::Unsupported, "Unsupported TypeArchive header flags"));
    }

    auto name_bytes = reader.read_field(4096U);
    if (!name_bytes) return Result<TypeArchive>::failure(name_bytes.error());
    if (name_bytes.value().empty()) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::ProtocolFault, "TypeArchive wire_type_name is empty"));
    }
    for (std::uint8_t ch : name_bytes.value()) {
        if (ch == 0) {
            return Result<TypeArchive>::failure(
                Error(ErrorCode::ProtocolFault, "TypeArchive wire_type_name contains NUL"));
        }
    }
    std::string wire_name(name_bytes.value().begin(), name_bytes.value().end());

    auto min_bytes = reader.read_field(limits.max_type_identifier_bytes);
    if (!min_bytes) return Result<TypeArchive>::failure(min_bytes.error());
    auto com_bytes = reader.read_field(limits.max_type_identifier_bytes);
    if (!com_bytes) return Result<TypeArchive>::failure(com_bytes.error());
    if (com_bytes.value().empty()) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::ProtocolFault, "TypeArchive root complete_identifier is empty"));
    }

    auto count_res = reader.read_u32();
    if (!count_res) return Result<TypeArchive>::failure(count_res.error());
    const std::uint32_t entry_count = count_res.value();
    if (entry_count == 0) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::ProtocolFault, "TypeArchive entry_count is zero"));
    }
    if (entry_count > limits.max_type_archive_entries) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::ResourceExhausted, "TypeArchive exceeds max_type_archive_entries"));
    }

    std::vector<TypeArchiveEntry> entries;
    entries.reserve(entry_count);
    for (std::uint32_t i = 0; i < entry_count; ++i) {
        auto id_bytes = reader.read_field(limits.max_type_identifier_bytes);
        if (!id_bytes) return Result<TypeArchive>::failure(id_bytes.error());
        auto obj_bytes = reader.read_field(limits.max_type_object_bytes);
        if (!obj_bytes) return Result<TypeArchive>::failure(obj_bytes.error());
        if (id_bytes.value().empty() || obj_bytes.value().empty()) {
            return Result<TypeArchive>::failure(
                Error(ErrorCode::ProtocolFault, "TypeArchive contains empty entry"));
        }
        entries.push_back(TypeArchiveEntry{
            detail::TypeIdentityAccess::create_identifier(id_bytes.value()),
            std::move(obj_bytes.value())});
    }

    if (reader.pos() != reader.size()) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::ProtocolFault, "TypeArchive contains trailing bytes"));
    }

    TypeIdentity root_id = impl::TypeIdentityAccess::create(
        std::move(wire_name), std::move(min_bytes.value()), std::move(com_bytes.value()));
    TypeArchive archive = detail::TypeArchiveAccess::create(
        major.value(), minor.value(), TypeArchiveCodec::FastDds2CompatDdsCdrLe, std::move(root_id),
        std::move(entries));

    // Full Stage-A inner grammar, hash, closure, and pairing validation!
    auto validated = impl::validate_and_decode_archive(archive, limits);
    if (!validated) return Result<TypeArchive>::failure(validated.error());

    // Canonical binary determinism check.
    auto reencoded = encode_type_archive(archive);
    if (!reencoded) return Result<TypeArchive>::failure(reencoded.error());
    if (reencoded.value().size() != bytes.size() ||
        std::memcmp(reencoded.value().data(), bytes.data(), bytes.size()) != 0) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::ProtocolFault, "TypeArchive failed canonical round-trip check"));
    }

    return Result<TypeArchive>::success(std::move(archive));
}

}  // namespace dmw
