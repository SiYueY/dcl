#include "qos.hpp"

namespace dclpy {

dclcpp::QoS PyQoS::to_dclcpp() const {
    if (reliability != 0 && reliability != 1) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter, "reliability must be BEST_EFFORT or RELIABLE");
    }
    if (durability != 0 && durability != 1) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter, "durability must be VOLATILE or TRANSIENT_LOCAL");
    }
    dclcpp::QoS qos;
    qos.reliability =
        reliability == 0 ? dclcpp::Reliability::BestEffort : dclcpp::Reliability::Reliable;
    qos.durability =
        durability == 0 ? dclcpp::Durability::Volatile : dclcpp::Durability::TransientLocal;
    qos.depth = depth;
    qos.max_samples = max_samples;
    qos.max_instances = max_instances;
    qos.max_samples_per_instance = max_samples_per_instance;
    qos.max_blocking_time = seconds_to_duration(max_blocking_time, true, "QoS.max_blocking_time");
    return qos;
}

PyQoS PyQoS::from_dclcpp(const dclcpp::QoS& qos) {
    PyQoS result;
    result.reliability = qos.reliability == dclcpp::Reliability::BestEffort ? 0 : 1;
    result.durability = qos.durability == dclcpp::Durability::TransientLocal ? 1 : 0;
    result.depth = qos.depth;
    result.max_samples = qos.max_samples;
    result.max_instances = qos.max_instances;
    result.max_samples_per_instance = qos.max_samples_per_instance;
    result.max_blocking_time = duration_to_seconds(qos.max_blocking_time);
    return result;
}

void bind_qos(pybind11::module_& module) {
    pybind11::class_<PyQoS>(module, "_QoS")
        .def(
            pybind11::init<int, int, int, int, int, int, double>(),
            pybind11::arg("reliability") = 1, pybind11::arg("durability") = 0,
            pybind11::arg("depth") = 10, pybind11::arg("max_samples") = 0,
            pybind11::arg("max_instances") = 0, pybind11::arg("max_samples_per_instance") = 0,
            pybind11::arg("max_blocking_time") = 0.0)
        .def_readonly("reliability", &PyQoS::reliability)
        .def_readonly("durability", &PyQoS::durability)
        .def_readonly("depth", &PyQoS::depth)
        .def_readonly("max_samples", &PyQoS::max_samples)
        .def_readonly("max_instances", &PyQoS::max_instances)
        .def_readonly("max_samples_per_instance", &PyQoS::max_samples_per_instance)
        .def_readonly("max_blocking_time", &PyQoS::max_blocking_time);
}

}  // namespace dclpy
