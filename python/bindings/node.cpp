#include "callback_bridge.hpp"
#include "handles.hpp"
#include "translation.hpp"
#include "type_support.hpp"

#include <memory>
#include <string>
#include <utility>

namespace dclpy {

PyNode::PyNode(
    std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Node> node, std::string name)
: context_(std::move(context)), node_(std::move(node)), name_(std::move(name)) {}

std::shared_ptr<PyPublisher> PyNode::create_publisher(
    const pybind11::object& message_type, const std::string& topic_name, const PyQoS& qos) {
    const TypeFactoryVTable* type = resolve_type_factory(message_type);
    const dclcpp::QoS cpp_qos = qos.to_dclcpp();
    std::weak_ptr<dds::Node> weak_node = node_;
    std::shared_ptr<dds::Publisher> publisher;
    {
        pybind11::gil_scoped_release release;
        publisher =
            dds::create_publisher(context_, weak_node, topic_name, cpp_qos, type->descriptor);
    }
    return std::make_shared<PyPublisher>(context_, std::move(publisher), type);
}

std::shared_ptr<PySubscriber> PyNode::create_subscriber(
    const pybind11::object& message_type, const std::string& topic_name, const PyQoS& qos,
    pybind11::object callback) {
    const TypeFactoryVTable* type = resolve_type_factory(message_type);
    const dclcpp::QoS cpp_qos = qos.to_dclcpp();
    std::uint64_t token = 0;
    std::function<void(const void*)> adapter;
    if (!callback.is_none()) {
        token = register_callback(callback);
        adapter = [token, type](const void* sample) {
            invoke_subscriber_callback(token, type, sample);
        };
    }
    try {
        std::weak_ptr<dds::Node> weak_node = node_;
        std::shared_ptr<dds::Subscriber> subscriber;
        {
            pybind11::gil_scoped_release release;
            subscriber = dds::create_subscriber(
                context_, weak_node, topic_name, cpp_qos, type->descriptor, std::move(adapter));
        }
        return std::make_shared<PySubscriber>(context_, std::move(subscriber), type, token);
    } catch (...) {
        if (token != 0) unregister_callback(token);
        throw;
    }
}

std::shared_ptr<PyClient> PyNode::create_client(
    const pybind11::object& request_type, const pybind11::object& response_type,
    const std::string& request_topic, const std::string& response_topic, const PyQoS& qos,
    std::size_t pending, double default_timeout) {
    const TypeFactoryVTable* request = resolve_type_factory(request_type);
    const TypeFactoryVTable* response = resolve_type_factory(response_type);
    const dclcpp::QoS cpp_qos = qos.to_dclcpp();
    const dclcpp::Duration timeout = seconds_to_duration(default_timeout, false, "default_timeout");
    auto response_copy = [response](const void* data) -> std::shared_ptr<void> {
        void* copy = response->clone_sample(data);
        if (!copy) return {};
        return std::shared_ptr<void>(
            copy, [response](void* sample) noexcept { response->destroy_sample(sample); });
    };
    std::weak_ptr<dds::Node> weak_node = node_;
    std::shared_ptr<dds::Client> client;
    {
        pybind11::gil_scoped_release release;
        client = dds::create_client(
            context_, weak_node, request_topic, response_topic, cpp_qos, pending, timeout,
            request->descriptor, response->descriptor, std::move(response_copy));
    }
    return std::make_shared<PyClient>(context_, std::move(client), request, response);
}

std::shared_ptr<PyServer> PyNode::create_server(
    const pybind11::object& request_type, const pybind11::object& response_type,
    const std::string& request_topic, const std::string& response_topic, pybind11::object handler,
    const PyQoS& qos) {
    const TypeFactoryVTable* request = resolve_type_factory(request_type);
    const TypeFactoryVTable* response = resolve_type_factory(response_type);
    if (handler.is_none()) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "server handler is required");
    }
    const dclcpp::QoS cpp_qos = qos.to_dclcpp();
    const std::uint64_t token = register_callback(handler);
    auto adapter = [token, request, response](const void* request_data, void* response_data) {
        invoke_server_handler(token, request, response, request_data, response_data);
    };
    try {
        std::weak_ptr<dds::Node> weak_node = node_;
        std::shared_ptr<dds::Server> server;
        {
            pybind11::gil_scoped_release release;
            server = dds::create_server(
                context_, weak_node, request_topic, response_topic, cpp_qos, request->descriptor,
                response->descriptor, std::move(adapter));
        }
        return std::make_shared<PyServer>(context_, std::move(server), token);
    } catch (...) {
        unregister_callback(token);
        throw;
    }
}

void PyNode::close() {
    pybind11::gil_scoped_release release;
    std::weak_ptr<dds::Node> weak_node = node_;
    dds::close_node(context_, weak_node);
}

void bind_node(pybind11::module_& module) {
    pybind11::class_<PyNode, std::shared_ptr<PyNode>>(module, "_Node")
        .def("name", &PyNode::name, pybind11::return_value_policy::reference_internal)
        .def(
            "create_publisher", &PyNode::create_publisher, pybind11::arg("message_type"),
            pybind11::arg("topic_name"), pybind11::arg("qos"))
        .def(
            "create_subscriber", &PyNode::create_subscriber, pybind11::arg("message_type"),
            pybind11::arg("topic_name"), pybind11::arg("qos"),
            pybind11::arg("callback") = pybind11::none())
        .def(
            "create_client", &PyNode::create_client, pybind11::arg("request_type"),
            pybind11::arg("response_type"), pybind11::arg("request_topic"),
            pybind11::arg("response_topic"), pybind11::arg("qos"), pybind11::arg("pending"),
            pybind11::arg("default_timeout"))
        .def(
            "create_server", &PyNode::create_server, pybind11::arg("request_type"),
            pybind11::arg("response_type"), pybind11::arg("request_topic"),
            pybind11::arg("response_topic"), pybind11::arg("handler"), pybind11::arg("qos"))
        .def("close", &PyNode::close);
}

}  // namespace dclpy
