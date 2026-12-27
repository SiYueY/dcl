#include "close_handle.hpp"
#include "context.hpp"
#include "node.hpp"
#include "publisher.hpp"

#include <dclcpp/dds.hpp>

#include <memory>
#include <string>
#include <utility>

namespace dds {

std::shared_ptr<Publisher> create_publisher(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Node>& node,
    const std::string& topic_name, const dclcpp::QoS& qos,
    const dclcpp::MessageTypeDescriptor& type) {
    auto ctx = context.lock();
    auto n = node.lock();
    if (!ctx || !n)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context or node is closed");
    ;
    return Publisher::create(ctx, n, topic_name, qos, type);
}

bool publish(
    const std::weak_ptr<Context>&, const std::weak_ptr<Publisher>& publisher,
    const dclcpp::MessageTypeDescriptor&, const void* value) {
    auto p = publisher.lock();
    if (!p) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "object is closed");
    ;
    return p->publish(value);
}

std::size_t get_subscriber_count(const std::weak_ptr<Publisher>& publisher) {
    auto p = publisher.lock();
    if (!p) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "object is closed");
    ;
    return p->get_subscriber_count();
}

dclcpp::QoS get_qos(const std::weak_ptr<Publisher>& publisher) {
    auto p = publisher.lock();
    if (!p) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "object is closed");
    ;
    return p->get_qos();
}

std::string get_topic_name(const std::weak_ptr<Publisher>& publisher) {
    auto p = publisher.lock();
    if (!p) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "object is closed");
    ;
    return p->get_topic_name();
}

void close_publisher(
    const std::weak_ptr<Context>& context, const std::weak_ptr<Publisher>& publisher) {
    close_handle(context, publisher, "Publisher::close", [&] {
        auto p = publisher.lock();
        p->close();
    });
}

}  // namespace dds
