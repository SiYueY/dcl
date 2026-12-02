#ifndef DMW_NODE_HPP_
#define DMW_NODE_HPP_

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dmw/action_client.hpp"
#include "dmw/action_server.hpp"
#include "dmw/action_type.hpp"
#include "dmw/arguments.hpp"
#include "dmw/client.hpp"
#include "dmw/clock.hpp"
#include "dmw/generic_publisher.hpp"
#include "dmw/generic_subscriber.hpp"
#include "dmw/message_type.hpp"
#include "dmw/parameter.hpp"
#include "dmw/parameter_change_set.hpp"
#include "dmw/parameter_descriptor.hpp"
#include "dmw/publisher.hpp"
#include "dmw/qos.hpp"
#include "dmw/result.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/server.hpp"
#include "dmw/service_type.hpp"
#include "dmw/subscriber.hpp"
#include "dmw/time_jump_event.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {

class Context;

struct NodeOptions {
    std::string node_name;
    std::string node_namespace{"/"};
    Arguments arguments;
    bool use_global_arguments{true};
    bool allow_undeclared_parameters{false};
    std::vector<Parameter> parameter_overrides;
};

/// Logical communication identity owned by one Context.
class DMW_PUBLIC Node {
public:
    ~Node() noexcept;

    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;
    Node(Node&&) = delete;
    Node& operator=(Node&&) = delete;

    std::string_view name() const noexcept;
    std::string_view node_namespace() const noexcept;
    /// Normalized `/<namespace>/<name>` identity used by graph consumers.
    std::string_view fully_qualified_name() const noexcept;

    /// Declare one parameter, applying a matching override unless ignored, and
    /// populate `change_set` with the committed delta and revision.
    Result<Parameter> declare_parameter(
        const Parameter& parameter, const ParameterDescriptor& descriptor, bool ignore_override,
        ParameterChangeSet& change_set);

    /// Remove a declared parameter and populate `change_set` with its delta.
    Result<void> undeclare_parameter(const std::string& name, ParameterChangeSet& change_set);

    Result<Parameter> get_parameter(const std::string& name) const;

    Result<std::vector<Parameter>> get_parameters(const std::vector<std::string>& names) const;

    Result<ParameterDescriptor> describe_parameter(const std::string& name) const;

    Result<std::vector<ParameterDescriptor>> describe_parameters(
        const std::vector<std::string>& names) const;

    Result<std::vector<ParameterQueryItem>> query_parameters(
        const std::vector<std::string>& names) const;

    Result<ParameterListResult> list_parameters(
        const std::vector<std::string>& prefixes, std::uint64_t depth) const;

    /// Validate a whole request without mutating the store.
    Result<void> validate_parameters(const std::vector<Parameter>& parameters) const;

    /// Atomically commit a parameter request and return its delta.
    Result<ParameterChangeSet> set_parameters_atomically(const std::vector<Parameter>& parameters);

    /// Transactionally create a complete Publisher or return an Error.
    Result<std::unique_ptr<Publisher>> create_publisher(
        const MessageType& type, std::string_view topic_name, const Qos& qos);

    /// Transactionally create a complete Subscriber or return an Error.
    Result<std::unique_ptr<Subscriber>> create_subscriber(
        const MessageType& type, std::string_view topic_name, const Qos& qos);

    /// Transactionally create both Client DDS endpoints or return an Error.
    Result<std::unique_ptr<Client>> create_client(
        const ServiceType& type, std::string_view service_name, const Qos& qos);

    /// Transactionally create both Server DDS endpoints or return an Error.
    Result<std::unique_ptr<Server>> create_server(
        const ServiceType& type, std::string_view service_name, const Qos& qos,
        const ServerOptions& options = {});

    /// Create all five ActionClient constituents or return an Error.
    Result<std::unique_ptr<ActionClient>> create_action_client(
        const ActionType& type, std::string_view action_name,
        const ActionClientOptions& options = {});

    /// Create all five ActionServer constituents or return an Error.
    Result<std::unique_ptr<ActionServer>> create_action_server(
        const ActionType& type, std::string_view action_name,
        const ActionServerOptions& options = {});

    /// Return a Clock facade sharing this Node's ROS clock backing.
    Result<std::unique_ptr<Clock>> ros_clock() const;

    /// Capture this Node's ROS clock identity and activation generation.
    Result<ClockUpdateToken> prepare_ros_time_update() const;

    /// Apply one validated ROS time sample against a previously prepared token.
    Result<void> update_ros_time(const ClockUpdateToken& token, TimePoint time);

    /// Create an independent TimeJumpEvent cursor on this Node's ROS clock.
    Result<std::unique_ptr<TimeJumpEvent>> create_time_jump_event();

    /// Create a GenericPublisher bound to a resolved RuntimeType.
    Result<std::unique_ptr<GenericPublisher>> create_generic_publisher(
        const RuntimeType& type, std::string_view topic_name, const Qos& qos);

    /// Create a GenericSubscriber bound to a resolved RuntimeType.
    Result<std::unique_ptr<GenericSubscriber>> create_generic_subscriber(
        const RuntimeType& type, std::string_view topic_name, const Qos& qos);

private:
    friend class Context;

    class Impl;

    explicit Node(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> impl_;
};

}  // namespace dmw

#endif  // DMW_NODE_HPP_
