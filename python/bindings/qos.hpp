#pragma once

#include "translation.hpp"

#include <pybind11/pybind11.h>

namespace dclpy {

struct PyQoS {
    int reliability = 1;
    int durability = 0;
    int depth = 10;
    int max_samples = 0;
    int max_instances = 0;
    int max_samples_per_instance = 0;
    double max_blocking_time = 0.0;

    dclcpp::QoS to_dclcpp() const;
    static PyQoS from_dclcpp(const dclcpp::QoS& qos);
};

void bind_qos(pybind11::module_& module);

}  // namespace dclpy
