#include "callback_bridge.hpp"
#include "handles.hpp"
#include "translation.hpp"
#include "type_support.hpp"

#include <memory>
#include <string>
#include <utility>

namespace dclpy {

PySubscriber::PySubscriber(
    std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Subscriber> subscriber,
    const TypeFactoryVTable* type, std::uint64_t callback_token)
: context_(std::move(context)),
  subscriber_(std::move(subscriber)),
  type_(type),
  callback_token_(callback_token) {}

PySubscriber::~PySubscriber() { release_callback(); }

void PySubscriber::release_callback() noexcept {
    if (callback_token_ == 0) return;
    const std::uint64_t token = callback_token_;
    callback_token_ = 0;
    unregister_callback(token);
}

bool PySubscriber::subscribe(const pybind11::object& message, double timeout) {
    if (!message || message.is_none()) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "message must not be None");
    }
    const dclcpp::Duration duration = seconds_to_duration(timeout, true, "timeout");
    OwnedSample sample(type_);
    bool ready = false;
    {
        pybind11::gil_scoped_release release;
        ready = dds::subscribe(context_, subscriber_, sample.get(), duration);
    }
    if (!ready) return false;
    if (!type_->copy_to_python(sample.get(), message.ptr())) {
        throw pybind11::error_already_set();
    }
    return true;
}

std::size_t PySubscriber::get_publisher_count() const {
    pybind11::gil_scoped_release release;
    return dds::get_publisher_count(subscriber_);
}

PyQoS PySubscriber::get_qos() const {
    dclcpp::QoS qos;
    {
        pybind11::gil_scoped_release release;
        qos = dds::get_qos(subscriber_);
    }
    return PyQoS::from_dclcpp(qos);
}

std::string PySubscriber::get_topic_name() const {
    pybind11::gil_scoped_release release;
    return dds::get_topic_name(subscriber_);
}

void PySubscriber::close() {
    {
        pybind11::gil_scoped_release release;
        dds::close_subscriber(context_, subscriber_);
    }
    release_callback();
}

void bind_subscriber(pybind11::module_& module) {
    pybind11::class_<PySubscriber, std::shared_ptr<PySubscriber>>(module, "_Subscriber")
        .def(
            "subscribe", &PySubscriber::subscribe, pybind11::arg("message"),
            pybind11::arg("timeout") = 0.0)
        .def("get_publisher_count", &PySubscriber::get_publisher_count)
        .def("get_qos", &PySubscriber::get_qos)
        .def("get_topic_name", &PySubscriber::get_topic_name)
        .def("close", &PySubscriber::close);
}

}  // namespace dclpy
