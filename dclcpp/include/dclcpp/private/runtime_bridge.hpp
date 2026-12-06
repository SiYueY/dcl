#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <dclcpp/visibility_control.hpp>
#include <dclcpp/result.hpp>
#include <dclcpp/options.hpp>
#include <dmw/action_client.hpp>
#include <dmw/action_server.hpp>
#include <dmw/client.hpp>
#include <dmw/event.hpp>
#include <dmw/publisher.hpp>
#include <dmw/server.hpp>
#include <dmw/subscriber.hpp>

namespace dclcpp {

class Context;
class Entity;
class Event;
class Node;
class SingleThreadedExecutor;

namespace api_private {

struct DCLCPP_PUBLIC FutureStateBase : std::enable_shared_from_this<FutureStateBase> {
    virtual ~FutureStateBase() noexcept;

    bool ready() const noexcept;
    bool cancelled() const noexcept;
    Result<bool> cancel();
    Result<bool> wait(WaitTimeout timeout) const;
    Result<void> add_done_callback(std::function<void()> callback);

    bool commit_terminal(bool is_cancelled, std::function<void()> store_result);
    void set_owner(
        std::weak_ptr<void> context_backing,
        std::weak_ptr<void> executor_backing,
        std::function<void()> wake_fn,
        std::function<Result<void>(std::function<void()>)> post_fn,
        std::function<void()> on_cancel_fn = {});

    std::weak_ptr<void> executor_backing() const noexcept;
    std::weak_ptr<void> context_backing() const noexcept;

    struct Impl;
    std::unique_ptr<Impl> impl;

