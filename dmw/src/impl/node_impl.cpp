#include "impl/node_impl.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/rtps/common/InstanceHandle.h>

#include "dmw/error.hpp"
#include "impl/action_impl.hpp"
#include "impl/generic_publisher_impl.hpp"
#include "impl/generic_subscriber_impl.hpp"
#include "impl/graph_names.hpp"
#include "impl/publisher_impl.hpp"
#include "impl/subscriber_impl.hpp"
#include "impl/qos.hpp"
#include "impl/process_lifetime.hpp"
#include "impl/native_endpoint_cleanup.hpp"
#include "impl/native_endpoint_creation.hpp"
#include "impl/native_profile.hpp"
#include "impl/name.hpp"
#include "impl/remap.hpp"
#include "impl/client_impl.hpp"
#include "impl/server_impl.hpp"
#include "impl/response.hpp"
#include "impl/time_jump_event_impl.hpp"

namespace dmw {

namespace {

void delete_writer_noexcept(
    impl::Context& context, eprosima::fastdds::dds::DataWriter* writer) noexcept {
    (void)impl::release_writer(context, writer, [] {});
}

void delete_reader_noexcept(
    impl::Context& context, eprosima::fastdds::dds::DataReader* reader) noexcept {
    (void)impl::release_reader(context, reader, [] {});
}

template <typename Listener>
void delete_writer_listener_noexcept(
    impl::Context& context, eprosima::fastdds::dds::DataWriter* writer,
    std::unique_ptr<Listener>& listener) noexcept {
    if (!impl::release_writer(context, writer, [&listener] {
            if (listener) listener->close_and_drain();
        })) {
        impl::ProcessLifetime::instance().retain_writer_listener(std::move(listener));
    }
}

template <typename Listener>
void delete_reader_listener_noexcept(
    impl::Context& context, eprosima::fastdds::dds::DataReader* reader,
    std::unique_ptr<Listener>& listener) noexcept {
    if (!impl::release_reader(context, reader, [&listener] {
            if (listener) listener->close_and_drain();
        })) {
        impl::ProcessLifetime::instance().retain_reader_listener(std::move(listener));
    }
}

std::string dds_topic_name(const impl::Context& context, const std::string& logical_name) {
    const std::string path = logical_name.substr(1);
    if (context.runtime_mode() == RuntimeMode::ROS2) {
        return "rt/" + path;
    }
    return path;
}

std::string service_topic_name(
    const impl::Context& context, const std::string& logical_name, bool request) {
    const std::string path = logical_name.substr(1);
    if (context.runtime_mode() == RuntimeMode::ROS2) {
        return (request ? "rq/" : "rr/") + path + (request ? "Request" : "Reply");
    }
    return path + (request ? "_Request" : "_Reply");
}

}  // namespace

#define impl_ this

Node::Impl::Impl(
    std::shared_ptr<impl::Context> context, std::string name, std::string node_namespace,
    std::vector<RemapRule> remaps, std::vector<ParameterOverride> parameter_overrides,
    bool allow_undeclared_parameters)
: context_(std::move(context)),
  name_(std::move(name)),
  node_namespace_(std::move(node_namespace)),
  fully_qualified_name_(node_namespace_ == "/" ? "/" + name_ : node_namespace_ + "/" + name_),
  remaps_(std::move(remaps)),
  ros_clock_(std::make_shared<impl::ClockState>(
      context_, ClockType::Ros, context_->runtime_mode() == RuntimeMode::ROS2)),
  parameters_(std::make_unique<impl::ParameterStoreState>(
      allow_undeclared_parameters,
      impl::select_parameter_overrides(parameter_overrides, fully_qualified_name_),
      context_->runtime_mode() == RuntimeMode::ROS2, ros_clock_)),
  node_id_(context_->discovery_graph()->add_local_node(name_, node_namespace_)) {}

Node::Impl::~Impl() noexcept {
    if (ros_clock_) ros_clock_->close_node_clock();
    context_->discovery_graph()->release_local_node(node_id_);
}

Result<void> Node::Impl::initialize_ros_clock() {
    return ros_clock_->initialize_realtime_monitor();
}

Result<void> Node::Impl::initialize_builtin_parameters() {
    return parameters_->initialize_builtin_use_sim_time();
}

Result<std::unique_ptr<Clock>> Node::Impl::ros_clock() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<Clock>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto clock_impl = std::make_unique<Clock::Impl>(ros_clock_);
    return context_->publish_created(
        operation, std::unique_ptr<Clock>(new Clock(std::move(clock_impl))));
}

Result<std::pair<std::uint64_t, std::uint64_t>> Node::Impl::prepare_ros_time_update() const {
    return ros_clock_->prepare_ros_time_update();
}

