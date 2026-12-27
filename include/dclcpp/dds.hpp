#pragma once

// Internal exported ABI declarations for typed public headers.
// Not a user API; must remain free of Fast DDS/Fast CDR types.

#include <dclcpp/error.hpp>
#include <dclcpp/message.hpp>
#include <dclcpp/qos.hpp>
#include <dclcpp/request_state.hpp>
#include <dclcpp/visibility.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace dds {

struct Context;
struct Node;
struct Executor;
struct Publisher;
struct Subscriber;
struct Client;
struct Server;
struct ResponseFutureState;

// ---- Context group (implemented by src/dds/context.cpp) ----
DCLCPP_PUBLIC std::shared_ptr<Context> create_context(
    std::optional<std::uint32_t> domain_id, std::string xml_path, std::string participant_profile);
DCLCPP_PUBLIC void shutdown_context(const std::shared_ptr<Context>& context);
DCLCPP_PUBLIC void shutdown_context_noexcept(const std::shared_ptr<Context>& context) noexcept;
DCLCPP_PUBLIC bool is_context_shutdown(const std::shared_ptr<Context>& context) noexcept;

// ---- Node group (implemented by src/dds/node.cpp) ----
DCLCPP_PUBLIC std::shared_ptr<Node> create_node(
    const std::shared_ptr<Context>& context, const std::string& name);
DCLCPP_PUBLIC void close_node(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Node>& node);

// ---- Executor group (implemented by src/dds/executor.cpp) ----
DCLCPP_PUBLIC std::shared_ptr<Executor> create_executor(const std::shared_ptr<Context>& context);
DCLCPP_PUBLIC void add_node_to_executor(
    const std::weak_ptr<Executor>& executor, const std::shared_ptr<Node>& node);
DCLCPP_PUBLIC void remove_node_from_executor(
    const std::weak_ptr<Executor>& executor, const std::shared_ptr<Node>& node);
DCLCPP_PUBLIC void spin_executor(const std::weak_ptr<Executor>& executor);
DCLCPP_PUBLIC bool spin_executor_once(
    const std::weak_ptr<Executor>& executor, ::dclcpp::Duration timeout);
DCLCPP_PUBLIC bool is_executor_stopped(const std::weak_ptr<Executor>& executor) noexcept;
DCLCPP_PUBLIC void request_executor_stop(const std::weak_ptr<Executor>& executor);
DCLCPP_PUBLIC void reset_executor_stop(const std::weak_ptr<Executor>& executor);
DCLCPP_PUBLIC void close_executor(const std::weak_ptr<Executor>& executor);
DCLCPP_PUBLIC bool is_executor_closed(const std::weak_ptr<Executor>& executor) noexcept;

// ---- Publisher group (implemented by src/dds/publisher.cpp) ----
DCLCPP_PUBLIC std::shared_ptr<Publisher> create_publisher(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Node>& node,
    const std::string& topic_name, const ::dclcpp::QoS& qos,
    const ::dclcpp::MessageTypeDescriptor& type);
DCLCPP_PUBLIC bool publish(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Publisher>& publisher,
    const ::dclcpp::MessageTypeDescriptor& type, const void* message);
DCLCPP_PUBLIC std::size_t get_subscriber_count(const std::weak_ptr<Publisher>& publisher);
DCLCPP_PUBLIC ::dclcpp::QoS get_qos(const std::weak_ptr<Publisher>& publisher);
DCLCPP_PUBLIC std::string get_topic_name(const std::weak_ptr<Publisher>& publisher);
DCLCPP_PUBLIC void close_publisher(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Publisher>& publisher);

// ---- Subscriber group (implemented by src/dds/subscriber.cpp) ----
DCLCPP_PUBLIC std::shared_ptr<Subscriber> create_subscriber(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Node>& node,
    const std::string& topic_name, const ::dclcpp::QoS& qos,
    const ::dclcpp::MessageTypeDescriptor& type, std::function<void(const void*)> callback);
DCLCPP_PUBLIC bool subscribe(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Subscriber>& subscriber,
    void* out_value, ::dclcpp::Duration timeout);
DCLCPP_PUBLIC std::size_t get_publisher_count(const std::weak_ptr<Subscriber>& subscriber);
DCLCPP_PUBLIC ::dclcpp::QoS get_qos(const std::weak_ptr<Subscriber>& subscriber);
DCLCPP_PUBLIC std::string get_topic_name(const std::weak_ptr<Subscriber>& subscriber);
DCLCPP_PUBLIC void close_subscriber(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Subscriber>& subscriber);

// ---- Client group (implemented by src/dds/client.cpp) ----
DCLCPP_PUBLIC std::shared_ptr<Client> create_client(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Node>& node,
    const std::string& request_topic, const std::string& response_topic, const ::dclcpp::QoS& qos,
    std::size_t pending, ::dclcpp::Duration default_timeout,
    const ::dclcpp::MessageTypeDescriptor& request_type,
    const ::dclcpp::MessageTypeDescriptor& response_type,
    std::function<std::shared_ptr<void>(const void*)> response_copy);
DCLCPP_PUBLIC bool wait_for_service(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Client>& client,
    ::dclcpp::Duration timeout);
DCLCPP_PUBLIC bool service_is_ready(const std::weak_ptr<Client>& client);
DCLCPP_PUBLIC std::string get_request_topic_name(const std::weak_ptr<Client>& client);
DCLCPP_PUBLIC std::string get_response_topic_name(const std::weak_ptr<Client>& client);
DCLCPP_PUBLIC std::shared_ptr<ResponseFutureState> async_send_request(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Client>& client,
    const void* request_value, std::optional<::dclcpp::Duration> timeout);
DCLCPP_PUBLIC void close_client(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Client>& client);

// ---- Server group (implemented by src/dds/server.cpp) ----
DCLCPP_PUBLIC std::shared_ptr<Server> create_server(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Node>& node,
    const std::string& request_topic, const std::string& response_topic, const ::dclcpp::QoS& qos,
    const ::dclcpp::MessageTypeDescriptor& request_type,
    const ::dclcpp::MessageTypeDescriptor& response_type,
    std::function<void(const void*, void*)> handler);
DCLCPP_PUBLIC std::string get_request_topic_name(const std::weak_ptr<Server>& server);
DCLCPP_PUBLIC std::string get_response_topic_name(const std::weak_ptr<Server>& server);
DCLCPP_PUBLIC void close_server(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Server>& server);

// ---- ResponseFuture group (implemented by src/dds/response_future.cpp) ----
DCLCPP_PUBLIC const void* get_response(const std::shared_ptr<ResponseFutureState>& state);
DCLCPP_PUBLIC bool wait_for_response(
    const std::shared_ptr<ResponseFutureState>& state, ::dclcpp::Duration wait);
DCLCPP_PUBLIC bool cancel_response(const std::shared_ptr<ResponseFutureState>& state);
DCLCPP_PUBLIC bool is_response_done(const std::shared_ptr<ResponseFutureState>& state) noexcept;
DCLCPP_PUBLIC ::dclcpp::RequestState get_response_state(
    const std::shared_ptr<ResponseFutureState>& state) noexcept;

}  // namespace dds
