#include "dmw/node.hpp"

#include <utility>

#include "impl/node_impl.hpp"
#include "impl/client_impl.hpp"
#include "impl/generic_publisher_impl.hpp"
#include "impl/generic_subscriber_impl.hpp"
#include "impl/publisher_impl.hpp"
#include "impl/server_impl.hpp"
#include "impl/subscriber_impl.hpp"

namespace dmw {

Node::Node(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

Node::~Node() noexcept = default;

std::string_view Node::name() const noexcept { return impl_->name(); }

std::string_view Node::node_namespace() const noexcept { return impl_->node_namespace(); }

std::string_view Node::fully_qualified_name() const noexcept {
    return impl_->fully_qualified_name();
}

Result<Parameter> Node::declare_parameter(
    const Parameter& parameter, const ParameterDescriptor& descriptor, bool ignore_override,
    ParameterChangeSet& change_set) {
    return impl_->declare_parameter(parameter, descriptor, ignore_override, change_set);
}

Result<void> Node::undeclare_parameter(const std::string& name, ParameterChangeSet& change_set) {
    return impl_->undeclare_parameter(name, change_set);
}

Result<Parameter> Node::get_parameter(const std::string& name) const {
    return impl_->get_parameter(name);
}

Result<std::vector<Parameter>> Node::get_parameters(const std::vector<std::string>& names) const {
    return impl_->get_parameters(names);
}

Result<ParameterDescriptor> Node::describe_parameter(const std::string& name) const {
    return impl_->describe_parameter(name);
}

Result<std::vector<ParameterDescriptor>> Node::describe_parameters(
    const std::vector<std::string>& names) const {
    return impl_->describe_parameters(names);
}

Result<std::vector<ParameterQueryItem>> Node::query_parameters(
    const std::vector<std::string>& names) const {
    return impl_->query_parameters(names);
}

Result<ParameterListResult> Node::list_parameters(
    const std::vector<std::string>& prefixes, std::uint64_t depth) const {
    return impl_->list_parameters(prefixes, depth);
}

Result<void> Node::validate_parameters(const std::vector<Parameter>& parameters) const {
    return impl_->validate_parameters(parameters);
}

Result<ParameterChangeSet> Node::set_parameters_atomically(
    const std::vector<Parameter>& parameters) {
    return impl_->set_parameters_atomically(parameters);
}

Result<std::unique_ptr<Publisher>> Node::create_publisher(
    const MessageType& type, std::string_view name, const Qos& qos) {
    return impl_->create_publisher(type, name, qos);
}

Result<std::unique_ptr<Subscriber>> Node::create_subscriber(
    const MessageType& type, std::string_view name, const Qos& qos) {
    return impl_->create_subscriber(type, name, qos);
}

Result<std::unique_ptr<GenericPublisher>> Node::create_generic_publisher(
    const RuntimeType& type, std::string_view topic_name, const Qos& qos) {
    return impl_->create_generic_publisher(type, topic_name, qos);
}

Result<std::unique_ptr<GenericSubscriber>> Node::create_generic_subscriber(
    const RuntimeType& type, std::string_view topic_name, const Qos& qos) {
    return impl_->create_generic_subscriber(type, topic_name, qos);
}

Result<std::unique_ptr<Client>> Node::create_client(
    const ServiceType& type, std::string_view name, const Qos& qos) {
    return impl_->create_client(type, name, qos);
}

Result<std::unique_ptr<Server>> Node::create_server(
    const ServiceType& type, std::string_view name, const Qos& qos, const ServerOptions& options) {
    return impl_->create_server(type, name, qos, options);
}

Result<std::unique_ptr<ActionClient>> Node::create_action_client(
    const ActionType& type, std::string_view action_name, const ActionClientOptions& options) {
    return impl_->create_action_client(type, action_name, options);
}

Result<std::unique_ptr<ActionServer>> Node::create_action_server(
    const ActionType& type, std::string_view action_name, const ActionServerOptions& options) {
    return impl_->create_action_server(type, action_name, options);
}

Result<std::unique_ptr<Clock>> Node::ros_clock() const { return impl_->ros_clock(); }

Result<ClockUpdateToken> Node::prepare_ros_time_update() const {
    auto prepared = impl_->prepare_ros_time_update();
    if (!prepared) return Result<ClockUpdateToken>::failure(std::move(prepared.error()));
    return Result<ClockUpdateToken>::success(
        ClockUpdateToken(prepared.value().first, prepared.value().second));
}

Result<void> Node::update_ros_time(const ClockUpdateToken& token, TimePoint time) {
    return impl_->update_ros_time(token.clock_identity_, token.generation_, time);
}

Result<std::unique_ptr<TimeJumpEvent>> Node::create_time_jump_event() {
    return impl_->create_time_jump_event();
}

}  // namespace dmw
