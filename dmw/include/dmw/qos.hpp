#ifndef DMW_QOS_HPP_
#define DMW_QOS_HPP_

#include <chrono>
#include <cstddef>
#include <string>

#include "dmw/result.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {
namespace impl {
class QosAccess;
}

enum class HistoryKind { SystemDefault, KeepLast, KeepAll, Unknown };
enum class ReliabilityKind { SystemDefault, BestEffort, Reliable, Unknown };
enum class DurabilityKind { SystemDefault, Volatile, TransientLocal, Unknown };
enum class LivelinessKind { SystemDefault, Automatic, ManualByTopic, Unknown };

struct HistoryPolicy {
    HistoryKind kind;
    std::size_t depth;
};

/// Unknown is produced only by reverse mapping unavailable native information.
class DMW_PUBLIC QosDuration {
public:
    enum class Kind { SystemDefault, Infinite, Finite, Unknown };
    static QosDuration system_default() noexcept;
    static QosDuration infinite() noexcept;
    static Result<QosDuration> finite(std::chrono::nanoseconds value);
    Kind kind() const noexcept { return kind_; }

    std::chrono::nanoseconds value() const;

private:
    friend class impl::QosAccess;
    QosDuration(Kind kind, std::chrono::nanoseconds value) noexcept : kind_(kind), value_(value) {}

    Kind kind_;
    std::chrono::nanoseconds value_;
};

/// Middleware-neutral requested or observed QoS value.
class DMW_PUBLIC Qos {
public:
    Qos() = default;
    static Qos system_default();
    static Qos ros2_default();
    static Result<Qos> keep_last(std::size_t depth);
    static Qos ros2_services_default();
    static Qos ros2_sensor_data();
    static Qos ros2_parameters();
    static Qos ros2_parameter_events();
    static Qos ros2_action_status_default();

    HistoryPolicy history() const noexcept { return history_; }

    ReliabilityKind reliability() const noexcept { return reliability_; }

    DurabilityKind durability() const noexcept { return durability_; }

    LivelinessKind liveliness() const noexcept { return liveliness_; }

    QosDuration deadline() const noexcept { return deadline_; }

    QosDuration lifespan() const noexcept { return lifespan_; }

    QosDuration liveliness_lease_duration() const noexcept { return lease_; }

    QosDuration max_blocking_time() const noexcept { return blocking_; }

    Result<void> set_history(HistoryPolicy value);
    Result<void> set_reliability(ReliabilityKind value);
    Result<void> set_durability(DurabilityKind value);
    Result<void> set_liveliness(LivelinessKind value);
    Result<void> set_deadline(QosDuration value);
    Result<void> set_lifespan(QosDuration value);
    Result<void> set_liveliness_lease_duration(QosDuration value);
    Result<void> set_max_blocking_time(QosDuration value);

private:
    friend class impl::QosAccess;
    HistoryPolicy history_{HistoryKind::SystemDefault, 0};
    ReliabilityKind reliability_{ReliabilityKind::SystemDefault};
    DurabilityKind durability_{DurabilityKind::SystemDefault};
    LivelinessKind liveliness_{LivelinessKind::SystemDefault};
    QosDuration deadline_{QosDuration::system_default()};
    QosDuration lifespan_{QosDuration::system_default()};
    QosDuration lease_{QosDuration::system_default()};
    QosDuration blocking_{QosDuration::system_default()};
};

enum class QosCompatibility { Compatible, Warning, Incompatible };
struct QosCompatibilityResult {
    QosCompatibility compatibility;
    std::string reason;
};

DMW_PUBLIC QosCompatibilityResult check_qos_compatibility(const Qos& offered, const Qos& requested);

}  // namespace dmw

#endif  // DMW_QOS_HPP_
