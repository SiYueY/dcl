#include "dmw/client.hpp"
#include "dmw/context.hpp"
#include "dmw/event.hpp"
#include "dmw/guard_condition.hpp"
#include "dmw/node.hpp"
#include "dmw/owned_payload.hpp"
#include "dmw/publisher.hpp"
#include "dmw/serialized_sample.hpp"
#include "dmw/server.hpp"
#include "dmw/subscriber.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/wait_set.hpp"

int main() {
    [[maybe_unused]] auto context_create = &dmw::Context::create;
    [[maybe_unused]] auto context_shutdown = &dmw::Context::shutdown;
    [[maybe_unused]] auto context_node = &dmw::Context::create_node;
    [[maybe_unused]] auto context_wait_set = &dmw::Context::create_wait_set;
    [[maybe_unused]] auto context_guard = &dmw::Context::create_guard_condition;

    [[maybe_unused]] auto node_publisher = &dmw::Node::create_publisher;
    [[maybe_unused]] auto node_subscriber = &dmw::Node::create_subscriber;
    [[maybe_unused]] auto node_client = &dmw::Node::create_client;
    [[maybe_unused]] auto node_server = &dmw::Node::create_server;

    [[maybe_unused]] auto write = &dmw::Publisher::write;
    [[maybe_unused]] auto publisher_event = &dmw::Publisher::create_event;
    [[maybe_unused]] auto read = &dmw::Subscriber::read;
    [[maybe_unused]] auto subscriber_event = &dmw::Subscriber::create_event;
    [[maybe_unused]] auto request = &dmw::Client::write_request;
    [[maybe_unused]] auto response = &dmw::Client::read_response;
    [[maybe_unused]] auto availability = &dmw::Client::service_is_available;
    [[maybe_unused]] auto wait_for_service =
        static_cast<dmw::Result<bool> (dmw::Client::*)(dmw::WaitTimeout) const>(
            &dmw::Client::wait_for_service);
    [[maybe_unused]] auto wait_for_service_token =
        static_cast<dmw::Result<bool> (dmw::Client::*)(dmw::WaitTimeout,
            const dmw::AvailabilityWaitToken&) const>(&dmw::Client::wait_for_service);
    [[maybe_unused]] auto interrupt = &dmw::Client::interrupt_waits;
    [[maybe_unused]] auto prepare = &dmw::Client::prepare_availability_wait;
    [[maybe_unused]] auto discard = &dmw::Server::discard_request;
    [[maybe_unused]] auto interest = &dmw::WaitSet::set_interest;
    [[maybe_unused]] auto server_take = &dmw::Server::read_request;
    [[maybe_unused]] auto server_response = &dmw::Server::write_response;

    [[maybe_unused]] auto guard_trigger = &dmw::GuardCondition::trigger;
    [[maybe_unused]] auto event_take = &dmw::Event::take;
    [[maybe_unused]] auto wait_subscriber =
        static_cast<dmw::Result<dmw::WaitableRegistration> (dmw::WaitSet::*)(dmw::Subscriber&)>(
            &dmw::WaitSet::add);
    [[maybe_unused]] auto wait_client =
        static_cast<dmw::Result<dmw::WaitableRegistration> (dmw::WaitSet::*)(dmw::Client&)>(
            &dmw::WaitSet::add);
    [[maybe_unused]] auto wait_server =
        static_cast<dmw::Result<dmw::WaitableRegistration> (dmw::WaitSet::*)(dmw::Server&)>(
            &dmw::WaitSet::add);
    [[maybe_unused]] auto wait_event =
        static_cast<dmw::Result<dmw::WaitableRegistration> (dmw::WaitSet::*)(dmw::Event&)>(
            &dmw::WaitSet::add);
    [[maybe_unused]] auto wait_guard =
        static_cast<dmw::Result<dmw::WaitableRegistration> (dmw::WaitSet::*)(dmw::GuardCondition&)>(
            &dmw::WaitSet::add);
    [[maybe_unused]] auto wait_remove = &dmw::WaitSet::remove;
    [[maybe_unused]] auto wait = &dmw::WaitSet::wait;

    [[maybe_unused]] auto ctx_ser = &dmw::Context::serialize_message;
    [[maybe_unused]] auto ctx_deser_1 =
        static_cast<dmw::Result<void> (dmw::Context::*)(
            const dmw::MessageType&, const dmw::SerializedSample&, void*)>(
            &dmw::Context::deserialize_message);
    [[maybe_unused]] auto ctx_deser_2 =
        static_cast<dmw::Result<void> (dmw::Context::*)(
            const dmw::MessageType&, const dmw::TopicIdentity&, dmw::ByteView, std::string_view,
            void*)>(&dmw::Context::deserialize_message);
    [[maybe_unused]] auto ctx_payload = &dmw::Context::make_owned_payload;
    return 0;
}
