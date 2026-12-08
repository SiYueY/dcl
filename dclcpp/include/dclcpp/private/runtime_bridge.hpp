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
class DCLCPP_PUBLIC AdmissionLeaseHandle {
public:
    AdmissionLeaseHandle() noexcept = default;
    ~AdmissionLeaseHandle() noexcept;
    AdmissionLeaseHandle(const AdmissionLeaseHandle&) = delete;
    AdmissionLeaseHandle& operator=(const AdmissionLeaseHandle&) = delete;
    AdmissionLeaseHandle(AdmissionLeaseHandle&& other) noexcept;
    AdmissionLeaseHandle& operator=(AdmissionLeaseHandle&& other) noexcept;

    explicit operator bool() const noexcept { return active_; }
    void shrink_bytes(std::size_t new_bytes) noexcept;
    void release() noexcept;

private:
    std::shared_ptr<void> context_backing_;
    std::size_t ops_{0};
    std::size_t bytes_{0};
    int kind_{0};
    bool active_{false};
    friend struct AdmissionLeaseAccess;
};

using RawSubDispatchFn = std::function<void(dmw::Subscriber&, AdmissionLeaseHandle)>;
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
using RawResponseReaderFn = std::function<Result<bool>(
    dmw::Client&, dmw::RequestId&, std::shared_ptr<const void>&, std::size_t&)>;
using RawResponseCommitFn = std::function<void(
    const std::shared_ptr<FutureStateBase>&, Result<std::shared_ptr<const void>>)>;
DCLCPP_PUBLIC Result<std::shared_ptr<void>> node_create_client_backing(
    Node& node, const dmw::ServiceType& type, std::string_view service_name, const Qos& qos,
    RawResponseReaderFn reader_fn);
DCLCPP_PUBLIC Result<bool> client_service_is_ready(const Entity& entity);
DCLCPP_PUBLIC Result<bool> client_wait_for_service(const Entity& entity, WaitTimeout timeout);
DCLCPP_PUBLIC Result<AdmissionLeaseHandle> client_admit_call(
    const Entity& entity, std::size_t measured_request_bytes);
DCLCPP_PUBLIC Result<void> client_send_async_raw(
    const Entity& entity,
    const void* request_ptr,
    AdmissionLeaseHandle reservation,
    WaitTimeout operation_timeout,
    std::shared_ptr<FutureStateBase> future_state,
    RawResponseCommitFn commit_fn);

class DCLCPP_PUBLIC ServiceNativeGuard {
public:
    ServiceNativeGuard() noexcept = default;
    ~ServiceNativeGuard() noexcept;
    ServiceNativeGuard(const ServiceNativeGuard&) = delete;
    ServiceNativeGuard& operator=(const ServiceNativeGuard&) = delete;
    ServiceNativeGuard(ServiceNativeGuard&& other) noexcept;
    ServiceNativeGuard& operator=(ServiceNativeGuard&& other) noexcept;

    explicit operator bool() const noexcept { return raw_ != nullptr; }
    dmw::Server* get() const noexcept { return raw_; }
    dmw::Server* operator->() const noexcept { return raw_; }
    dmw::Server& operator*() const noexcept { return *raw_; }
    void release() noexcept;

private:
    std::shared_ptr<void> payload_;
    dmw::Server* raw_{nullptr};
    friend struct ServiceNativeGuardAccess;
};

using RawServerDispatchFn = std::function<void(dmw::Server&, AdmissionLeaseHandle)>;
DCLCPP_PUBLIC Result<std::shared_ptr<void>> node_create_service_backing(
    Node& node, const dmw::ServiceType& type, std::string_view service_name, const Qos& qos,
    const dmw::ServerOptions& options, RawServerDispatchFn dispatch_fn);
DCLCPP_PUBLIC Result<ServiceNativeGuard> service_acquire_native(const Entity& entity);
DCLCPP_PUBLIC void server_schedule_retry(
    const Entity& entity, std::chrono::steady_clock::time_point due, std::function<void()> work);

// Action Client / Server raw bridge (reuses dmw::ActionClient & dmw::ActionServer)
class DCLCPP_PUBLIC ActionClientNativeGuard {
public:
    ActionClientNativeGuard() noexcept = default;
    ~ActionClientNativeGuard() noexcept;
    ActionClientNativeGuard(const ActionClientNativeGuard&) = delete;
    ActionClientNativeGuard& operator=(const ActionClientNativeGuard&) = delete;
    ActionClientNativeGuard(ActionClientNativeGuard&& other) noexcept;
    ActionClientNativeGuard& operator=(ActionClientNativeGuard&& other) noexcept;

    explicit operator bool() const noexcept { return raw_ != nullptr; }
    dmw::ActionClient* get() const noexcept { return raw_; }
    dmw::ActionClient* operator->() const noexcept { return raw_; }
    dmw::ActionClient& operator*() const noexcept { return *raw_; }
    bool is_closing() const noexcept;
    void release() noexcept;

private:
    std::shared_ptr<void> payload_;
    dmw::ActionClient* raw_{nullptr};
    friend struct ActionNativeGuardAccess;
};

