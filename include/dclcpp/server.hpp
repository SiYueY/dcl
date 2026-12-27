#pragma once

#include <dclcpp/dds.hpp>
#include <dclcpp/error.hpp>
#include <dclcpp/visibility.hpp>

#include <memory>
#include <string>
#include <utility>

namespace dclcpp {

template <class RequestType, class ResponseType>
class Server {
public:
    using Request = typename RequestType::type;
    using Response = typename ResponseType::type;

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;
    std::string get_request_topic_name() const { return dds::get_request_topic_name(server_); }
    std::string get_response_topic_name() const { return dds::get_response_topic_name(server_); }
    void close() { dds::close_server(context_, server_); }

private:
    friend class Node;
    Server(std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Server> server)
    : context_(std::move(context)), server_(std::move(server)) {}
    std::weak_ptr<dds::Context> context_;
    std::shared_ptr<dds::Server> server_;
};

}  // namespace dclcpp
