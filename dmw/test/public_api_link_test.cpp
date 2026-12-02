#include "dmw/client.hpp"
#include "dmw/context.hpp"
#include "dmw/dynamic_value.hpp"
#include "dmw/event.hpp"
#include "dmw/extension_diagnostics.hpp"
#include "dmw/extension_resource_policy.hpp"
#include "dmw/generic_conversion.hpp"
#include "dmw/generic_instance_key.hpp"
#include "dmw/generic_publisher.hpp"
#include "dmw/generic_subscriber.hpp"
#include "dmw/guard_condition.hpp"
#include "dmw/node.hpp"
#include "dmw/owned_payload.hpp"
#include "dmw/publisher.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/serialized_sample.hpp"
#include "dmw/server.hpp"
#include "dmw/subscriber.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/type_archive.hpp"
#include "dmw/type_schema.hpp"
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

    // S2-11 generic runtime & introspection symbols
    [[maybe_unused]] auto ctx_prepare_res = &dmw::Context::prepare_type_resolution;
    [[maybe_unused]] auto ctx_resolve_rt_1 =
        static_cast<dmw::Result<dmw::RuntimeType> (dmw::Context::*)(
            const dmw::TypeIdentity&, dmw::WaitTimeout)>(&dmw::Context::resolve_runtime_type);
    [[maybe_unused]] auto ctx_resolve_rt_2 =
        static_cast<dmw::Result<dmw::RuntimeType> (dmw::Context::*)(
            const dmw::TypeIdentity&, dmw::WaitTimeout, const dmw::TypeResolutionToken&)>(
            &dmw::Context::resolve_runtime_type);
    [[maybe_unused]] auto ctx_resolve_topic_1 =
        static_cast<dmw::Result<dmw::RuntimeType> (dmw::Context::*)(
            std::string_view, dmw::WaitTimeout)>(&dmw::Context::resolve_topic_type);
    [[maybe_unused]] auto ctx_resolve_topic_2 =
        static_cast<dmw::Result<dmw::RuntimeType> (dmw::Context::*)(
            std::string_view, dmw::WaitTimeout, const dmw::TypeResolutionToken&)>(
            &dmw::Context::resolve_topic_type);
    [[maybe_unused]] auto ctx_int_one = &dmw::Context::interrupt_type_resolution;
    [[maybe_unused]] auto ctx_int_all = &dmw::Context::interrupt_type_resolutions;
    [[maybe_unused]] auto ctx_import_archive = &dmw::Context::import_type_archive;
    [[maybe_unused]] auto rt_export_archive = &dmw::RuntimeType::export_archive;
    [[maybe_unused]] auto fn_enc_archive = &dmw::encode_type_archive;
    [[maybe_unused]] auto fn_dec_archive = &dmw::decode_type_archive;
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
    [[maybe_unused]] auto ctx_metric_targets = &dmw::Context::metric_targets;
    [[maybe_unused]] auto ctx_query_stats = &dmw::Context::query_statistics;
    [[maybe_unused]] auto ctx_ext_diag = &dmw::Context::extension_diagnostics;

    // S2-13 observability value symbols
    [[maybe_unused]] auto loc_create = &dmw::LocatorKey::create;
    [[maybe_unused]] auto tgt_part = &dmw::MetricTarget::participant;
    [[maybe_unused]] auto tgt_w = &dmw::MetricTarget::writer;
    [[maybe_unused]] auto tgt_r = &dmw::MetricTarget::reader;
    [[maybe_unused]] auto tgt_ep = &dmw::MetricTarget::endpoint_pair;
    [[maybe_unused]] auto tgt_pl = &dmw::MetricTarget::participant_locator;
    [[maybe_unused]] auto tgt_dp = &dmw::MetricTarget::discovery_pair;
    [[maybe_unused]] auto mv_f64 = &dmw::MetricValue::as_float64;
    [[maybe_unused]] auto mv_u64 = &dmw::MetricValue::as_uint64;

    [[maybe_unused]] auto node_gpub = &dmw::Node::create_generic_publisher;
    [[maybe_unused]] auto node_gsub = &dmw::Node::create_generic_subscriber;
    [[maybe_unused]] auto wait_gsub =
        static_cast<dmw::Result<dmw::WaitableRegistration> (dmw::WaitSet::*)(
            dmw::GenericSubscriber&)>(&dmw::WaitSet::add);

    [[maybe_unused]] auto gpub_write = &dmw::GenericPublisher::write;
    [[maybe_unused]] auto gsub_read = &dmw::GenericSubscriber::read;
    [[maybe_unused]] auto fn_decode = &dmw::decode;
    [[maybe_unused]] auto fn_encode = &dmw::encode;
    [[maybe_unused]] auto fn_make_data = &dmw::make_data_sample;
    [[maybe_unused]] auto fn_key_1 =
        static_cast<dmw::Result<dmw::GenericInstanceKey> (*)(
            const dmw::RuntimeType&, const dmw::SerializedSample&)>(&dmw::extract_instance_key);
    [[maybe_unused]] auto fn_key_2 =
        static_cast<dmw::Result<dmw::GenericInstanceKey> (*)(
            const dmw::RuntimeType&, const dmw::DynamicValue&)>(&dmw::extract_instance_key);
    return 0;
}
