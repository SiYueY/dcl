#include "dmw/observability.hpp"

#include <algorithm>
#include <array>
#include <cstdint>

#include "dmw/error.hpp"

namespace dmw {

namespace {

bool is_valid_locator_kind(LocatorKind kind) noexcept {
    switch (kind) {
        case LocatorKind::UdpV4:
        case LocatorKind::UdpV6:
        case LocatorKind::TcpV4:
        case LocatorKind::TcpV6:
        case LocatorKind::SharedMemory:
        case LocatorKind::Other:
            return true;
    }
    return false;
}

bool is_nonzero_gid(const Gid& gid) noexcept {
    return std::any_of(gid.data.begin(), gid.data.end(), [](std::uint8_t b) { return b != 0U; });
}

}  // namespace

Result<LocatorKey> LocatorKey::create(
    LocatorKind kind,
    const std::array<std::uint8_t, 16>& address,
    std::uint32_t port,
    std::int32_t opaque_kind) {
    if (!is_valid_locator_kind(kind)) {
        return Result<LocatorKey>::failure(
            Error(ErrorCode::InvalidArgument, "Invalid LocatorKind"));
    }
    if (kind != LocatorKind::Other && opaque_kind != 0) {
        return Result<LocatorKey>::failure(Error(
            ErrorCode::InvalidArgument,
            "LocatorKey opaque_kind must be zero unless kind is LocatorKind::Other"));
    }
    if (kind == LocatorKind::UdpV4 || kind == LocatorKind::TcpV4) {
        for (std::size_t i = 0; i < 12; ++i) {
            if (address[i] != 0U) {
                return Result<LocatorKey>::failure(Error(
                    ErrorCode::InvalidArgument,
                    "IPv4 LocatorKey requires upper 12 address bytes to be zero"));
            }
        }
    }
    return Result<LocatorKey>::success(LocatorKey(kind, address, port, opaque_kind));
}

bool LocatorKey::valid() const noexcept { return valid_; }

LocatorKind LocatorKey::kind() const noexcept { return kind_; }

const std::array<std::uint8_t, 16>& LocatorKey::address() const noexcept { return address_; }

std::uint32_t LocatorKey::port() const noexcept { return port_; }

std::int32_t LocatorKey::opaque_kind() const noexcept { return opaque_kind_; }

bool operator==(const LocatorKey& lhs, const LocatorKey& rhs) noexcept {
    if (lhs.valid_ != rhs.valid_) return false;
    if (!lhs.valid_) return true;
    return lhs.kind_ == rhs.kind_ && lhs.address_ == rhs.address_ && lhs.port_ == rhs.port_ &&
           lhs.opaque_kind_ == rhs.opaque_kind_;
}

Result<MetricTarget> MetricTarget::participant(const Gid& participant_gid) {
    if (!is_nonzero_gid(participant_gid)) {
        return Result<MetricTarget>::failure(
            Error(ErrorCode::InvalidArgument, "MetricTarget participant GID must be non-zero"));
    }
    MetricTarget out;
    out.kind_ = MetricTargetKind::Participant;
    out.source_ = participant_gid;
    out.valid_ = true;
    return Result<MetricTarget>::success(out);
}

Result<MetricTarget> MetricTarget::writer(const Gid& writer_gid) {
    if (!is_nonzero_gid(writer_gid)) {
        return Result<MetricTarget>::failure(
            Error(ErrorCode::InvalidArgument, "MetricTarget writer GID must be non-zero"));
    }
    MetricTarget out;
    out.kind_ = MetricTargetKind::Writer;
    out.source_ = writer_gid;
    out.valid_ = true;
    return Result<MetricTarget>::success(out);
}

Result<MetricTarget> MetricTarget::reader(const Gid& reader_gid) {
    if (!is_nonzero_gid(reader_gid)) {
        return Result<MetricTarget>::failure(
            Error(ErrorCode::InvalidArgument, "MetricTarget reader GID must be non-zero"));
    }
    MetricTarget out;
    out.kind_ = MetricTargetKind::Reader;
    out.source_ = reader_gid;
    out.valid_ = true;
    return Result<MetricTarget>::success(out);
}

Result<MetricTarget> MetricTarget::endpoint_pair(const Gid& writer_gid, const Gid& reader_gid) {
    if (!is_nonzero_gid(writer_gid) || !is_nonzero_gid(reader_gid)) {
        return Result<MetricTarget>::failure(Error(
            ErrorCode::InvalidArgument,
            "MetricTarget endpoint_pair requires non-zero writer and reader GIDs"));
    }
    MetricTarget out;
    out.kind_ = MetricTargetKind::EndpointPair;
    out.source_ = writer_gid;
    out.target_ = reader_gid;
    out.has_target_ = true;
    out.valid_ = true;
    return Result<MetricTarget>::success(out);
}

Result<MetricTarget> MetricTarget::participant_locator(
    const Gid& participant_gid, const LocatorKey& locator) {
    if (!is_nonzero_gid(participant_gid)) {
        return Result<MetricTarget>::failure(
            Error(ErrorCode::InvalidArgument, "MetricTarget participant GID must be non-zero"));
    }
    if (!locator.valid()) {
        return Result<MetricTarget>::failure(
            Error(ErrorCode::InvalidArgument, "MetricTarget requires a valid LocatorKey"));
    }
    MetricTarget out;
    out.kind_ = MetricTargetKind::ParticipantLocator;
    out.source_ = participant_gid;
    out.locator_ = locator;
    out.has_locator_ = true;
    out.valid_ = true;
    return Result<MetricTarget>::success(out);
}

Result<MetricTarget> MetricTarget::discovery_pair(
    const Gid& discoverer_participant_gid, const Gid& discovered_entity_gid) {
    if (!is_nonzero_gid(discoverer_participant_gid) || !is_nonzero_gid(discovered_entity_gid)) {
        return Result<MetricTarget>::failure(Error(
            ErrorCode::InvalidArgument,
            "MetricTarget discovery_pair requires non-zero participant and entity GIDs"));
    }
    MetricTarget out;
    out.kind_ = MetricTargetKind::DiscoveryPair;
    out.source_ = discoverer_participant_gid;
    out.target_ = discovered_entity_gid;
    out.has_target_ = true;
    out.valid_ = true;
    return Result<MetricTarget>::success(out);
}

bool MetricTarget::valid() const noexcept { return valid_; }

MetricTargetKind MetricTarget::kind() const noexcept { return kind_; }

const Gid& MetricTarget::source() const noexcept { return source_; }

bool MetricTarget::has_target() const noexcept { return has_target_; }

const Gid& MetricTarget::target() const noexcept { return target_; }

bool MetricTarget::has_locator() const noexcept { return has_locator_; }

const LocatorKey& MetricTarget::locator() const noexcept { return locator_; }

bool MetricValue::valid() const noexcept { return valid_; }

MetricValueKind MetricValue::kind() const noexcept { return kind_; }

MetricUnit MetricValue::unit() const noexcept { return unit_; }

Result<double> MetricValue::as_float64() const {
    if (!valid_) {
        return Result<double>::failure(Error(ErrorCode::InvalidState, "MetricValue is invalid"));
    }
    if (kind_ != MetricValueKind::Float64) {
        return Result<double>::failure(
            Error(ErrorCode::TypeMismatch, "MetricValue does not hold a Float64 value"));
    }
    return Result<double>::success(float64_);
}

Result<std::uint64_t> MetricValue::as_uint64() const {
    if (!valid_) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::InvalidState, "MetricValue is invalid"));
    }
    if (kind_ != MetricValueKind::UInt64) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::TypeMismatch, "MetricValue does not hold a UInt64 value"));
    }
    return Result<std::uint64_t>::success(uint64_);
}

}  // namespace dmw
