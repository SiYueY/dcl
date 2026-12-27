#include "server.hpp"

#include "callback_scope.hpp"
#include "context.hpp"
#include "node.hpp"

#include <dclcpp/dds.hpp>

#include <utility>

namespace dds {

std::shared_ptr<Server> create_server(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Node>& node,
    const std::string& request_topic, const std::string& response_topic, const dclcpp::QoS& qos,
    const dclcpp::MessageTypeDescriptor& request_type,
    const dclcpp::MessageTypeDescriptor& response_type,
    std::function<void(const void*, void*)> handler) {
    auto ctx = context.lock();
    auto n = node.lock();
    if (!ctx || !n)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context or node is closed");
    ;
    return Server::create(
        ctx, n, request_topic, response_topic, qos, request_type, response_type,
        std::move(handler));
}

std::string get_request_topic_name(const std::weak_ptr<Server>& server) {
    auto s = server.lock();
    if (!s) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "server is closed");
    ;
    return s->get_request_topic_name();
}

std::string get_response_topic_name(const std::weak_ptr<Server>& server) {
    auto s = server.lock();
    if (!s) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "server is closed");
    ;
    return s->get_response_topic_name();
}

void close_server(const std::weak_ptr<Context>& context_w, const std::weak_ptr<Server>& server_w) {
    auto s = server_w.lock();
    if (!s) return;
    auto ctx = context_w.lock();
    if (!ctx) {
        s->close();
        return;
    }
    if (in_callback()) {
        throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "server close from callback");
        ;
    }
    MaintenanceScope scope(ctx, "Server::close", s->name());
    s->close();
}

}  // namespace dds
