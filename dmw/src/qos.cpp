#include "dmw/qos.hpp"

#include <cstdint>
#include <exception>
#include <limits>

namespace dmw {
namespace {

Result<void> invalid(const char* message) {
    return Result<void>::failure(Error(ErrorCode::InvalidArgument, message));
}

Result<void> set_duration(QosDuration& target, QosDuration value) {
    if (value.kind() == QosDuration::Kind::Unknown)
        return invalid("Unknown is an observed-only QoS duration");
    target = value;
    return Result<void>::success();
}

bool unresolved(QosDuration value) noexcept {
    return value.kind() == QosDuration::Kind::SystemDefault ||
           value.kind() == QosDuration::Kind::Unknown;
}

bool exceeds(QosDuration offered, QosDuration requested) {
    if (unresolved(offered) || unresolved(requested) ||
        requested.kind() == QosDuration::Kind::Infinite)
        return false;
    return offered.kind() == QosDuration::Kind::Infinite || offered.value() > requested.value();
}

}  // namespace

QosDuration QosDuration::system_default() noexcept {
    return QosDuration(Kind::SystemDefault, std::chrono::nanoseconds::zero());
}

QosDuration QosDuration::infinite() noexcept {
    return QosDuration(Kind::Infinite, std::chrono::nanoseconds::zero());
}

Result<QosDuration> QosDuration::finite(std::chrono::nanoseconds value) {
    if (value < std::chrono::nanoseconds::zero())
        return Result<QosDuration>::failure(
            Error(ErrorCode::InvalidArgument, "QoS duration must not be negative"));
    return Result<QosDuration>::success(QosDuration(Kind::Finite, value));
}

std::chrono::nanoseconds QosDuration::value() const {
    if (kind_ != Kind::Finite) std::terminate();
    return value_;
}

Qos Qos::system_default() { return {}; }

Qos Qos::ros2_default() {
    Qos result;
    result.history_ = {HistoryKind::KeepLast, 10};
    result.reliability_ = ReliabilityKind::Reliable;
    result.durability_ = DurabilityKind::Volatile;
    return result;
}

Result<Qos> Qos::keep_last(std::size_t depth) {
    auto result = ros2_default();
    auto checked = result.set_history({HistoryKind::KeepLast, depth});
    if (!checked) return Result<Qos>::failure(std::move(checked.error()));
    return Result<Qos>::success(std::move(result));
}

Qos Qos::ros2_services_default() { return ros2_default(); }

Qos Qos::ros2_sensor_data() {
    auto result = ros2_default();
    result.history_.depth = 5;
    result.reliability_ = ReliabilityKind::BestEffort;
    return result;
}

Qos Qos::ros2_parameters() {
    auto result = ros2_default();
    result.history_.depth = 1000;
    return result;
}

Qos Qos::ros2_parameter_events() { return ros2_parameters(); }

Qos Qos::ros2_action_status_default() {
    auto result = ros2_default();
    result.history_.depth = 1;
    result.durability_ = DurabilityKind::TransientLocal;
    return result;
}

Result<void> Qos::set_history(HistoryPolicy value) {
    if (value.kind == HistoryKind::KeepLast) {
        if (value.depth == 0 ||
            value.depth > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
            return invalid("KeepLast depth is outside the supported range");
    } else if (
        (value.kind != HistoryKind::SystemDefault && value.kind != HistoryKind::KeepAll) ||
        value.depth != 0) {
        return invalid("Invalid requested history policy");
    }
    history_ = value;
    return Result<void>::success();
}

Result<void> Qos::set_reliability(ReliabilityKind value) {
    if (value != ReliabilityKind::SystemDefault && value != ReliabilityKind::BestEffort &&
        value != ReliabilityKind::Reliable)
        return invalid("Invalid requested reliability policy");
    reliability_ = value;
    return Result<void>::success();
}

Result<void> Qos::set_durability(DurabilityKind value) {
    if (value != DurabilityKind::SystemDefault && value != DurabilityKind::Volatile &&
        value != DurabilityKind::TransientLocal)
        return invalid("Invalid requested durability policy");
    durability_ = value;
    return Result<void>::success();
}

Result<void> Qos::set_liveliness(LivelinessKind value) {
    if (value != LivelinessKind::SystemDefault && value != LivelinessKind::Automatic &&
        value != LivelinessKind::ManualByTopic)
        return invalid("Invalid requested liveliness policy");
    liveliness_ = value;
    return Result<void>::success();
}

Result<void> Qos::set_deadline(QosDuration value) { return set_duration(deadline_, value); }

Result<void> Qos::set_lifespan(QosDuration value) { return set_duration(lifespan_, value); }

Result<void> Qos::set_liveliness_lease_duration(QosDuration value) {
    return set_duration(lease_, value);
}

Result<void> Qos::set_max_blocking_time(QosDuration value) {
    return set_duration(blocking_, value);
}

QosCompatibilityResult check_qos_compatibility(const Qos& offered, const Qos& requested) {
    if (offered.reliability() == ReliabilityKind::BestEffort &&
        requested.reliability() == ReliabilityKind::Reliable)
        return {
            QosCompatibility::Incompatible,
            "A best-effort publisher cannot satisfy a reliable subscriber"};
    if (offered.durability() == DurabilityKind::Volatile &&
        requested.durability() == DurabilityKind::TransientLocal)
        return {
            QosCompatibility::Incompatible,
            "A volatile publisher cannot satisfy a transient-local subscriber"};
    if (offered.liveliness() == LivelinessKind::Automatic &&
        requested.liveliness() == LivelinessKind::ManualByTopic)
        return {
            QosCompatibility::Incompatible,
            "Automatic liveliness cannot satisfy manual-by-topic liveliness"};
    if (exceeds(offered.deadline(), requested.deadline()))
        return {QosCompatibility::Incompatible, "Offered deadline exceeds the requested deadline"};
    if (exceeds(offered.liveliness_lease_duration(), requested.liveliness_lease_duration()))
        return {
            QosCompatibility::Incompatible,
            "Offered liveliness lease exceeds the requested liveliness lease"};

    const auto unknown = [](const Qos& value) {
        return value.reliability() == ReliabilityKind::SystemDefault ||
               value.reliability() == ReliabilityKind::Unknown ||
               value.durability() == DurabilityKind::SystemDefault ||
               value.durability() == DurabilityKind::Unknown ||
               value.liveliness() == LivelinessKind::SystemDefault ||
               value.liveliness() == LivelinessKind::Unknown || unresolved(value.deadline()) ||
               unresolved(value.liveliness_lease_duration());
    };
    if (unknown(offered) || unknown(requested))
        return {
            QosCompatibility::Warning, "Compatibility depends on unresolved middleware policies"};
    return {QosCompatibility::Compatible, {}};
}

}  // namespace dmw