Result<void> Node::Impl::update_ros_time(
    std::uint64_t clock_identity, std::uint64_t generation, TimePoint time) {
    return ros_clock_->update_ros_time(clock_identity, generation, time);
}

Result<std::unique_ptr<TimeJumpEvent>> Node::Impl::create_time_jump_event() {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<TimeJumpEvent>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto wait_state = std::make_shared<GuardConditionState>(context_);
    auto registration = ros_clock_->register_jump_event(wait_state);
    if (!registration) {
        return Result<std::unique_ptr<TimeJumpEvent>>::failure(std::move(registration.error()));
    }
    auto event_impl = std::make_unique<TimeJumpEvent::Impl>(
        ros_clock_, std::move(wait_state), registration.value().id,
        registration.value().initial_revision);
    return context_->publish_created(
        operation, std::unique_ptr<TimeJumpEvent>(new TimeJumpEvent(std::move(event_impl))));
}

Result<Parameter> Node::Impl::declare_parameter(
    const Parameter& parameter, const ParameterDescriptor& descriptor, bool ignore_override,
    ParameterChangeSet& change_set) {
    auto valid_name = impl::validate_parameter_name(parameter.name);
    if (!valid_name) return Result<Parameter>::failure(std::move(valid_name.error()));
    auto valid_descriptor =
        impl::ParameterStoreState::validate_descriptor(descriptor, parameter.value);
    if (!valid_descriptor) {
        return Result<Parameter>::failure(std::move(valid_descriptor.error()));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<Parameter>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return parameters_->declare(parameter, descriptor, ignore_override, change_set);
}

Result<void> Node::Impl::undeclare_parameter(
    const std::string& name, ParameterChangeSet& change_set) {
    auto valid_name = impl::validate_parameter_name(name);
    if (!valid_name) return valid_name;
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return parameters_->undeclare(name, change_set);
}

Result<Parameter> Node::Impl::get_parameter(const std::string& name) const {
    auto valid_name = impl::validate_parameter_name(name);
    if (!valid_name) return Result<Parameter>::failure(std::move(valid_name.error()));
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<Parameter>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return parameters_->get(name);
}

Result<std::vector<Parameter>> Node::Impl::get_parameters(
    const std::vector<std::string>& names) const {
    for (const auto& name : names) {
        auto valid_name = impl::validate_parameter_name(name);
        if (!valid_name) {
            return Result<std::vector<Parameter>>::failure(std::move(valid_name.error()));
        }
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::vector<Parameter>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return parameters_->get_many(names);
}

Result<ParameterDescriptor> Node::Impl::describe_parameter(const std::string& name) const {
    auto valid_name = impl::validate_parameter_name(name);
    if (!valid_name) {
        return Result<ParameterDescriptor>::failure(std::move(valid_name.error()));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<ParameterDescriptor>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return parameters_->describe(name);
}

Result<std::vector<ParameterDescriptor>> Node::Impl::describe_parameters(
    const std::vector<std::string>& names) const {
    for (const auto& name : names) {
        auto valid_name = impl::validate_parameter_name(name);
        if (!valid_name) {
            return Result<std::vector<ParameterDescriptor>>::failure(std::move(valid_name.error()));
        }
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::vector<ParameterDescriptor>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return parameters_->describe_many(names);
}

Result<std::vector<ParameterQueryItem>> Node::Impl::query_parameters(
    const std::vector<std::string>& names) const {
    for (const auto& name : names) {
        auto valid_name = impl::validate_parameter_name(name);
        if (!valid_name) {
            return Result<std::vector<ParameterQueryItem>>::failure(std::move(valid_name.error()));
        }
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::vector<ParameterQueryItem>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return parameters_->query_many(names);
}

Result<ParameterListResult> Node::Impl::list_parameters(
    const std::vector<std::string>& prefixes, std::uint64_t depth) const {
    for (const auto& prefix : prefixes) {
        if (prefix.empty()) continue;
        auto valid_name = impl::validate_parameter_name(prefix);
        if (!valid_name) {
            return Result<ParameterListResult>::failure(std::move(valid_name.error()));
        }
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<ParameterListResult>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return parameters_->list(prefixes, depth);
}

Result<void> Node::Impl::validate_parameters(const std::vector<Parameter>& parameters) const {
    auto shape = parameters_->validate_name_and_duplicates(parameters);
    if (!shape) return shape;
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return parameters_->validate(parameters);
}

Result<ParameterChangeSet> Node::Impl::set_parameters_atomically(
    const std::vector<Parameter>& parameters) {
    auto shape = parameters_->validate_name_and_duplicates(parameters);
    if (!shape) {
        return Result<ParameterChangeSet>::failure(std::move(shape.error()));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<ParameterChangeSet>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return parameters_->set_atomically(parameters);
}

namespace {

/// Bind one freshly created local DDS endpoint to its owning Node.
impl::LocalEndpointRegistration bind_endpoint_metadata(
    const std::shared_ptr<impl::Context>& context, const eprosima::fastrtps::rtps::GUID_t& guid,
    impl::EndpointKind kind, const std::string& dds_topic, const MessageType& type,
    const Qos& qos, std::uint64_t node_id) {
    return impl::register_local_endpoint(
        context->discovery_graph(), guid, kind, dds_topic, std::string(type.type_name()), qos,
        node_id, type.identity());
}

}  // namespace

Result<std::unique_ptr<Publisher>> Node::Impl::create_publisher(
    const MessageType& type, std::string_view topic_name, const Qos& qos) {
    auto logical_name = impl::resolve_remapped_name(
        impl_->name_, impl_->node_namespace_, impl_->remaps_, topic_name);
    if (!logical_name) {
        return Result<std::unique_ptr<Publisher>>::failure(std::move(logical_name.error()));
    }
    auto writer_qos = impl_->context_->writer_qos(type, qos);
    if (!writer_qos)
        return Result<std::unique_ptr<Publisher>>::failure(std::move(writer_qos.error()));
    const auto operation = impl_->context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<Publisher>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto entities = impl_->context_->reserve_entities(impl::EntityKind::Endpoint, 1);
    if (!entities) return Result<std::unique_ptr<Publisher>>::failure(std::move(entities.error()));

    const auto dds_name = dds_topic_name(*impl_->context_, logical_name.value());
    auto topic = impl_->context_->acquire_topic(type, dds_name, qos);
    if (!topic) {
        return Result<std::unique_ptr<Publisher>>::failure(std::move(topic.error()));
    }
    auto writer_pool =
        impl::prepare_payload_pool(*impl_->context_, writer_qos.value().resource_limits());
    auto* writer = impl::create_native_endpoint(*impl_->context_, [&] {
        return impl::create_native_writer(
            *impl_->context_, topic.value().get(), writer_qos.value(), writer_pool);
    });
    if (writer == nullptr) {
        return Result<std::unique_ptr<Publisher>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to create a DataWriter"));
    }
    std::unique_ptr<Publisher::Impl> publisher_impl;
    try {
        auto metadata = bind_endpoint_metadata(
            impl_->context_, eprosima::fastrtps::rtps::iHandle2GUID(writer->get_instance_handle()),
            impl::EndpointKind::Writer, dds_name, type, qos, impl_->node_id_);
        publisher_impl = std::unique_ptr<Publisher::Impl>(new Publisher::Impl(
            impl_->context_, writer, std::move(logical_name.value()), type,
            std::move(topic.value()), std::move(metadata)));
    } catch (...) {
        delete_writer_noexcept(*impl_->context_, writer);
        throw;
    }
    publisher_impl->adopt_entity_reservation(std::move(entities.value()));
    publisher_impl->retain_node_entities(impl_->entities_);
    return impl_->context_->publish_created(
        operation, std::unique_ptr<Publisher>(new Publisher(std::move(publisher_impl))));
}

Result<std::unique_ptr<Subscriber>> Node::Impl::create_subscriber(
    const MessageType& type, std::string_view topic_name, const Qos& qos) {
    if (!dmw::fastdds::MessageTypeAdapter::receive_commit(type))
        return Result<std::unique_ptr<Subscriber>>::failure(
            Error(ErrorCode::Unsupported, "Typed receive requires a safe provider commit"));
    auto logical_name = impl::resolve_remapped_name(
        impl_->name_, impl_->node_namespace_, impl_->remaps_, topic_name);
    if (!logical_name) {
        return Result<std::unique_ptr<Subscriber>>::failure(std::move(logical_name.error()));
    }
    auto reader_qos = impl_->context_->reader_qos(type, qos);
    if (!reader_qos)
        return Result<std::unique_ptr<Subscriber>>::failure(std::move(reader_qos.error()));
    const auto operation = impl_->context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<Subscriber>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto entities = impl_->context_->reserve_entities(impl::EntityKind::Endpoint, 1);
    if (!entities) return Result<std::unique_ptr<Subscriber>>::failure(std::move(entities.error()));

    const auto dds_name = dds_topic_name(*impl_->context_, logical_name.value());
    auto topic = impl_->context_->acquire_topic(type, dds_name, qos);
    if (!topic) {
        return Result<std::unique_ptr<Subscriber>>::failure(std::move(topic.error()));
    }
    auto reader_pool =
        impl::prepare_payload_pool(*impl_->context_, reader_qos.value().resource_limits());
    auto* reader = impl::create_native_endpoint(*impl_->context_, [&] {
        return impl::create_native_reader(
            *impl_->context_, topic.value().get(), reader_qos.value(), reader_pool);
    });
    if (reader == nullptr) {
        return Result<std::unique_ptr<Subscriber>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to create a DataReader"));
    }
    std::unique_ptr<Subscriber::Impl> subscriber_impl;
    try {
        auto metadata = bind_endpoint_metadata(
            impl_->context_, eprosima::fastrtps::rtps::iHandle2GUID(reader->get_instance_handle()),
            impl::EndpointKind::Reader, dds_name, type, qos, impl_->node_id_);
        subscriber_impl = std::unique_ptr<Subscriber::Impl>(new Subscriber::Impl(
            impl_->context_, reader, std::move(logical_name.value()), type,
            std::move(topic.value()), std::move(metadata)));
    } catch (...) {
        delete_reader_noexcept(*impl_->context_, reader);
        throw;
    }
    subscriber_impl->adopt_entity_reservation(std::move(entities.value()));
    subscriber_impl->retain_node_entities(impl_->entities_);
    return impl_->context_->publish_created(
        operation, std::unique_ptr<Subscriber>(new Subscriber(std::move(subscriber_impl))));
}

Result<std::unique_ptr<GenericPublisher>> Node::Impl::create_generic_publisher(
    const RuntimeType& type, std::string_view topic_name, const Qos& qos) {
    auto logical_name = impl::resolve_remapped_name(
        impl_->name_, impl_->node_namespace_, impl_->remaps_, topic_name);
    if (!logical_name) {
        return Result<std::unique_ptr<GenericPublisher>>::failure(std::move(logical_name.error()));
    }
    auto writer_qos = impl_->context_->generic_writer_qos(type, qos);
    if (!writer_qos) {
        return Result<std::unique_ptr<GenericPublisher>>::failure(std::move(writer_qos.error()));
    }
    const auto operation = impl_->context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<GenericPublisher>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto entities = impl_->context_->reserve_entities(impl::EntityKind::Endpoint, 1);
    if (!entities) {
        return Result<std::unique_ptr<GenericPublisher>>::failure(std::move(entities.error()));
    }

    const auto dds_name = dds_topic_name(*impl_->context_, logical_name.value());
    auto topic = impl_->context_->acquire_generic_topic(type, dds_name, qos);
    if (!topic) {
        return Result<std::unique_ptr<GenericPublisher>>::failure(std::move(topic.error()));
    }
    auto writer_pool =
        impl::prepare_payload_pool(*impl_->context_, writer_qos.value().resource_limits());
    auto* writer = impl::create_native_endpoint(*impl_->context_, [&] {
        return impl::create_native_writer(
            *impl_->context_, topic.value().get(), writer_qos.value(), writer_pool);
    });
    if (writer == nullptr) {
        return Result<std::unique_ptr<GenericPublisher>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to create a generic DataWriter"));
    }
    TopicIdentity topic_id{logical_name.value(), std::string(type.identity().wire_type_name())};
    std::unique_ptr<GenericPublisher::Impl> publisher_impl;
    try {
        auto metadata = impl::register_local_endpoint(
            impl_->context_->discovery_graph(),
            eprosima::fastrtps::rtps::iHandle2GUID(writer->get_instance_handle()),
            impl::EndpointKind::Writer, dds_name, std::string(type.identity().wire_type_name()),
            qos, impl_->node_id_, type.identity());
        publisher_impl = std::unique_ptr<GenericPublisher::Impl>(new GenericPublisher::Impl(
            impl_->context_, writer, std::move(topic_id), type, std::move(topic.value()),
            std::move(metadata)));
    } catch (...) {
        delete_writer_noexcept(*impl_->context_, writer);
        throw;
    }
    publisher_impl->adopt_entity_reservation(std::move(entities.value()));
    publisher_impl->retain_node_entities(impl_->entities_);
    return impl_->context_->publish_created(
        operation,
        std::unique_ptr<GenericPublisher>(new GenericPublisher(std::move(publisher_impl))));
}

Result<std::unique_ptr<GenericSubscriber>> Node::Impl::create_generic_subscriber(
    const RuntimeType& type, std::string_view topic_name, const Qos& qos) {
    auto logical_name = impl::resolve_remapped_name(
        impl_->name_, impl_->node_namespace_, impl_->remaps_, topic_name);
    if (!logical_name) {
        return Result<std::unique_ptr<GenericSubscriber>>::failure(std::move(logical_name.error()));
    }
    auto reader_qos = impl_->context_->generic_reader_qos(type, qos);
    if (!reader_qos) {
        return Result<std::unique_ptr<GenericSubscriber>>::failure(std::move(reader_qos.error()));
    }
    const auto operation = impl_->context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<GenericSubscriber>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto entities = impl_->context_->reserve_entities(impl::EntityKind::Endpoint, 1);
    if (!entities) {
        return Result<std::unique_ptr<GenericSubscriber>>::failure(std::move(entities.error()));
    }

    const auto dds_name = dds_topic_name(*impl_->context_, logical_name.value());
    auto topic = impl_->context_->acquire_generic_topic(type, dds_name, qos);
    if (!topic) {
        return Result<std::unique_ptr<GenericSubscriber>>::failure(std::move(topic.error()));
    }
    auto reader_pool =
        impl::prepare_payload_pool(*impl_->context_, reader_qos.value().resource_limits());
    auto* reader = impl::create_native_endpoint(*impl_->context_, [&] {
        return impl::create_native_reader(
            *impl_->context_, topic.value().get(), reader_qos.value(), reader_pool);
    });
    if (reader == nullptr) {
        return Result<std::unique_ptr<GenericSubscriber>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to create a generic DataReader"));
    }
    TopicIdentity topic_id{logical_name.value(), std::string(type.identity().wire_type_name())};
    std::unique_ptr<GenericSubscriber::Impl> subscriber_impl;
    try {
        auto metadata = impl::register_local_endpoint(
            impl_->context_->discovery_graph(),
            eprosima::fastrtps::rtps::iHandle2GUID(reader->get_instance_handle()),
            impl::EndpointKind::Reader, dds_name, std::string(type.identity().wire_type_name()),
            qos, impl_->node_id_, type.identity());
        subscriber_impl = std::unique_ptr<GenericSubscriber::Impl>(new GenericSubscriber::Impl(
            impl_->context_, reader, std::move(topic_id), type, std::move(topic.value()),
            std::move(metadata)));
    } catch (...) {
        delete_reader_noexcept(*impl_->context_, reader);
        throw;
    }
    subscriber_impl->adopt_entity_reservation(std::move(entities.value()));
    subscriber_impl->retain_node_entities(impl_->entities_);
    return impl_->context_->publish_created(
        operation,
        std::unique_ptr<GenericSubscriber>(new GenericSubscriber(std::move(subscriber_impl))));
}

Result<std::unique_ptr<Client>> Node::Impl::create_client(
    const ServiceType& type, std::string_view service_name, const Qos& qos) {
    if (!dmw::fastdds::MessageTypeAdapter::receive_commit(type.response_type()))
        return Result<std::unique_ptr<Client>>::failure(
            Error(ErrorCode::Unsupported, "Typed receive requires a safe provider commit"));
    auto logical_name = impl::resolve_remapped_name(
        impl_->name_, impl_->node_namespace_, impl_->remaps_, service_name);
    if (!logical_name)
        return Result<std::unique_ptr<Client>>::failure(std::move(logical_name.error()));
    auto writer_qos = impl_->context_->writer_qos(type.request_type(), qos);
    if (!writer_qos) return Result<std::unique_ptr<Client>>::failure(std::move(writer_qos.error()));
    auto reader_qos = impl_->context_->reader_qos(type.response_type(), qos);
    if (!reader_qos) return Result<std::unique_ptr<Client>>::failure(std::move(reader_qos.error()));
    const auto operation = impl_->context_->try_acquire_operation();
    if (!operation)
        return Result<std::unique_ptr<Client>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    auto entities = impl_->context_->reserve_entities(impl::EntityKind::Endpoint, 2);
    if (!entities) return Result<std::unique_ptr<Client>>::failure(std::move(entities.error()));

    const auto request_topic_name =
        service_topic_name(*impl_->context_, logical_name.value(), true);
    const auto response_topic_name =
        service_topic_name(*impl_->context_, logical_name.value(), false);
    auto request_topic =
        impl_->context_->acquire_topic(type.request_type(), request_topic_name, qos);
    if (!request_topic)
        return Result<std::unique_ptr<Client>>::failure(std::move(request_topic.error()));
    auto response_topic =
        impl_->context_->acquire_topic(type.response_type(), response_topic_name, qos);
    if (!response_topic)
        return Result<std::unique_ptr<Client>>::failure(std::move(response_topic.error()));
    auto request_state = std::make_shared<impl::RequestState>(
        impl_->context_->discovery_graph(), request_topic_name,
        std::string(type.request_type().type_name()), response_topic_name,
        std::string(type.response_type().type_name()),
        impl_->context_->runtime_mode() == RuntimeMode::ROS2);
    auto request_listener =
        std::make_unique<impl::RequestWriterListener>(std::weak_ptr(request_state));
    auto response_listener =
        std::make_unique<impl::ResponseReaderListener>(std::weak_ptr(request_state));
    auto writer_pool =
        impl::prepare_payload_pool(*impl_->context_, writer_qos.value().resource_limits());
    auto reader_pool =
        impl::prepare_payload_pool(*impl_->context_, reader_qos.value().resource_limits());
    auto* writer = impl::create_native_endpoint(
        *impl_->context_,
        [&] {
            return impl::create_native_writer(
                *impl_->context_, request_topic.value().get(), writer_qos.value(), writer_pool,
                request_listener.get());
        },
        [&]() noexcept {
            impl::ProcessLifetime::instance().retain_writer_listener(std::move(request_listener));
        });
    if (writer == nullptr)
        return Result<std::unique_ptr<Client>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to create request writer"));
    auto* reader = impl::create_native_endpoint(
        *impl_->context_,
        [&] {
            return impl::create_native_reader(
                *impl_->context_, response_topic.value().get(), reader_qos.value(), reader_pool,
                response_listener.get());
        },
        [&]() noexcept {
            impl::ProcessLifetime::instance().retain_reader_listener(std::move(response_listener));
            impl::ProcessLifetime::instance().retain_writer_listener(std::move(request_listener));
        });
    if (reader == nullptr) {
        delete_writer_listener_noexcept(*impl_->context_, writer, request_listener);
        return Result<std::unique_ptr<Client>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to create response reader"));
    }
    std::unique_ptr<Client::Impl> client_impl;
    try {
        auto request_metadata = bind_endpoint_metadata(
            impl_->context_, eprosima::fastrtps::rtps::iHandle2GUID(writer->get_instance_handle()),
            impl::EndpointKind::Writer, request_topic_name, type.request_type(), qos,
            impl_->node_id_);
        auto response_metadata = bind_endpoint_metadata(
            impl_->context_, eprosima::fastrtps::rtps::iHandle2GUID(reader->get_instance_handle()),
            impl::EndpointKind::Reader, response_topic_name, type.response_type(), qos,
            impl_->node_id_);
        client_impl = std::unique_ptr<Client::Impl>(new Client::Impl(
            impl_->context_, std::move(logical_name.value()), type.request_type(),
            type.response_type(), std::move(request_state), std::move(request_topic.value()),
            writer, std::move(request_listener), std::move(response_topic.value()), reader,
            std::move(response_listener), std::move(request_metadata),
            std::move(response_metadata)));
    } catch (...) {
        delete_reader_listener_noexcept(*impl_->context_, reader, response_listener);
        delete_writer_listener_noexcept(*impl_->context_, writer, request_listener);
        throw;
    }
    if (!client_impl->initialized()) {
        if (impl_->context_->is_shutdown()) {
            return Result<std::unique_ptr<Client>>::failure(
                Error(ErrorCode::ContextShutdown, "Context is shut down"));
        }
        return Result<std::unique_ptr<Client>>::failure(
            Error(ErrorCode::DDSError, "Client discovery wait registration failed"));
    }
    client_impl->adopt_entity_reservation(std::move(entities.value()));
    client_impl->retain_node_entities(impl_->entities_);
    return impl_->context_->publish_created(
        operation, std::unique_ptr<Client>(new Client(std::move(client_impl))));
}

Result<std::unique_ptr<Server>> Node::Impl::create_server(
    const ServiceType& type, std::string_view service_name, const Qos& qos,
    const ServerOptions& options) {
    if (!dmw::fastdds::MessageTypeAdapter::receive_commit(type.request_type()))
        return Result<std::unique_ptr<Server>>::failure(
            Error(ErrorCode::Unsupported, "Typed receive requires a safe provider commit"));
    if (options.max_pending_requests == 0)
        return Result<std::unique_ptr<Server>>::failure(
            Error(ErrorCode::InvalidArgument, "max_pending_requests must be greater than zero"));
    auto logical_name = impl::resolve_remapped_name(
        impl_->name_, impl_->node_namespace_, impl_->remaps_, service_name);
    if (!logical_name)
        return Result<std::unique_ptr<Server>>::failure(std::move(logical_name.error()));
    auto reader_qos = impl_->context_->reader_qos(type.request_type(), qos);
    if (!reader_qos) return Result<std::unique_ptr<Server>>::failure(std::move(reader_qos.error()));
    auto writer_qos = impl_->context_->writer_qos(type.response_type(), qos);
    if (!writer_qos) return Result<std::unique_ptr<Server>>::failure(std::move(writer_qos.error()));
    const auto operation = impl_->context_->try_acquire_operation();
    if (!operation)
        return Result<std::unique_ptr<Server>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    auto entities = impl_->context_->reserve_entities(impl::EntityKind::Endpoint, 2);
    if (!entities) return Result<std::unique_ptr<Server>>::failure(std::move(entities.error()));
    auto request_topic = impl_->context_->acquire_topic(
        type.request_type(), service_topic_name(*impl_->context_, logical_name.value(), true), qos);
    if (!request_topic)
        return Result<std::unique_ptr<Server>>::failure(std::move(request_topic.error()));
    const auto request_topic_name =
        service_topic_name(*impl_->context_, logical_name.value(), true);
    const auto response_topic_name =
        service_topic_name(*impl_->context_, logical_name.value(), false);
    auto response_topic =
        impl_->context_->acquire_topic(type.response_type(), response_topic_name, qos);
    if (!response_topic)
        return Result<std::unique_ptr<Server>>::failure(std::move(response_topic.error()));
    auto response_state = std::make_shared<impl::ResponseState>(impl_->context_->discovery_graph());
    if (!response_state->subscribe_to_graph()) {
        return Result<std::unique_ptr<Server>>::failure(
            Error(ErrorCode::DDSError, "Server response discovery subscription failed"));
    }
    auto response_listener =
        std::make_unique<impl::ResponseWriterListener>(std::weak_ptr(response_state));
    auto reader_pool =
        impl::prepare_payload_pool(*impl_->context_, reader_qos.value().resource_limits());
    auto writer_pool =
        impl::prepare_payload_pool(*impl_->context_, writer_qos.value().resource_limits());
    auto* reader = impl::create_native_endpoint(*impl_->context_, [&] {
        return impl::create_native_reader(
            *impl_->context_, request_topic.value().get(), reader_qos.value(), reader_pool);
    });
    if (reader == nullptr)
        return Result<std::unique_ptr<Server>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to create request reader"));
    auto* writer = impl::create_native_endpoint(
        *impl_->context_,
        [&] {
            return impl::create_native_writer(
                *impl_->context_, response_topic.value().get(), writer_qos.value(), writer_pool,
                response_listener.get());
        },
        [&]() noexcept {
            impl::ProcessLifetime::instance().retain_writer_listener(std::move(response_listener));
        });
    if (writer == nullptr) {
        delete_reader_noexcept(*impl_->context_, reader);
        return Result<std::unique_ptr<Server>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to create response writer"));
    }
    std::unique_ptr<Server::Impl> server_impl;
    try {
        auto request_metadata = bind_endpoint_metadata(
            impl_->context_, eprosima::fastrtps::rtps::iHandle2GUID(reader->get_instance_handle()),
            impl::EndpointKind::Reader, request_topic_name, type.request_type(), qos,
            impl_->node_id_);
        auto response_metadata = bind_endpoint_metadata(
            impl_->context_, eprosima::fastrtps::rtps::iHandle2GUID(writer->get_instance_handle()),
            impl::EndpointKind::Writer, response_topic_name, type.response_type(), qos,
            impl_->node_id_);
        server_impl = std::unique_ptr<Server::Impl>(new Server::Impl(
            impl_->context_, reader, writer, std::move(logical_name.value()),
            options.max_pending_requests, type.request_type(), type.response_type(),
            std::move(response_state), std::move(response_listener),
            std::move(request_topic.value()), std::move(response_topic.value()),
            std::move(request_metadata), std::move(response_metadata)));
    } catch (...) {
        delete_writer_listener_noexcept(*impl_->context_, writer, response_listener);
        delete_reader_noexcept(*impl_->context_, reader);
        throw;
    }
    server_impl->adopt_entity_reservation(std::move(entities.value()));
    server_impl->retain_node_entities(impl_->entities_);
    return impl_->context_->publish_created(
        operation, std::unique_ptr<Server>(new Server(std::move(server_impl))));
}

Result<std::unique_ptr<ActionClient>> Node::Impl::create_action_client(
    const ActionType& type, std::string_view action_name, const ActionClientOptions& options) {
    auto logical_name = impl::resolve_remapped_name(
        impl_->name_, impl_->node_namespace_, impl_->remaps_, action_name);
    if (!logical_name)
        return Result<std::unique_ptr<ActionClient>>::failure(std::move(logical_name.error()));
    const auto names = impl::derive_action_endpoint_names(logical_name.value());
    if (!names) {
        return Result<std::unique_ptr<ActionClient>>::failure(
            Error(ErrorCode::InvalidName, "Action name is not a valid fully qualified name"));
    }
    const auto operation = impl_->context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<ActionClient>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }

    // Five endpoints are created as one transaction: any failure destroys the
    // already-created constituents, so no partial Action is ever exposed.
    auto goal =
        impl_->create_client(type.send_goal_type(), names->send_goal, options.goal_service_qos);
    if (!goal) return Result<std::unique_ptr<ActionClient>>::failure(std::move(goal.error()));
    auto cancel =
        impl_->create_client(type.cancel_goal_type(), names->cancel_goal, options.cancel_service_qos);
    if (!cancel) return Result<std::unique_ptr<ActionClient>>::failure(std::move(cancel.error()));
    auto result =
        impl_->create_client(type.get_result_type(), names->get_result, options.result_service_qos);
    if (!result) return Result<std::unique_ptr<ActionClient>>::failure(std::move(result.error()));
    auto feedback =
        impl_->create_subscriber(type.feedback_type(), names->feedback, options.feedback_topic_qos);
    if (!feedback)
        return Result<std::unique_ptr<ActionClient>>::failure(std::move(feedback.error()));
    auto status =
        impl_->create_subscriber(type.status_type(), names->status, options.status_topic_qos);
    if (!status) return Result<std::unique_ptr<ActionClient>>::failure(std::move(status.error()));

    auto client_impl = std::make_unique<ActionClient::Impl>(
        impl_->context_, std::move(logical_name.value()), *names, impl::action_endpoint_types(type),
        std::move(goal.value()), std::move(cancel.value()), std::move(result.value()),
        std::move(feedback.value()), std::move(status.value()));
    if (!client_impl->initialized()) {
        if (impl_->context_->is_shutdown()) {
            return Result<std::unique_ptr<ActionClient>>::failure(
                Error(ErrorCode::ContextShutdown, "Context is shut down"));
        }
        return Result<std::unique_ptr<ActionClient>>::failure(
            Error(ErrorCode::DDSError, "ActionClient availability registration failed"));
    }
    if (impl_->context_->is_shutdown()) {
        return Result<std::unique_ptr<ActionClient>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return impl_->context_->publish_created(
        operation, std::unique_ptr<ActionClient>(new ActionClient(std::move(client_impl))));
}

Result<std::unique_ptr<ActionServer>> Node::Impl::create_action_server(
    const ActionType& type, std::string_view action_name, const ActionServerOptions& options) {
    if (options.result_timeout < std::chrono::nanoseconds::zero()) {
        return Result<std::unique_ptr<ActionServer>>::failure(
            Error(ErrorCode::InvalidArgument, "result_timeout must not be negative"));
    }
    if (options.max_goal_records == 0) {
        return Result<std::unique_ptr<ActionServer>>::failure(
            Error(ErrorCode::InvalidArgument, "max_goal_records must be greater than zero"));
    }
    if (options.goal_requests.max_pending_requests == 0 ||
        options.cancel_requests.max_pending_requests == 0 ||
        options.result_requests.max_pending_requests == 0) {
        return Result<std::unique_ptr<ActionServer>>::failure(Error(
            ErrorCode::InvalidArgument,
            "ActionServer constituent max_pending_requests must be greater than zero"));
    }
    auto logical_name = impl::resolve_remapped_name(
        impl_->name_, impl_->node_namespace_, impl_->remaps_, action_name);
    if (!logical_name)
        return Result<std::unique_ptr<ActionServer>>::failure(std::move(logical_name.error()));
    const auto names = impl::derive_action_endpoint_names(logical_name.value());
    if (!names) {
        return Result<std::unique_ptr<ActionServer>>::failure(
            Error(ErrorCode::InvalidName, "Action name is not a valid fully qualified name"));
    }
    const auto operation = impl_->context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<ActionServer>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }

    auto goal = impl_->create_server(
        type.send_goal_type(), names->send_goal, options.goal_service_qos, options.goal_requests);
    if (!goal) return Result<std::unique_ptr<ActionServer>>::failure(std::move(goal.error()));
    auto cancel = impl_->create_server(
        type.cancel_goal_type(), names->cancel_goal, options.cancel_service_qos,
        options.cancel_requests);
    if (!cancel) return Result<std::unique_ptr<ActionServer>>::failure(std::move(cancel.error()));
    auto result = impl_->create_server(
        type.get_result_type(), names->get_result, options.result_service_qos,
        options.result_requests);
    if (!result) return Result<std::unique_ptr<ActionServer>>::failure(std::move(result.error()));
    auto feedback =
        impl_->create_publisher(type.feedback_type(), names->feedback, options.feedback_topic_qos);
    if (!feedback)
        return Result<std::unique_ptr<ActionServer>>::failure(std::move(feedback.error()));
    auto status =
        impl_->create_publisher(type.status_type(), names->status, options.status_topic_qos);
    if (!status) return Result<std::unique_ptr<ActionServer>>::failure(std::move(status.error()));

    auto server_impl = std::make_unique<ActionServer::Impl>(
        impl_->context_, std::move(logical_name.value()), std::move(goal.value()),
        std::move(cancel.value()), std::move(result.value()), std::move(feedback.value()),
        std::move(status.value()), options.result_timeout, options.max_goal_records);
    if (impl_->context_->is_shutdown()) {
        return Result<std::unique_ptr<ActionServer>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return impl_->context_->publish_created(
        operation, std::unique_ptr<ActionServer>(new ActionServer(std::move(server_impl))));
}

#undef impl_

}  // namespace dmw
