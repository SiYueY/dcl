#pragma once

#include <dclcpp/dds.hpp>
#include <dclcpp/error.hpp>
#include <dclcpp/visibility.hpp>
#include <dclcpp/qos.hpp>

#include <cstddef>
#include <memory>
#include <string>
#include <utility>

namespace dclcpp {

template <class MessageType>
class Subscriber {
public:
    using Message = typename MessageType::type;

    Subscriber(const Subscriber&) = delete;
    Subscriber& operator=(const Subscriber&) = delete;

    bool subscribe(Message& message, Duration timeout = Duration::zero()) {
        return dds::subscribe(context_, subscriber_, &message, timeout);
    }

    std::size_t get_publisher_count() const { return dds::get_publisher_count(subscriber_); }
    QoS get_qos() const { return dds::get_qos(subscriber_); }
    std::string get_topic_name() const { return dds::get_topic_name(subscriber_); }
    void close() { dds::close_subscriber(context_, subscriber_); }

private:
    friend class Node;
    Subscriber(std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Subscriber> subscriber)
    : context_(std::move(context)), subscriber_(std::move(subscriber)) {}
    std::weak_ptr<dds::Context> context_;
    std::shared_ptr<dds::Subscriber> subscriber_;
};

}  // namespace dclcpp
