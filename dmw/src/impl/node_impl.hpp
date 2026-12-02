#ifndef DMW_IMPL__NODE_IMPL_HPP_
#define DMW_IMPL__NODE_IMPL_HPP_

#include <memory>
#include <cstdint>
#include <string>
#include <vector>

#include "dmw/node.hpp"
#include "impl/clock_impl.hpp"
#include "impl/context.hpp"
#include "impl/parameter_store.hpp"

namespace dmw {

class Node::Impl {
public:
    Impl(
        std::shared_ptr<impl::Context> context, std::string name, std::string node_namespace,
        std::vector<RemapRule> remaps, std::vector<ParameterOverride> parameter_overrides,
        bool allow_undeclared_parameters);
    ~Impl() noexcept;

    void adopt_entity_reservation(std::shared_ptr<impl::EntityReservation> reservation) noexcept {
        entities_ = std::move(reservation);
    }

    std::string_view name() const noexcept { return name_; }
    std::string_view node_namespace() const noexcept { return node_namespace_; }
    std::string_view fully_qualified_name() const noexcept { return fully_qualified_name_; }
    const impl::ParameterStoreState& parameters() const noexcept { return *parameters_; }
    impl::ParameterStoreState& parameters() noexcept { return *parameters_; }
    bool graph_registered() const noexcept { return node_id_ != 0; }
    Result<void> initialize_ros_clock();
    Result<void> initialize_builtin_parameters();
    const std::shared_ptr<impl::ClockState>& ros_clock_state() const noexcept { return ros_clock_; }
    Result<std::unique_ptr<Clock>> ros_clock() const;
    Result<std::pair<std::uint64_t, std::uint64_t>> prepare_ros_time_update() const;
    Result<void> update_ros_time(
        std::uint64_t clock_identity, std::uint64_t generation, TimePoint time);
    Result<std::unique_ptr<TimeJumpEvent>> create_time_jump_event();
    Result<std::unique_ptr<Publisher>> create_publisher(
        const MessageType&, std::string_view, const Qos&);
    Result<std::unique_ptr<Subscriber>> create_subscriber(
        const MessageType&, std::string_view, const Qos&);
    Result<std::unique_ptr<GenericPublisher>> create_generic_publisher(
        const RuntimeType&, std::string_view, const Qos&);
    Result<std::unique_ptr<GenericSubscriber>> create_generic_subscriber(
        const RuntimeType&, std::string_view, const Qos&);
    Result<std::unique_ptr<Client>> create_client(
        const ServiceType&, std::string_view, const Qos&);
    Result<std::unique_ptr<Server>> create_server(
        const ServiceType&, std::string_view, const Qos&, const ServerOptions&);
    Result<std::unique_ptr<ActionClient>> create_action_client(
        const ActionType&, std::string_view, const ActionClientOptions&);
    Result<std::unique_ptr<ActionServer>> create_action_server(
        const ActionType&, std::string_view, const ActionServerOptions&);
    Result<Parameter> declare_parameter(
        const Parameter& parameter, const ParameterDescriptor& descriptor, bool ignore_override,
        ParameterChangeSet& change_set);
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
    Result<void> validate_parameters(const std::vector<Parameter>& parameters) const;
    Result<ParameterChangeSet> set_parameters_atomically(const std::vector<Parameter>& parameters);

private:
    std::shared_ptr<impl::Context> context_;
    std::shared_ptr<impl::EntityReservation> entities_;
    std::string name_;
    std::string node_namespace_;
    std::string fully_qualified_name_;
    std::vector<RemapRule> remaps_;
    std::shared_ptr<impl::ClockState> ros_clock_;
    std::unique_ptr<impl::ParameterStoreState> parameters_;
    std::uint64_t node_id_{0};
};

}  // namespace dmw

#endif  // DMW_IMPL__NODE_IMPL_HPP_
