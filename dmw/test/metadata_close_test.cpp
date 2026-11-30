#include <cassert>
#include <memory>

#include "impl/context.hpp"
#include "impl/native_deployment.hpp"

int main() {
    using ReturnCode = eprosima::fastrtps::types::ReturnCode_t;
    auto reservation = dmw::impl::ProcessLifetime::instance().reserve_root();
    assert(reservation);
    auto outcome = reservation.outcome();
    auto configuration = dmw::impl::prepare_deployment({}, {}, dmw::RuntimeMode::ROS2);
    assert(configuration);
    auto* factory = eprosima::fastdds::dds::DomainParticipantFactory::get_instance();
    auto* participant = factory->create_participant(147, configuration.value().qos);
    assert(participant);
    auto cleanup = [factory](auto* value) noexcept {
        assert(value->delete_contained_entities() == ReturnCode::RETCODE_OK);
        assert(factory->delete_participant(value) == ReturnCode::RETCODE_OK);
    };
    std::unique_ptr<eprosima::fastdds::dds::DomainParticipant, decltype(cleanup)> native_owner(
        participant, cleanup);
    auto* publisher = participant->create_publisher(eprosima::fastdds::dds::PUBLISHER_QOS_DEFAULT);
    auto* subscriber =
        participant->create_subscriber(eprosima::fastdds::dds::SUBSCRIBER_QOS_DEFAULT);
    assert(publisher && subscriber);
    eprosima::fastdds::dds::DataWriterQos writer_qos;
    eprosima::fastdds::dds::DataReaderQos reader_qos;
    assert(publisher->get_default_datawriter_qos(writer_qos) == ReturnCode::RETCODE_OK);
    assert(subscriber->get_default_datareader_qos(reader_qos) == ReturnCode::RETCODE_OK);

    auto backing = std::unique_ptr<dmw::impl::Context, decltype(&dmw::impl::Context::destroy)>(
        new dmw::impl::Context(
            factory, participant, publisher, subscriber, 147, dmw::RuntimeMode::ROS2,
            std::move(writer_qos), std::move(reader_qos),
            std::make_shared<dmw::impl::DiscoveryGraph>(), outcome,
            std::move(configuration.value().effective)),
        &dmw::impl::Context::destroy);
    backing->adopt_root_reservation(std::move(reservation));
    native_owner.release();
    std::shared_ptr<dmw::impl::Context> context(std::move(backing));
    assert(context->install_graph_metadata_transport());
    auto transport = context->graph_metadata();
    assert(transport);

    // A callback or observer can hold the wrapper beyond the root's close.
    // Resetting the root's shared_ptr alone cannot be a native teardown barrier.
    context->shutdown();
    context->finalize_native();
    assert(outcome->snapshot().state == dmw::ShutdownState::Destroyed);
    context.reset();

    transport->close();
    transport->publish_local_snapshot();
    transport->ingest_pending();
    transport->ingest_from_listener();
    transport.reset();
    assert(outcome->snapshot().state == dmw::ShutdownState::Destroyed);
}
