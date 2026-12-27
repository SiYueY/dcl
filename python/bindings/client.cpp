#include "handles.hpp"
#include "translation.hpp"
#include "type_support.hpp"

#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace dclpy {

PyClient::PyClient(
    std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Client> client,
    const TypeFactoryVTable* request_type, const TypeFactoryVTable* response_type)
: context_(std::move(context)),
  client_(std::move(client)),
  request_type_(request_type),
  response_type_(response_type) {}

bool PyClient::wait_for_service(double timeout) {
    const dclcpp::Duration duration = seconds_to_duration(timeout, true, "timeout");
    pybind11::gil_scoped_release release;
    return dds::wait_for_service(context_, client_, duration);
}

bool PyClient::service_is_ready() const {
    pybind11::gil_scoped_release release;
    return dds::service_is_ready(client_);
}

std::string PyClient::get_request_topic_name() const {
    pybind11::gil_scoped_release release;
    return dds::get_request_topic_name(client_);
}

std::string PyClient::get_response_topic_name() const {
    pybind11::gil_scoped_release release;
    return dds::get_response_topic_name(client_);
}

std::shared_ptr<PyResponseFuture> PyClient::async_send_request(
    const pybind11::object& request, std::optional<double> timeout) {
    if (!request || request.is_none()) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "request must not be None");
    }
    std::optional<dclcpp::Duration> effective_timeout;
    if (timeout) {
        effective_timeout = seconds_to_duration(*timeout, false, "timeout");
    }
    OwnedSample sample(request_type_);
    if (!request_type_->copy_from_python(request.ptr(), sample.get())) {
        throw pybind11::error_already_set();
    }
    std::shared_ptr<dds::ResponseFutureState> state;
    {
        pybind11::gil_scoped_release release;
        state = dds::async_send_request(context_, client_, sample.get(), effective_timeout);
    }
    return std::make_shared<PyResponseFuture>(std::move(state), response_type_);
}

void PyClient::close() {
    pybind11::gil_scoped_release release;
    dds::close_client(context_, client_);
}

void bind_client(pybind11::module_& module) {
    pybind11::class_<PyClient, std::shared_ptr<PyClient>>(module, "_Client")
        .def("wait_for_service", &PyClient::wait_for_service, pybind11::arg("timeout"))
        .def("service_is_ready", &PyClient::service_is_ready)
        .def("get_request_topic_name", &PyClient::get_request_topic_name)
        .def("get_response_topic_name", &PyClient::get_response_topic_name)
        .def(
            "async_send_request", &PyClient::async_send_request, pybind11::arg("request"),
            pybind11::arg("timeout") = pybind11::none())
        .def("close", &PyClient::close);
}

}  // namespace dclpy
