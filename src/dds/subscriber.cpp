#include "close_handle.hpp"
#include "context.hpp"
#include "node.hpp"
#include "subscriber.hpp"

#include <dclcpp/dds.hpp>

#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace dds {

std::shared_ptr<Subscriber> create_subscriber(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Node>& node,
    const std::string& topic_name, const dclcpp::QoS& qos,
    const dclcpp::MessageTypeDescriptor& type, std::function<void(const void*)> callback) {
    auto ctx = context.lock();
    auto n = node.lock();
    if (!ctx || !n)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context or node is closed");
    ;
    return Subscriber::create(ctx, n, topic_name, qos, type, std::move(callback));
}

bool subscribe(
    const std::weak_ptr<Context>&, const std::weak_ptr<Subscriber>& subscriber, void* out_value,
    dclcpp::Duration timeout) {
    auto s = subscriber.lock();
    if (!s) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "object is closed");
    ;
    return s->subscribe(out_value, timeout);
}

std::size_t get_publisher_count(const std::weak_ptr<Subscriber>& subscriber) {
    auto s = subscriber.lock();
    if (!s) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "object is closed");
    ;
    return s->get_publisher_count();
}

dclcpp::QoS get_qos(const std::weak_ptr<Subscriber>& subscriber) {
    auto s = subscriber.lock();
    if (!s) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "object is closed");
    ;
    return s->get_qos();
}

std::string get_topic_name(const std::weak_ptr<Subscriber>& subscriber) {
    auto s = subscriber.lock();
    if (!s) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "object is closed");
    ;
    return s->get_topic_name();
}

void close_subscriber(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Subscriber>& subscriber) {
    close_handle(context, subscriber, "Subscriber::close", [&] {
        auto s = subscriber.lock();
        s->close();
    });
}

}  // namespace dds
