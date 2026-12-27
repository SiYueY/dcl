#pragma once

#include <dclcpp/client.hpp>
#include <dclcpp/dds.hpp>
#include <dclcpp/error.hpp>
#include <dclcpp/message.hpp>
#include <dclcpp/publisher.hpp>
#include <dclcpp/qos.hpp>
#include <dclcpp/server.hpp>
#include <dclcpp/subscriber.hpp>
#include <dclcpp/visibility.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace dclcpp {

class DCLCPP_PUBLIC Node {
public:
    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;
    const std::string& get_name() const noexcept { return name_; }

    template <class MessageType>
    std::shared_ptr<Publisher<MessageType>> create_publisher(
        std::string topic_name, QoS qos = QoS::reliable()) {
        auto publisher = dds::create_publisher(
            context_, node_, topic_name, qos, dds::message_type_descriptor<MessageType>());
        return std::shared_ptr<Publisher<MessageType>>(
            new Publisher<MessageType>(context_, publisher));
    }

    template <class MessageType>
    std::shared_ptr<Subscriber<MessageType>> create_subscriber(std::string topic_name, QoS qos) {
        auto subscriber = dds::create_subscriber(
            context_, node_, topic_name, qos, dds::message_type_descriptor<MessageType>(),
            std::function<void(const void*)>{});
        return std::shared_ptr<Subscriber<MessageType>>(
            new Subscriber<MessageType>(context_, subscriber));
    }

    template <class MessageType>
    std::shared_ptr<Subscriber<MessageType>> create_subscriber(
        std::string topic_name, QoS qos,
        std::function<void(const typename MessageType::type&)> callback) {
        if (!callback) {
            throw Error(
                ErrorCode::BadParameter,
                "Node::create_subscriber(" + topic_name + "): empty callback");
        }
        using Message = typename MessageType::type;
        auto adapter = [cb = std::move(callback)](const void* data) {
            cb(*static_cast<const Message*>(data));
        };
        auto subscriber = dds::create_subscriber(
            context_, node_, topic_name, qos, dds::message_type_descriptor<MessageType>(),
            std::move(adapter));
        return std::shared_ptr<Subscriber<MessageType>>(
            new Subscriber<MessageType>(context_, subscriber));
    }

    template <class RequestType, class ResponseType>
    std::shared_ptr<Client<RequestType, ResponseType>> create_client(
        std::string request_topic, std::string response_topic,
        typename Client<RequestType, ResponseType>::Options options = {}) {
        using Response = typename ResponseType::type;
        auto copy_response = [](const void* data) -> std::shared_ptr<void> {
            auto copy = std::make_shared<Response>(*static_cast<const Response*>(data));
            return std::shared_ptr<void>(std::move(copy));
        };
        auto client = dds::create_client(
            context_, node_, request_topic, response_topic, options.qos, options.pending,
            options.default_timeout, dds::message_type_descriptor<RequestType>(),
            dds::message_type_descriptor<ResponseType>(), std::move(copy_response));
        return std::shared_ptr<Client<RequestType, ResponseType>>(
            new Client<RequestType, ResponseType>(context_, client));
    }

    template <class RequestType, class ResponseType>
    std::shared_ptr<Server<RequestType, ResponseType>> create_server(
        std::string request_topic, std::string response_topic,
        std::function<typename ResponseType::type(const typename RequestType::type&)> handler,
        QoS qos = QoS::reliable()) {
        using Request = typename RequestType::type;
        using Response = typename ResponseType::type;
        if (!handler) {
            throw Error(
                ErrorCode::BadParameter,
                "Node::create_server(" + request_topic + "): empty handler");
        }
        auto adapter = [h = std::move(handler)](const void* request_data, void* response_data) {
            const auto& request = *static_cast<const Request*>(request_data);
            Response response = h(request);
            *static_cast<Response*>(response_data) = std::move(response);
        };
        auto server = dds::create_server(
            context_, node_, request_topic, response_topic, qos,
            dds::message_type_descriptor<RequestType>(),
            dds::message_type_descriptor<ResponseType>(), std::move(adapter));
        return std::shared_ptr<Server<RequestType, ResponseType>>(
            new Server<RequestType, ResponseType>(context_, server));
    }

    void close() { dds::close_node(context_, node_); }

private:
    friend class Context;
    friend class Executor;

    Node(std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Node> node, std::string name)
    : context_(std::move(context)), node_(std::move(node)), name_(std::move(name)) {}
    std::weak_ptr<dds::Context> context_;
    std::shared_ptr<dds::Node> node_;
    std::string name_;
};

}  // namespace dclcpp
