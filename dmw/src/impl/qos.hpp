#ifndef DMW_IMPL__FASTDDS__QOS_HPP_
#define DMW_IMPL__FASTDDS__QOS_HPP_

#include <cstdint>
#include <limits>

#include <fastdds/dds/publisher/qos/DataWriterQos.hpp>
#include <fastdds/dds/subscriber/qos/DataReaderQos.hpp>
#include <fastdds/rtps/attributes/HistoryAttributes.h>
#include <fastdds/rtps/common/Time_t.h>

#include "dmw/qos.hpp"
#include "dmw/runtime_mode.hpp"

namespace dmw::impl {

class QosAccess {
public:
    static QosDuration unknown_duration() noexcept {
        return QosDuration(QosDuration::Kind::Unknown, std::chrono::nanoseconds::zero());
    }

    static Qos observed(
        HistoryPolicy history, ReliabilityKind reliability, DurabilityKind durability,
        LivelinessKind liveliness, QosDuration deadline, QosDuration lifespan, QosDuration lease,
        QosDuration blocking) {
        Qos result;
        result.history_ = history;
        result.reliability_ = reliability;
        result.durability_ = durability;
        result.liveliness_ = liveliness;
        result.deadline_ = deadline;
        result.lifespan_ = lifespan;
        result.lease_ = lease;
        result.blocking_ = blocking;
        return result;
    }
};

inline Result<eprosima::fastrtps::Duration_t> to_duration(QosDuration value) {
    using eprosima::fastrtps::Duration_t;
    if (value.kind() == QosDuration::Kind::Infinite)
        return Result<Duration_t>::success(
            Duration_t(TIME_T_INFINITE_SECONDS, TIME_T_INFINITE_NANOSECONDS));
    if (value.kind() != QosDuration::Kind::Finite)
        return Result<Duration_t>::failure(
            Error(ErrorCode::InvalidArgument, "QoS duration has no requested native value"));
    const auto seconds = value.value().count() / 1000000000LL;
    if (seconds >= std::numeric_limits<std::int32_t>::max())
        return Result<Duration_t>::failure(
            Error(ErrorCode::Unsupported, "QoS duration exceeds the Fast DDS range"));
    return Result<Duration_t>::success(Duration_t(
        static_cast<std::int32_t>(seconds),
        static_cast<std::uint32_t>(value.value().count() % 1000000000LL)));
}

inline QosDuration from_duration(const eprosima::fastrtps::Duration_t& value) {
    if (value.is_infinite()) return QosDuration::infinite();
    if (value.seconds < 0 || value.nanosec >= 1000000000U) return QosAccess::unknown_duration();
    return QosDuration::finite(
               std::chrono::nanoseconds(
                   static_cast<std::int64_t>(value.seconds) * 1000000000LL + value.nanosec))
        .value();
}

template <class NativeQos>
void apply_ros2_compatibility_defaults(NativeQos& qos) noexcept {
    using namespace eprosima::fastdds::dds;
    qos.history().kind = KEEP_LAST_HISTORY_QOS;
    qos.history().depth = 10;
    qos.reliability().kind = RELIABLE_RELIABILITY_QOS;
    qos.durability().kind = VOLATILE_DURABILITY_QOS;
}

template <class NativeQos>
Result<void> apply_neutral_qos(const Qos& source, NativeQos& qos) {
    using namespace eprosima::fastdds::dds;
    if (source.history().kind == HistoryKind::Unknown ||
        source.reliability() == ReliabilityKind::Unknown ||
        source.durability() == DurabilityKind::Unknown ||
        source.liveliness() == LivelinessKind::Unknown)
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Unknown is an observed-only QoS policy"));
    if (source.history().kind == HistoryKind::KeepLast) {
        qos.history().kind = KEEP_LAST_HISTORY_QOS;
        qos.history().depth = static_cast<std::int32_t>(source.history().depth);
    } else if (source.history().kind == HistoryKind::KeepAll) {
        qos.history().kind = KEEP_ALL_HISTORY_QOS;
    }
    if (source.reliability() != ReliabilityKind::SystemDefault)
        qos.reliability().kind = source.reliability() == ReliabilityKind::Reliable
                                     ? RELIABLE_RELIABILITY_QOS
                                     : BEST_EFFORT_RELIABILITY_QOS;
    if (source.durability() != DurabilityKind::SystemDefault)
        qos.durability().kind = source.durability() == DurabilityKind::Volatile
                                    ? VOLATILE_DURABILITY_QOS
                                    : TRANSIENT_LOCAL_DURABILITY_QOS;
    if (source.liveliness() != LivelinessKind::SystemDefault)
        qos.liveliness().kind = source.liveliness() == LivelinessKind::Automatic
                                    ? AUTOMATIC_LIVELINESS_QOS
                                    : MANUAL_BY_TOPIC_LIVELINESS_QOS;
    const auto assign = [](QosDuration requested, auto& target) -> Result<void> {
        if (requested.kind() == QosDuration::Kind::SystemDefault) return Result<void>::success();
        auto converted = to_duration(requested);
        if (!converted) return Result<void>::failure(std::move(converted.error()));
        target = converted.value();
        return Result<void>::success();
    };
    auto result = assign(source.deadline(), qos.deadline().period);
    if (!result) return result;
    result = assign(source.lifespan(), qos.lifespan().duration);
    if (!result) return result;
    result = assign(source.liveliness_lease_duration(), qos.liveliness().lease_duration);
    if (!result) return result;
    return assign(source.max_blocking_time(), qos.reliability().max_blocking_time);
}

inline void apply_ros2_writer_implementation_policy(
    eprosima::fastdds::dds::DataWriterQos& qos) noexcept {
    qos.endpoint().history_memory_policy =
        eprosima::fastrtps::rtps::PREALLOCATED_WITH_REALLOC_MEMORY_MODE;
    qos.publish_mode().kind = eprosima::fastrtps::SYNCHRONOUS_PUBLISH_MODE;
    qos.data_sharing().off();
    qos.reliability().max_blocking_time = eprosima::fastrtps::Duration_t(0, 100000000U);
}

inline void apply_ros2_reader_implementation_policy(
    eprosima::fastdds::dds::DataReaderQos& qos) noexcept {
    qos.endpoint().history_memory_policy =
        eprosima::fastrtps::rtps::PREALLOCATED_WITH_REALLOC_MEMORY_MODE;
    qos.data_sharing().off();
}

inline Result<eprosima::fastdds::dds::DataWriterQos> to_writer_qos(
    const Qos& source, RuntimeMode mode, eprosima::fastdds::dds::DataWriterQos qos) {
    if (mode != RuntimeMode::DDS && mode != RuntimeMode::ROS2)
        return Result<decltype(qos)>::failure(
            Error(ErrorCode::InvalidArgument, "Invalid RuntimeMode"));
    if (mode == RuntimeMode::ROS2) {
        apply_ros2_compatibility_defaults(qos);
        apply_ros2_writer_implementation_policy(qos);
    }
    auto result = apply_neutral_qos(source, qos);
    if (!result) return Result<decltype(qos)>::failure(std::move(result.error()));
    return Result<decltype(qos)>::success(std::move(qos));
}

inline Result<eprosima::fastdds::dds::DataReaderQos> to_reader_qos(
    const Qos& source, RuntimeMode mode, eprosima::fastdds::dds::DataReaderQos qos) {
    if (mode != RuntimeMode::DDS && mode != RuntimeMode::ROS2)
        return Result<decltype(qos)>::failure(
            Error(ErrorCode::InvalidArgument, "Invalid RuntimeMode"));
    if (mode == RuntimeMode::ROS2) {
        apply_ros2_compatibility_defaults(qos);
        apply_ros2_reader_implementation_policy(qos);
    }
    auto result = apply_neutral_qos(source, qos);
    if (!result) return Result<decltype(qos)>::failure(std::move(result.error()));
    return Result<decltype(qos)>::success(std::move(qos));
}

template <class NativeReliability>
ReliabilityKind from_reliability(const NativeReliability& qos) noexcept {
    using namespace eprosima::fastdds::dds;
    if (qos.kind == RELIABLE_RELIABILITY_QOS) return ReliabilityKind::Reliable;
    if (qos.kind == BEST_EFFORT_RELIABILITY_QOS) return ReliabilityKind::BestEffort;
    return ReliabilityKind::Unknown;
}

template <class NativeDurability>
DurabilityKind from_durability(const NativeDurability& qos) noexcept {
    using namespace eprosima::fastdds::dds;
    if (qos.kind == VOLATILE_DURABILITY_QOS) return DurabilityKind::Volatile;
    if (qos.kind == TRANSIENT_LOCAL_DURABILITY_QOS) return DurabilityKind::TransientLocal;
    return DurabilityKind::Unknown;
}

template <class NativeLiveliness>
LivelinessKind from_liveliness(const NativeLiveliness& qos) noexcept {
    using namespace eprosima::fastdds::dds;
    if (qos.kind == AUTOMATIC_LIVELINESS_QOS) return LivelinessKind::Automatic;
    if (qos.kind == MANUAL_BY_TOPIC_LIVELINESS_QOS) return LivelinessKind::ManualByTopic;
    return LivelinessKind::Unknown;
}

template <class NativeQos>
Result<Qos> from_neutral_qos(const NativeQos& source) {
    using namespace eprosima::fastdds::dds;
    HistoryPolicy history{HistoryKind::Unknown, 0};
    if (source.history().kind == KEEP_LAST_HISTORY_QOS && source.history().depth > 0)
        history = {HistoryKind::KeepLast, static_cast<std::size_t>(source.history().depth)};
    else if (source.history().kind == KEEP_ALL_HISTORY_QOS)
        history.kind = HistoryKind::KeepAll;
    return Result<Qos>::success(QosAccess::observed(
        history, from_reliability(source.reliability()), from_durability(source.durability()),
        from_liveliness(source.liveliness()), from_duration(source.deadline().period),
        from_duration(source.lifespan().duration),
        from_duration(source.liveliness().lease_duration),
        from_duration(source.reliability().max_blocking_time)));
}

template <class DiscoveryQos>
Result<Qos> from_discovery_qos(const DiscoveryQos& source) {
    return Result<Qos>::success(QosAccess::observed(
        {HistoryKind::Unknown, 0}, from_reliability(source.m_reliability),
        from_durability(source.m_durability), from_liveliness(source.m_liveliness),
        from_duration(source.m_deadline.period), from_duration(source.m_lifespan.duration),
        from_duration(source.m_liveliness.lease_duration), QosAccess::unknown_duration()));
}

template <class DiscoveryQos>
Qos discovery_qos_or_unknown(const DiscoveryQos& source) noexcept {
    return from_discovery_qos(source).value();
}

}  // namespace dmw::impl

#endif  // DMW_IMPL__FASTDDS__QOS_HPP_
