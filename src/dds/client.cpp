#include "client.hpp"

#include "callback_scope.hpp"
#include "context.hpp"
#include "node.hpp"

#include <dclcpp/dds.hpp>

#include <utility>

namespace dds {

std::shared_ptr<Client> create_client(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Node>& node,
    const std::string& request_topic, const std::string& response_topic, const dclcpp::QoS& qos,
    std::size_t pending, dclcpp::Duration default_timeout,
    const dclcpp::MessageTypeDescriptor& request_type,
    const dclcpp::MessageTypeDescriptor& response_type,
    std::function<std::shared_ptr<void>(const void*)> response_copy) {
    auto ctx = context.lock();
    auto n = node.lock();
    if (!ctx || !n)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context or node is closed");
    ;
    return Client::create(
        ctx, n, request_topic, response_topic, qos, pending, default_timeout, request_type,
        response_type, std::move(response_copy));
}

bool wait_for_service(
    const std::weak_ptr<Context>&, const std::weak_ptr<Client>& client, dclcpp::Duration timeout) {
    auto c = client.lock();
    if (!c) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "client is closed");
    ;
    return c->wait_for_service(timeout);
}

bool service_is_ready(const std::weak_ptr<Client>& client) {
    auto c = client.lock();
    if (!c) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "client is closed");
    ;
    return c->service_is_ready();
}

std::string get_request_topic_name(const std::weak_ptr<Client>& client) {
    auto c = client.lock();
    if (!c) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "client is closed");
    ;
    return c->get_request_topic_name();
}

std::string get_response_topic_name(const std::weak_ptr<Client>& client) {
    auto c = client.lock();
    if (!c) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "client is closed");
    ;
    return c->get_response_topic_name();
}

std::shared_ptr<ResponseFutureState> async_send_request(
    const std::weak_ptr<Context>&, const std::weak_ptr<Client>& client, const void* request_value,
    std::optional<dclcpp::Duration> timeout) {
    auto c = client.lock();
    if (!c) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "client is closed");
    ;
    return c->async_send_request(request_value, timeout);
}

void close_client(const std::weak_ptr<Context>& context_w, const std::weak_ptr<Client>& client_w) {
    auto c = client_w.lock();
    if (!c) return;
    auto ctx = context_w.lock();
    if (!ctx) {
        c->close();
        return;
    }
    if (in_callback()) {
        throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "client close from callback");
        ;
    }
    MaintenanceScope scope(ctx, "Client::close", c->name());
    c->close();
}

}  // namespace dds
