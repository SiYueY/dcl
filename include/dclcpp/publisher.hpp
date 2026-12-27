#pragma once

#include <dclcpp/dds.hpp>
#include <dclcpp/error.hpp>
#include <dclcpp/message.hpp>
#include <dclcpp/visibility.hpp>
#include <dclcpp/qos.hpp>

#include <cstddef>
#include <memory>
#include <string>
#include <utility>

namespace dclcpp {

template <class MessageType>
class Publisher {
public:
    using Message = typename MessageType::type;

    Publisher(const Publisher&) = delete;
    Publisher& operator=(const Publisher&) = delete;

    bool publish(const Message& message) {
        return dds::publish(
            context_, publisher_, dds::message_type_descriptor<MessageType>(), &message);
    }
    std::size_t get_subscriber_count() const { return dds::get_subscriber_count(publisher_); }
    QoS get_qos() const { return dds::get_qos(publisher_); }
    std::string get_topic_name() const { return dds::get_topic_name(publisher_); }
    void close() { dds::close_publisher(context_, publisher_); }

private:
    friend class Node;
    Publisher(std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Publisher> publisher)
    : context_(std::move(context)), publisher_(std::move(publisher)) {}
    std::weak_ptr<dds::Context> context_;
    std::shared_ptr<dds::Publisher> publisher_;
};

}  // namespace dclcpp
