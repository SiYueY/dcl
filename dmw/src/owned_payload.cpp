#include "dmw/owned_payload.hpp"

#include <cstring>
#include <vector>

#include "dmw/error.hpp"
#include "impl/serialized_sample_access.hpp"

namespace dmw {

namespace {

Result<void> parse_encapsulation(
    ByteView bytes, std::uint16_t& encap_id, std::uint16_t& encap_opts, DataRepresentation& rep,
    CdrEndianness& endian) {
    if (!bytes.valid() || bytes.empty()) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Serialized payload must be non-empty and valid"));
    }
    if (bytes.size() < 4) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "Serialized payload must contain a 4-byte CDR encapsulation header"));
    }
    const auto* d = bytes.data();
    encap_id = static_cast<std::uint16_t>((static_cast<std::uint16_t>(d[0]) << 8U) | d[1]);
    encap_opts = static_cast<std::uint16_t>((static_cast<std::uint16_t>(d[2]) << 8U) | d[3]);

    switch (encap_id) {
        case 0x0000U:  // CDR_BE
        case 0x0002U:  // PL_CDR_BE
            rep = DataRepresentation::Xcdr1;
            endian = CdrEndianness::Big;
            return Result<void>::success();
        case 0x0001U:  // CDR_LE
        case 0x0003U:  // PL_CDR_LE
            rep = DataRepresentation::Xcdr1;
            endian = CdrEndianness::Little;
            return Result<void>::success();
        case 0x0006U:  // CDR2_BE
        case 0x0008U:  // D_CDR2_BE
        case 0x000aU:  // PL_CDR2_BE
            rep = DataRepresentation::Xcdr2;
            endian = CdrEndianness::Big;
            return Result<void>::success();
        case 0x0007U:  // CDR2_LE
        case 0x0009U:  // D_CDR2_LE
        case 0x000bU:  // PL_CDR2_LE
            rep = DataRepresentation::Xcdr2;
            endian = CdrEndianness::Little;
            return Result<void>::success();
        default:
            return Result<void>::failure(Error(
                ErrorCode::Unsupported, "Unsupported CDR encapsulation identifier"));
    }
}

}  // namespace

class OwnedPayload::Impl {
public:
    Impl(
        std::vector<std::uint8_t> data, std::uint16_t id, std::uint16_t opts,
        DataRepresentation rep, CdrEndianness endian, impl::SerializedPayloadBudget::Lease lease) noexcept
    : lease_(std::move(lease)),
      data_(std::move(data)),
      encap_id_(id),
      encap_opts_(opts),
      rep_(rep),
      endian_(endian) {}

    // Release the reservation after the buffer is destroyed.
    impl::SerializedPayloadBudget::Lease lease_;
    std::vector<std::uint8_t> data_;
    std::uint16_t encap_id_{0};
    std::uint16_t encap_opts_{0};
    DataRepresentation rep_{DataRepresentation::Xcdr1};
    CdrEndianness endian_{CdrEndianness::Little};
};

bool OwnedPayload::valid() const noexcept { return impl_ != nullptr && impl_->data_.size() >= 4; }

ByteView OwnedPayload::bytes() const noexcept {
    if (!impl_) return ByteView{};
    return ByteView(impl_->data_.data(), impl_->data_.size());
}

std::size_t OwnedPayload::size() const noexcept { return impl_ ? impl_->data_.size() : 0; }

std::uint16_t OwnedPayload::encapsulation_identifier() const noexcept {
    return impl_ ? impl_->encap_id_ : 0;
}

std::uint16_t OwnedPayload::encapsulation_options() const noexcept {
    return impl_ ? impl_->encap_opts_ : 0;
}

DataRepresentation OwnedPayload::representation() const noexcept {
    return impl_ ? impl_->rep_ : DataRepresentation::Xcdr1;
}

CdrEndianness OwnedPayload::endianness() const noexcept {
    return impl_ ? impl_->endian_ : CdrEndianness::Little;
}

namespace detail {

Result<void> OwnedPayloadAccess::validate_header(ByteView bytes) {
    std::uint16_t id = 0;
    std::uint16_t options = 0;
    DataRepresentation representation = DataRepresentation::Xcdr1;
    CdrEndianness endian = CdrEndianness::Little;
    return parse_encapsulation(bytes, id, options, representation, endian);
}

Result<OwnedPayload> OwnedPayloadAccess::create(
    ByteView bytes, const std::shared_ptr<dmw::impl::SerializedPayloadBudget>& pool) {
    std::uint16_t id = 0;
    std::uint16_t opts = 0;
    DataRepresentation rep = DataRepresentation::Xcdr1;
    CdrEndianness endian = CdrEndianness::Little;
    auto parsed = parse_encapsulation(bytes, id, opts, rep, endian);
    if (!parsed) return Result<OwnedPayload>::failure(parsed.error());

    auto lease = dmw::impl::SerializedPayloadBudget::reserve(pool, bytes.size());
    if (!lease) return Result<OwnedPayload>::failure(lease.error());

    try {
        std::vector<std::uint8_t> copy(bytes.data(), bytes.data() + bytes.size());
        auto impl = std::make_shared<const OwnedPayload::Impl>(
            std::move(copy), id, opts, rep, endian, std::move(lease.value()));
        return Result<OwnedPayload>::success(OwnedPayload(std::move(impl)));
    } catch (const std::bad_alloc&) {
        return Result<OwnedPayload>::failure(
            Error(ErrorCode::ResourceExhausted, "Failed to allocate OwnedPayload backing"));
    }
}

Result<OwnedPayload> OwnedPayloadAccess::create_from_reserved(
    std::vector<std::uint8_t> bytes, dmw::impl::SerializedPayloadBudget::Lease lease) {
    // On every failure, free the buffer before returning its budget.
    auto backing_lease = std::move(lease);
    auto backing = std::move(bytes);
    ByteView view(backing.data(), backing.size());
    std::uint16_t id = 0;
    std::uint16_t opts = 0;
    DataRepresentation rep = DataRepresentation::Xcdr1;
    CdrEndianness endian = CdrEndianness::Little;
    auto parsed = parse_encapsulation(view, id, opts, rep, endian);
    if (!parsed) return Result<OwnedPayload>::failure(parsed.error());
    if (backing_lease.bytes() < backing.capacity()) {
        return Result<OwnedPayload>::failure(
            Error(ErrorCode::ResourceExhausted, "CDR backing exceeds its reservation"));
    }

    try {
        auto impl = std::make_shared<const OwnedPayload::Impl>(
            std::move(backing), id, opts, rep, endian, std::move(backing_lease));
        return Result<OwnedPayload>::success(OwnedPayload(std::move(impl)));
    } catch (const std::bad_alloc&) {
        return Result<OwnedPayload>::failure(
            Error(ErrorCode::ResourceExhausted, "Failed to allocate OwnedPayload backing"));
    }
}

}  // namespace detail

}  // namespace dmw
