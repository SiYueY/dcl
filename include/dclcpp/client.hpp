#pragma once

#include <dclcpp/dds.hpp>
#include <dclcpp/error.hpp>
#include <dclcpp/qos.hpp>
#include <dclcpp/request_state.hpp>
#include <dclcpp/visibility.hpp>

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace dclcpp {

template <class Response>
class ResponseFuture {
public:
    ResponseFuture(const ResponseFuture&) = default;
    ResponseFuture& operator=(const ResponseFuture&) = default;

    Response get() const { return *static_cast<const Response*>(dds::get_response(state_)); }
    bool wait_for(Duration wait) const { return dds::wait_for_response(state_, wait); }
    bool cancel() { return dds::cancel_response(state_); }
    bool done() const { return dds::is_response_done(state_); }
    RequestState state() const { return dds::get_response_state(state_); }

private:
    template <class, class>
    friend class Client;
    explicit ResponseFuture(std::shared_ptr<dds::ResponseFutureState> state)
    : state_(std::move(state)) {}
    std::shared_ptr<dds::ResponseFutureState> state_;
};

template <class RequestType, class ResponseType>
class Client {
public:
    using Request = typename RequestType::type;
    using Response = typename ResponseType::type;

    struct Options {
        QoS qos = QoS::reliable();
        std::size_t pending = 64;
        Duration default_timeout = std::chrono::seconds(1);
    };

    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    bool wait_for_service(Duration timeout) {
        return dds::wait_for_service(context_, client_, timeout);
    }
    bool service_is_ready() const { return dds::service_is_ready(client_); }
    std::string get_request_topic_name() const { return dds::get_request_topic_name(client_); }
    std::string get_response_topic_name() const { return dds::get_response_topic_name(client_); }
    ResponseFuture<Response> async_send_request(const Request& value) {
        return async_send_request_impl(value, std::nullopt);
    }
    ResponseFuture<Response> async_send_request(const Request& value, Duration timeout) {
        return async_send_request_impl(value, std::optional<Duration>(timeout));
    }
    void close() { dds::close_client(context_, client_); }

private:
    friend class Node;
    Client(std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Client> client)
    : context_(std::move(context)), client_(std::move(client)) {}
    ResponseFuture<Response> async_send_request_impl(
        const Request& value, std::optional<Duration> timeout) {
        return ResponseFuture<Response>(
            dds::async_send_request(context_, client_, &value, timeout));
    }
    std::weak_ptr<dds::Context> context_;
    std::shared_ptr<dds::Client> client_;
};

}  // namespace dclcpp
