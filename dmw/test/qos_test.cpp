#include <cassert>
#include <chrono>
#include <cstdint>
#include <limits>

#include <fastdds/dds/core/policy/QosPolicies.hpp>

#include "dmw/qos.hpp"
#include "impl/qos.hpp"
#include "impl/history_limits.hpp"
#include "impl/return_code.hpp"

int main() {
    using ReturnCode = eprosima::fastrtps::types::ReturnCode_t;
    assert(
        dmw::impl::to_return_code(ReturnCode::RETCODE_OUT_OF_RESOURCES) ==
        dmw::ErrorCode::ResourceExhausted);
    assert(
        dmw::impl::to_return_code(ReturnCode::RETCODE_INCONSISTENT_POLICY) ==
        dmw::ErrorCode::IncompatibleQos);
    assert(dmw::impl::to_return_code(ReturnCode::RETCODE_TIMEOUT) == dmw::ErrorCode::Timeout);
    dmw::Qos qos;
    assert(qos.set_history({dmw::HistoryKind::KeepLast, 7}));
    assert(qos.set_reliability(dmw::ReliabilityKind::Reliable));
    assert(qos.set_durability(dmw::DurabilityKind::TransientLocal));
    const auto deadline = dmw::QosDuration::finite(std::chrono::milliseconds(250));
    const auto lifespan = dmw::QosDuration::finite(std::chrono::seconds(2));
    assert(deadline);
    assert(lifespan);
    assert(qos.set_deadline(deadline.value()));
    assert(qos.set_lifespan(lifespan.value()));
    assert(qos.set_liveliness(dmw::LivelinessKind::ManualByTopic));
    assert(qos.set_liveliness_lease_duration(dmw::QosDuration::infinite()));

    const auto writer = dmw::impl::to_writer_qos(
        qos, dmw::RuntimeMode::DDS, eprosima::fastdds::dds::DATAWRITER_QOS_DEFAULT);
    assert(writer);
    assert(writer.value().history().kind == eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS);
    assert(writer.value().history().depth == 7);
    assert(writer.value().reliability().kind == eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS);
    assert(
        writer.value().durability().kind == eprosima::fastdds::dds::TRANSIENT_LOCAL_DURABILITY_QOS);
    assert(writer.value().deadline().period.seconds == 0);
    assert(writer.value().deadline().period.nanosec == 250000000U);
    assert(writer.value().lifespan().duration.seconds == 2);
    assert(
        writer.value().liveliness().kind == eprosima::fastdds::dds::MANUAL_BY_TOPIC_LIVELINESS_QOS);

    const auto reader = dmw::impl::to_reader_qos(
        qos, dmw::RuntimeMode::DDS, eprosima::fastdds::dds::DATAREADER_QOS_DEFAULT);
    assert(reader);
    assert(reader.value().history().depth == 7);

    dmw::Qos keep_all;
    assert(keep_all.set_history({dmw::HistoryKind::KeepAll, 0}));
    assert(keep_all.set_reliability(dmw::ReliabilityKind::BestEffort));
    assert(keep_all.set_durability(dmw::DurabilityKind::Volatile));
    const auto keep_all_writer = dmw::impl::to_writer_qos(
        keep_all, dmw::RuntimeMode::DDS, eprosima::fastdds::dds::DATAWRITER_QOS_DEFAULT);
    assert(keep_all_writer);
    assert(keep_all_writer.value().history().kind == eprosima::fastdds::dds::KEEP_ALL_HISTORY_QOS);
    assert(
        keep_all_writer.value().reliability().kind ==
        eprosima::fastdds::dds::BEST_EFFORT_RELIABILITY_QOS);
    assert(
        keep_all_writer.value().durability().kind ==
        eprosima::fastdds::dds::VOLATILE_DURABILITY_QOS);

    assert(!dmw::Qos::keep_last(0));
    assert(!dmw::Qos::keep_last(
        static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()) + 1U));
    const auto preset = dmw::Qos::keep_last(7);
    assert(preset && preset.value().history().depth == 7);
    assert(preset.value().reliability() == dmw::ReliabilityKind::Reliable);

    const auto ros_writer = dmw::impl::to_writer_qos(
        dmw::Qos{}, dmw::RuntimeMode::ROS2, eprosima::fastdds::dds::DATAWRITER_QOS_DEFAULT);
    assert(ros_writer);
    assert(ros_writer.value().history().kind == eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS);
    assert(ros_writer.value().history().depth == 10);
    assert(
        ros_writer.value().reliability().kind == eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS);
    assert(ros_writer.value().durability().kind == eprosima::fastdds::dds::VOLATILE_DURABILITY_QOS);
    assert(
        ros_writer.value().endpoint().history_memory_policy ==
        eprosima::fastrtps::rtps::PREALLOCATED_WITH_REALLOC_MEMORY_MODE);
    assert(ros_writer.value().publish_mode().kind == eprosima::fastrtps::SYNCHRONOUS_PUBLISH_MODE);
    assert(
        ros_writer.value().data_sharing().kind() == eprosima::fastdds::dds::DataSharingKind::OFF);
    assert(ros_writer.value().reliability().max_blocking_time.seconds == 0);
    assert(ros_writer.value().reliability().max_blocking_time.nanosec == 100000000U);
    const auto ros_reader = dmw::impl::to_reader_qos(
        dmw::Qos{}, dmw::RuntimeMode::ROS2, eprosima::fastdds::dds::DATAREADER_QOS_DEFAULT);
    assert(ros_reader);
    assert(
        ros_reader.value().endpoint().history_memory_policy ==
        eprosima::fastrtps::rtps::PREALLOCATED_WITH_REALLOC_MEMORY_MODE);
    assert(
        ros_reader.value().data_sharing().kind() == eprosima::fastdds::dds::DataSharingKind::OFF);

    auto captured_writer_baseline = eprosima::fastdds::dds::DATAWRITER_QOS_DEFAULT;
    captured_writer_baseline.reliability().kind =
        eprosima::fastdds::dds::BEST_EFFORT_RELIABILITY_QOS;
    const auto baseline_writer = dmw::impl::to_writer_qos(
        dmw::Qos::system_default(), dmw::RuntimeMode::DDS, captured_writer_baseline);
    assert(baseline_writer);
    assert(
        baseline_writer.value().reliability().kind ==
        eprosima::fastdds::dds::BEST_EFFORT_RELIABILITY_QOS);

    const auto sensor_data = dmw::Qos::ros2_sensor_data();
    assert(sensor_data.history().kind == dmw::HistoryKind::KeepLast);
    assert(sensor_data.history().depth == 5);
    assert(sensor_data.reliability() == dmw::ReliabilityKind::BestEffort);
    assert(sensor_data.durability() == dmw::DurabilityKind::Volatile);

    const auto parameters = dmw::Qos::ros2_parameters();
    assert(parameters.history().kind == dmw::HistoryKind::KeepLast);
    assert(parameters.history().depth == 1000);
    assert(parameters.reliability() == dmw::ReliabilityKind::Reliable);
    assert(parameters.durability() == dmw::DurabilityKind::Volatile);

    const auto parameter_events = dmw::Qos::ros2_parameter_events();
    assert(parameter_events.history().kind == dmw::HistoryKind::KeepLast);
    assert(parameter_events.history().depth == 1000);
    assert(parameter_events.reliability() == dmw::ReliabilityKind::Reliable);
    assert(parameter_events.durability() == dmw::DurabilityKind::Volatile);

    const auto action_status = dmw::Qos::ros2_action_status_default();
    assert(action_status.history().kind == dmw::HistoryKind::KeepLast);
    assert(action_status.history().depth == 1);
    assert(action_status.reliability() == dmw::ReliabilityKind::Reliable);
    assert(action_status.durability() == dmw::DurabilityKind::TransientLocal);

    auto reliable_publisher = dmw::Qos::ros2_default();
    auto best_effort_subscriber = dmw::Qos::ros2_sensor_data();
    for (auto* effective : {&reliable_publisher, &best_effort_subscriber}) {
        assert(effective->set_deadline(dmw::QosDuration::infinite()));
        assert(effective->set_liveliness(dmw::LivelinessKind::Automatic));
        assert(effective->set_liveliness_lease_duration(dmw::QosDuration::infinite()));
    }
    const auto compatible =
        dmw::check_qos_compatibility(reliable_publisher, best_effort_subscriber);
    assert(compatible.compatibility == dmw::QosCompatibility::Compatible);

    const auto incompatible =
        dmw::check_qos_compatibility(best_effort_subscriber, reliable_publisher);
    assert(incompatible.compatibility == dmw::QosCompatibility::Incompatible);

    const auto uncertain = dmw::check_qos_compatibility(dmw::Qos{}, reliable_publisher);
    assert(uncertain.compatibility == dmw::QosCompatibility::Warning);

    auto requested = reliable_publisher;
    assert(requested.set_deadline(deadline.value()));
    auto checked = dmw::check_qos_compatibility(reliable_publisher, requested);
    assert(checked.compatibility == dmw::QosCompatibility::Incompatible);
    assert(reliable_publisher.set_deadline(deadline.value()));
    checked = dmw::check_qos_compatibility(reliable_publisher, requested);
    assert(checked.compatibility == dmw::QosCompatibility::Compatible);
    assert(requested.set_liveliness_lease_duration(deadline.value()));
    checked = dmw::check_qos_compatibility(reliable_publisher, requested);
    assert(checked.compatibility == dmw::QosCompatibility::Incompatible);
    assert(reliable_publisher.set_liveliness_lease_duration(deadline.value()));
    assert(requested.set_liveliness(dmw::LivelinessKind::ManualByTopic));
    checked = dmw::check_qos_compatibility(reliable_publisher, requested);
    assert(checked.compatibility == dmw::QosCompatibility::Incompatible);
    assert(reliable_publisher.set_liveliness(dmw::LivelinessKind::ManualByTopic));
    checked = dmw::check_qos_compatibility(reliable_publisher, requested);
    assert(checked.compatibility == dmw::QosCompatibility::Compatible);
    assert(!requested.set_liveliness(static_cast<dmw::LivelinessKind>(99)));
    assert(!requested.set_reliability(dmw::ReliabilityKind::Unknown));
    assert(!requested.set_deadline(dmw::impl::QosAccess::unknown_duration()));
    assert(!dmw::impl::to_reader_qos(
        {}, static_cast<dmw::RuntimeMode>(99), eprosima::fastdds::dds::DATAREADER_QOS_DEFAULT));

    auto limited = ros_writer.value();
    dmw::NativeResourceLimits limits;
    assert(dmw::impl::apply_history_count_limits(limited, limits, false));
    assert(limited.resource_limits().max_instances == 1);
    assert(limited.resource_limits().max_samples == 10);
    assert(limited.resource_limits().max_samples_per_instance == 10);
    assert(limited.resource_limits().allocated_samples == 10);
    assert(limited.resource_limits().extra_samples == 1);
    limits.max_samples = 9;
    assert(!dmw::impl::apply_history_count_limits(limited, limits, false));
    limits = {};
    limits.max_blocking_time = std::chrono::milliseconds(17);
    assert(dmw::impl::apply_history_count_limits(limited, limits, true));
    assert(limited.resource_limits().max_instances == 409);
    assert(limited.resource_limits().max_samples == 4090);
    assert(limited.reliability().max_blocking_time.nanosec == 17000000);

    const auto previous_history = qos.history();
    assert(!qos.set_history({dmw::HistoryKind::Unknown, 0}));
    assert(
        qos.history().kind == previous_history.kind &&
        qos.history().depth == previous_history.depth);
    assert(!qos.set_history({dmw::HistoryKind::KeepAll, 3}));
    assert(!qos.set_durability(static_cast<dmw::DurabilityKind>(99)));

    auto observed_native = eprosima::fastdds::dds::DATAREADER_QOS_DEFAULT;
    observed_native.liveliness().kind =
        eprosima::fastdds::dds::MANUAL_BY_PARTICIPANT_LIVELINESS_QOS;
    observed_native.deadline().period.seconds = -1;
    observed_native.deadline().period.nanosec = 0;
    auto observed = dmw::impl::from_neutral_qos(observed_native);
    assert(observed && observed.value().liveliness() == dmw::LivelinessKind::Unknown);
    assert(observed.value().deadline().kind() == dmw::QosDuration::Kind::Unknown);
    assert(!dmw::impl::to_reader_qos(observed.value(), dmw::RuntimeMode::DDS, observed_native));
    assert(
        dmw::check_qos_compatibility(observed.value(), observed.value()).compatibility ==
        dmw::QosCompatibility::Warning);

    const auto blocking = dmw::QosDuration::finite(std::chrono::milliseconds(17));
    assert(qos.set_max_blocking_time(blocking.value()));
    auto configured = dmw::impl::to_writer_qos(
        qos, dmw::RuntimeMode::ROS2, eprosima::fastdds::dds::DATAWRITER_QOS_DEFAULT);
    assert(configured && configured.value().reliability().max_blocking_time.nanosec == 17000000);
    limits = {};
    assert(dmw::impl::apply_history_count_limits(
        configured.value(), limits, false, qos.max_blocking_time()));
    assert(configured.value().reliability().max_blocking_time.nanosec == 17000000);
    limits.max_blocking_time = std::chrono::milliseconds(16);
    assert(!dmw::impl::apply_history_count_limits(
        configured.value(), limits, false, qos.max_blocking_time()));
    const auto finite_at_native_sentinel =
        dmw::QosDuration::finite(std::chrono::seconds(std::numeric_limits<std::int32_t>::max()));
    assert(finite_at_native_sentinel && !dmw::impl::to_duration(finite_at_native_sentinel.value()));

    return 0;
}
