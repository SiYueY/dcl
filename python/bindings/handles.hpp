#pragma once

#include "qos.hpp"
#include "type_support.hpp"

#include <dclcpp/dds.hpp>

#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace dclpy {

class PyNode;
class PyExecutor;
class PyPublisher;
class PySubscriber;
class PyClient;
class PyServer;
class PyResponseFuture;

class PyContext : public std::enable_shared_from_this<PyContext> {
public:
    explicit PyContext(std::shared_ptr<dds::Context> context);
    ~PyContext();

    const std::shared_ptr<dds::Context>& context() const noexcept { return context_; }
    std::shared_ptr<PyNode> create_node(std::string name);
    void shutdown();
    bool is_shutdown() const noexcept;

private:
    std::shared_ptr<dds::Context> context_;
};

class PyNode {
public:
    PyNode(std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Node> node, std::string name);

    const std::shared_ptr<dds::Node>& handle() const noexcept { return node_; }
    const std::weak_ptr<dds::Context>& context() const noexcept { return context_; }
    const std::string& name() const noexcept { return name_; }

    std::shared_ptr<PyPublisher> create_publisher(
        const pybind11::object& message_type, const std::string& topic_name, const PyQoS& qos);
    std::shared_ptr<PySubscriber> create_subscriber(
        const pybind11::object& message_type, const std::string& topic_name, const PyQoS& qos,
        pybind11::object callback);
    std::shared_ptr<PyClient> create_client(
        const pybind11::object& request_type, const pybind11::object& response_type,
        const std::string& request_topic, const std::string& response_topic, const PyQoS& qos,
        std::size_t pending, double default_timeout);
    std::shared_ptr<PyServer> create_server(
        const pybind11::object& request_type, const pybind11::object& response_type,
        const std::string& request_topic, const std::string& response_topic,
        pybind11::object handler, const PyQoS& qos);
    void close();

private:
    std::weak_ptr<dds::Context> context_;
    std::shared_ptr<dds::Node> node_;
    std::string name_;
};

class PyExecutor : public std::enable_shared_from_this<PyExecutor> {
public:
    explicit PyExecutor(const std::shared_ptr<PyContext>& context);

    void add_node(const std::shared_ptr<PyNode>& node);
    void remove_node(const std::shared_ptr<PyNode>& node);
    void spin();
    void spin_once(std::optional<double> timeout);
    bool is_stopped() const noexcept;
    void request_stop();
    void reset_stop();
    void close();
    bool is_closed() const noexcept;

private:
    void handle_python_signals();

    std::shared_ptr<dds::Context> context_;
    std::weak_ptr<dds::Executor> executor_;
};

class PyPublisher {
public:
    PyPublisher(
        std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Publisher> publisher,
        const TypeFactoryVTable* type);

    bool publish(const pybind11::object& message);
    std::size_t get_subscriber_count() const;
    PyQoS get_qos() const;
    std::string get_topic_name() const;
    void close();

private:
    std::weak_ptr<dds::Context> context_;
    std::shared_ptr<dds::Publisher> publisher_;
    const TypeFactoryVTable* type_;
};

class PySubscriber {
public:
    PySubscriber(
        std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Subscriber> subscriber,
        const TypeFactoryVTable* type, std::uint64_t callback_token);
    ~PySubscriber();

    bool subscribe(const pybind11::object& message, double timeout);
    std::size_t get_publisher_count() const;
    PyQoS get_qos() const;
    std::string get_topic_name() const;
    void close();

private:
    void release_callback() noexcept;

    std::weak_ptr<dds::Context> context_;
    std::shared_ptr<dds::Subscriber> subscriber_;
    const TypeFactoryVTable* type_;
    std::uint64_t callback_token_ = 0;
};

class PyClient {
public:
    PyClient(
        std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Client> client,
        const TypeFactoryVTable* request_type, const TypeFactoryVTable* response_type);

    bool wait_for_service(double timeout);
    bool service_is_ready() const;
    std::string get_request_topic_name() const;
    std::string get_response_topic_name() const;
    std::shared_ptr<PyResponseFuture> async_send_request(
        const pybind11::object& request, std::optional<double> timeout);
    void close();

private:
    std::weak_ptr<dds::Context> context_;
    std::shared_ptr<dds::Client> client_;
    const TypeFactoryVTable* request_type_;
    const TypeFactoryVTable* response_type_;
};

class PyServer {
public:
    PyServer(
        std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Server> server,
        std::uint64_t callback_token);
    ~PyServer();

    std::string get_request_topic_name() const;
    std::string get_response_topic_name() const;
    void close();

private:
    void release_callback() noexcept;

    std::weak_ptr<dds::Context> context_;
    std::shared_ptr<dds::Server> server_;
    std::uint64_t callback_token_ = 0;
};

class PyResponseFuture {
public:
    PyResponseFuture(
        std::shared_ptr<dds::ResponseFutureState> state, const TypeFactoryVTable* response_type);

    pybind11::object result() const;
    bool wait_for(double timeout) const;
    bool cancel() const;
    bool done() const;
    int state() const noexcept;

private:
    std::shared_ptr<dds::ResponseFutureState> state_;
    const TypeFactoryVTable* response_type_;
};

void bind_context(pybind11::module_& module);
void bind_node(pybind11::module_& module);
void bind_executor(pybind11::module_& module);
void bind_publisher(pybind11::module_& module);
void bind_subscriber(pybind11::module_& module);
void bind_client(pybind11::module_& module);
void bind_server(pybind11::module_& module);
void bind_response_future(pybind11::module_& module);

}  // namespace dclpy
