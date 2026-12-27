#pragma once

#include <dclcpp/dds.hpp>

#include <pybind11/pybind11.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

namespace dclpy {

inline dclcpp::Duration seconds_to_duration(double seconds, bool allow_zero, const char* name) {
    if (!std::isfinite(seconds)) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, std::string(name) + " must be finite");
    }
    if (seconds < 0.0 || (!allow_zero && seconds == 0.0)) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter,
            std::string(name) + (allow_zero ? " must be non-negative" : " must be positive"));
    }
    const long double nanoseconds = static_cast<long double>(seconds) * 1.0e9L;
    if (nanoseconds > static_cast<long double>(std::numeric_limits<std::int64_t>::max())) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, std::string(name) + " is too large");
    }
    const auto count = static_cast<std::int64_t>(std::llround(nanoseconds));
    return dclcpp::Duration(count);
}

inline double duration_to_seconds(dclcpp::Duration duration) noexcept {
    return static_cast<double>(duration.count()) / 1.0e9;
}

inline std::string consume_python_error() {
    PyObject* type = nullptr;
    PyObject* value = nullptr;
    PyObject* trace = nullptr;
    PyErr_Fetch(&type, &value, &trace);
    if (!type && !value) return "python error";
    PyObject* object = value ? value : type;
    PyObject* text = PyObject_Str(object);
    std::string message = "python error";
    if (text) {
        try {
            message = pybind11::cast<std::string>(pybind11::handle(text));
        } catch (...) {
            message = "python error";
        }
        Py_DECREF(text);
    }
    Py_XDECREF(type);
    Py_XDECREF(value);
    Py_XDECREF(trace);
    return message;
}

}  // namespace dclpy