    FutureStateBase();
};

DCLCPP_PUBLIC Result<bool> spin_until_future_complete_erased(
    SingleThreadedExecutor& executor,
    const std::shared_ptr<FutureStateBase>& state,
    WaitTimeout timeout);

DCLCPP_PUBLIC Result<void> bind_future_to_executor(
    SingleThreadedExecutor& executor,
    const std::shared_ptr<FutureStateBase>& state,
    std::function<void()> on_cancel = {},
    std::function<void()> on_executor_stop = {});

DCLCPP_PUBLIC Result<bool> app_spin_until_future_complete_erased(
    const std::shared_ptr<Node>& node,
    const std::shared_ptr<FutureStateBase>& state,
    WaitTimeout timeout);

// Raw DMW runtime accessors for template implementations (zero Fast DDS types).
DCLCPP_PUBLIC dmw::Context* context_dmw(Context& context) noexcept;
DCLCPP_PUBLIC Result<std::shared_ptr<void>> node_create_publisher_backing(
    Node& node, const dmw::MessageType& type, std::string_view topic, const Qos& qos);
DCLCPP_PUBLIC void attach_entity_backing(Entity& entity, std::shared_ptr<void> backing) noexcept;
DCLCPP_PUBLIC std::shared_ptr<void> get_entity_backing(const Entity& entity) noexcept;

DCLCPP_PUBLIC Result<void> publisher_publish_raw(
    const Entity& entity, const void* msg, std::size_t measured_bytes);
DCLCPP_PUBLIC std::string_view publisher_topic_name(const Entity& entity) noexcept;
DCLCPP_PUBLIC dmw::MessageType publisher_message_type(const Entity& entity);
DCLCPP_PUBLIC Result<Qos> publisher_actual_qos(const Entity& entity);
DCLCPP_PUBLIC Result<std::size_t> publisher_matched_subscriber_count(const Entity& entity);
DCLCPP_PUBLIC Result<std::shared_ptr<Event>> publisher_create_event(
    const Entity& entity, dmw::EventType type, std::function<void(const dmw::EventInfo&)> cb);
DCLCPP_PUBLIC Result<bool> publisher_wait_for_all_acked(const Entity& entity, WaitTimeout timeout);
DCLCPP_PUBLIC Result<void> publisher_assert_liveliness(const Entity& entity);

// Subscription raw bridge
using RawSubDispatchFn = std::function<void(dmw::Subscriber&)>;
DCLCPP_PUBLIC Result<std::shared_ptr<void>> node_create_subscription_backing(
    Node& node, const dmw::MessageType& type, std::string_view topic, const Qos& qos,
    RawSubDispatchFn dispatch_fn);
DCLCPP_PUBLIC std::string_view subscription_topic_name(const Entity& entity) noexcept;
DCLCPP_PUBLIC dmw::MessageType subscription_message_type(const Entity& entity);
DCLCPP_PUBLIC Result<Qos> subscription_actual_qos(const Entity& entity);
DCLCPP_PUBLIC Result<std::size_t> subscription_matched_publisher_count(const Entity& entity);
DCLCPP_PUBLIC Result<std::shared_ptr<Event>> subscription_create_event(
    const Entity& entity, dmw::EventType type, std::function<void(const dmw::EventInfo&)> cb);

// Client / Service raw bridge
using RawResponseReaderFn =
    std::function<Result<bool>(dmw::Client&, dmw::RequestId&, std::shared_ptr<const void>&)>;
using RawResponseCommitFn = std::function<void(
    const std::shared_ptr<FutureStateBase>&, Result<std::shared_ptr<const void>>)>;
DCLCPP_PUBLIC Result<std::shared_ptr<void>> node_create_client_backing(
    Node& node, const dmw::ServiceType& type, std::string_view service_name, const Qos& qos,
    RawResponseReaderFn reader_fn);
DCLCPP_PUBLIC Result<bool> client_service_is_ready(const Entity& entity);
DCLCPP_PUBLIC Result<bool> client_wait_for_service(const Entity& entity, WaitTimeout timeout);
DCLCPP_PUBLIC Result<void> client_send_async_raw(
    const Entity& entity,
    const void* request_ptr,
    std::size_t measured_bytes,
    WaitTimeout operation_timeout,
    std::shared_ptr<FutureStateBase> future_state,
    RawResponseCommitFn commit_fn);

using RawServerDispatchFn = std::function<void(dmw::Server&)>;
DCLCPP_PUBLIC Result<std::shared_ptr<void>> node_create_service_backing(
    Node& node, const dmw::ServiceType& type, std::string_view service_name, const Qos& qos,
    const dmw::ServerOptions& options, RawServerDispatchFn dispatch_fn);
DCLCPP_PUBLIC void server_schedule_retry(
    const Entity& entity, std::chrono::steady_clock::time_point due, std::function<void()> work);

// Action Client / Server raw bridge (reuses dmw::ActionClient & dmw::ActionServer)
DCLCPP_PUBLIC Result<std::shared_ptr<void>> node_create_action_client_backing(
    Node& node, const dmw::ActionType& type, std::string_view action_name,
    const dmw::ActionClientOptions& options,
    std::function<void(dmw::ActionClient&)> dispatch_fn);
DCLCPP_PUBLIC Result<bool> action_client_wait_for_server(const Entity& entity, WaitTimeout timeout);
DCLCPP_PUBLIC dmw::ActionClient* action_client_dmw(const Entity& entity) noexcept;
DCLCPP_PUBLIC Result<void> entity_prepare_async_future(
    const Entity& entity,
    const std::shared_ptr<FutureStateBase>& state,
    std::function<void()> on_cancel = {});
DCLCPP_PUBLIC Result<void> entity_schedule_deadline(
    const Entity& entity,
    WaitTimeout timeout,
    std::function<void()> on_timeout);
DCLCPP_PUBLIC void entity_wake_executor(const Entity& entity) noexcept;

DCLCPP_PUBLIC Result<std::shared_ptr<void>> node_create_action_server_backing(
    Node& node, const dmw::ActionType& type, std::string_view action_name,
    const dmw::ActionServerOptions& options,
    std::function<void(dmw::ActionServer&)> dispatch_fn,
    std::function<void()> on_close_cleanup);
DCLCPP_PUBLIC dmw::ActionServer* action_server_dmw(const Entity& entity) noexcept;
DCLCPP_PUBLIC bool entity_is_on_owner_thread(const Entity& entity) noexcept;
DCLCPP_PUBLIC Result<void> entity_post_to_owner(
    const Entity& entity, std::function<void()> work);

// Static interface registry helper for generated providers
DCLCPP_PUBLIC void register_interface_provider(
    std::string canonical_name, int kind, std::string provider_id,
    std::optional<std::string> schema_digest, std::optional<std::string> wire_type_name,
    std::optional<std::string> schema_name, std::optional<std::string> schema_encoding,
    std::optional<std::string> schema_text);

// Runtime parameter type-support hook registered by libdclcpp_rcl_interfaces_dcl
// (keeps libdclcpp.so DT_NEEDED completely free of Fast DDS / Fast CDR).
struct ParameterTypeSupportProvider {
    std::function<Result<dmw::ServiceType>()> get_parameters;
    std::function<Result<dmw::ServiceType>()> get_parameter_types;
    std::function<Result<dmw::ServiceType>()> describe_parameters;
    std::function<Result<dmw::ServiceType>()> list_parameters;
    std::function<Result<dmw::ServiceType>()> set_parameters;
    std::function<Result<dmw::ServiceType>()> set_parameters_atomically;
    std::function<Result<dmw::MessageType>()> parameter_event;
    std::function<Result<std::size_t>(const void*)> measure_get_parameters_req;
    std::function<Result<std::size_t>(const void*)> measure_get_parameter_types_req;
    std::function<Result<std::size_t>(const void*)> measure_describe_parameters_req;
    std::function<Result<std::size_t>(const void*)> measure_list_parameters_req;
    std::function<Result<std::size_t>(const void*)> measure_set_parameters_req;
    std::function<Result<std::size_t>(const void*)> measure_set_parameters_atomically_req;
    std::function<Result<std::size_t>(const void*)> measure_parameter_event;
};

DCLCPP_PUBLIC void register_parameter_type_support_provider(ParameterTypeSupportProvider provider);

}  // namespace api_private
}  // namespace dclcpp