class DCLCPP_PUBLIC ActionServerNativeGuard {
public:
    ActionServerNativeGuard() noexcept = default;
    ~ActionServerNativeGuard() noexcept;
    ActionServerNativeGuard(const ActionServerNativeGuard&) = delete;
    ActionServerNativeGuard& operator=(const ActionServerNativeGuard&) = delete;
    ActionServerNativeGuard(ActionServerNativeGuard&& other) noexcept;
    ActionServerNativeGuard& operator=(ActionServerNativeGuard&& other) noexcept;

    explicit operator bool() const noexcept { return raw_ != nullptr; }
    dmw::ActionServer* get() const noexcept { return raw_; }
    dmw::ActionServer* operator->() const noexcept { return raw_; }
    dmw::ActionServer& operator*() const noexcept { return *raw_; }
    bool is_closing() const noexcept;
    void release() noexcept;

private:
    std::shared_ptr<void> payload_;
    dmw::ActionServer* raw_{nullptr};
    friend struct ActionNativeGuardAccess;
};

class DCLCPP_PUBLIC ExecutorOpRegistration {
public:
    ExecutorOpRegistration() noexcept = default;
    ~ExecutorOpRegistration() noexcept;
    ExecutorOpRegistration(const ExecutorOpRegistration&) = delete;
    ExecutorOpRegistration& operator=(const ExecutorOpRegistration&) = delete;
    ExecutorOpRegistration(ExecutorOpRegistration&& other) noexcept;
    ExecutorOpRegistration& operator=(ExecutorOpRegistration&& other) noexcept;

    void schedule_deadline(WaitTimeout timeout, std::function<void()> on_timeout);
    void wake() noexcept;
    void unregister() noexcept;

private:
    std::weak_ptr<void> exec_backing_;
    std::weak_ptr<void> node_backing_;
    std::uint64_t stop_hook_id_{0};
    std::uint64_t deadline_seq_{0};
    bool counts_active_work_{false};
    friend struct ActionNativeGuardAccess;
};

class DCLCPP_PUBLIC GoalStorageLeaseHandle {
public:
    GoalStorageLeaseHandle() noexcept = default;
    ~GoalStorageLeaseHandle() noexcept;
    GoalStorageLeaseHandle(const GoalStorageLeaseHandle&) = delete;
    GoalStorageLeaseHandle& operator=(const GoalStorageLeaseHandle&) = delete;
    GoalStorageLeaseHandle(GoalStorageLeaseHandle&& other) noexcept;
    GoalStorageLeaseHandle& operator=(GoalStorageLeaseHandle&& other) noexcept;

    explicit operator bool() const noexcept { return active_; }
    void release() noexcept;

private:
    std::shared_ptr<void> context_backing_;
    std::uint64_t server_id_{0};
    std::size_t bytes_{0};
    bool active_{false};
    friend struct GoalStorageLeaseAccess;
};

DCLCPP_PUBLIC Result<std::shared_ptr<void>> node_create_action_client_backing(
    Node& node, const dmw::ActionType& type, std::string_view action_name,
    const dmw::ActionClientOptions& options,
    std::function<void(dmw::ActionClient&)> dispatch_fn,
    std::function<void(Error)> on_close_fail_pending);
DCLCPP_PUBLIC Result<bool> action_client_wait_for_server(const Entity& entity, WaitTimeout timeout);
DCLCPP_PUBLIC Result<void> action_client_check_admissible(const Entity& entity);
DCLCPP_PUBLIC Result<AdmissionLeaseHandle> action_client_admit_op(
    const Entity& entity, std::size_t measured_request_bytes, bool is_control,
    std::size_t current_pending_count);
DCLCPP_PUBLIC std::size_t action_client_response_backing_bytes(
    const Entity& entity, bool is_control) noexcept;
DCLCPP_PUBLIC Result<ActionClientNativeGuard> action_client_acquire_native(const Entity& entity);
DCLCPP_PUBLIC Result<ExecutorOpRegistration> action_client_prepare_op(
    const Entity& entity,
    const std::shared_ptr<FutureStateBase>& state,
    std::function<void()> on_cancel,
    std::function<void(Error)> on_executor_stop);
DCLCPP_PUBLIC void entity_wake_executor(const Entity& entity) noexcept;

DCLCPP_PUBLIC Result<std::shared_ptr<void>> node_create_action_server_backing(
    Node& node, const dmw::ActionType& type, std::string_view action_name,
    const dmw::ActionServerOptions& options,
    std::function<void(dmw::ActionServer&)> dispatch_fn,
    std::function<void(dmw::ActionServer&)> on_close_cleanup);
DCLCPP_PUBLIC Result<ActionServerNativeGuard> action_server_acquire_native(const Entity& entity);
DCLCPP_PUBLIC Result<GoalStorageLeaseHandle> action_server_reserve_goal_storage(
    const Entity& entity, std::size_t bytes);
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
