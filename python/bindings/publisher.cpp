#include "handles.hpp"
#include "translation.hpp"
#include "type_support.hpp"

#include <memory>
#include <string>
#include <utility>

namespace dclpy {

PyPublisher::PyPublisher(
    std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Publisher> publisher,
    const TypeFactoryVTable* type)
: context_(std::move(context)), publisher_(std::move(publisher)), type_(type) {}

bool PyPublisher::publish(const pybind11::object& message) {
    if (!message || message.is_none()) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "message must not be None");
    }
    OwnedSample sample(type_);
    if (!type_->copy_from_python(message.ptr(), sample.get())) {
        throw pybind11::error_already_set();
    }
    pybind11::gil_scoped_release release;
    return dds::publish(context_, publisher_, type_->descriptor, sample.get());
}

std::size_t PyPublisher::get_subscriber_count() const {
    pybind11::gil_scoped_release release;
    return dds::get_subscriber_count(publisher_);
}

PyQoS PyPublisher::get_qos() const {
    dclcpp::QoS qos;
    {
        pybind11::gil_scoped_release release;
        qos = dds::get_qos(publisher_);
    }
    return PyQoS::from_dclcpp(qos);
}

std::string PyPublisher::get_topic_name() const {
    pybind11::gil_scoped_release release;
    return dds::get_topic_name(publisher_);
}

void PyPublisher::close() {
    pybind11::gil_scoped_release release;
    dds::close_publisher(context_, publisher_);
}

void bind_publisher(pybind11::module_& module) {
    pybind11::class_<PyPublisher, std::shared_ptr<PyPublisher>>(module, "_Publisher")
        .def("publish", &PyPublisher::publish, pybind11::arg("message"))
        .def("get_subscriber_count", &PyPublisher::get_subscriber_count)
        .def("get_qos", &PyPublisher::get_qos)
        .def("get_topic_name", &PyPublisher::get_topic_name)
        .def("close", &PyPublisher::close);
}

}  // namespace dclpy
