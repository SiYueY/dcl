#pragma once

#include "translation.hpp"

#include "type_support.hpp"

#include <pybind11/pybind11.h>

#include <atomic>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace dclpy {

inline pybind11::dict callback_registry() {
    return pybind11::module_::import("dclpy._dclpy").attr("_callbacks").cast<pybind11::dict>();
}

inline std::uint64_t register_callback(const pybind11::handle& callback) {
    if (!PyCallable_Check(callback.ptr())) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "callback must be callable");
    }
    static std::atomic<std::uint64_t> next_token{1};
    const std::uint64_t token = next_token.fetch_add(1, std::memory_order_relaxed);
    pybind11::dict registry = callback_registry();
    registry[pybind11::int_(token)] = callback;
    return token;
}

inline void unregister_callback(std::uint64_t token) noexcept {
    try {
        pybind11::dict registry = callback_registry();
        (void)registry.attr("pop")(pybind11::int_(token), pybind11::none());
    } catch (...) {
        PyErr_Clear();
    }
}

inline pybind11::object lookup_callback(std::uint64_t token) {
    pybind11::dict registry = callback_registry();
    pybind11::int_ key(token);
    PyObject* found = PyDict_GetItem(registry.ptr(), key.ptr());
    if (!found) return {};
    return pybind11::reinterpret_borrow<pybind11::object>(found);
}

inline void invoke_subscriber_callback(
    std::uint64_t token, const TypeFactoryVTable* type, const void* sample) {
    pybind11::gil_scoped_acquire gil;
    pybind11::object callback = lookup_callback(token);
    if (!callback) return;
    PyObject* raw = type->to_python(sample);
    if (!raw) {
        const std::string detail = consume_python_error();
        throw std::runtime_error("python message conversion failed: " + detail);
    }
    pybind11::object message = pybind11::reinterpret_steal<pybind11::object>(raw);
    try {
        callback(message);
    } catch (pybind11::error_already_set& error) {
        const std::string detail = error.what();
        throw std::runtime_error("python subscriber callback exception: " + detail);
    } catch (const std::exception& error) {
        throw std::runtime_error(
            std::string("python subscriber callback exception: ") + error.what());
    } catch (...) {
        throw std::runtime_error("python subscriber callback exception: unknown");
    }
}

inline void invoke_server_handler(
    std::uint64_t token, const TypeFactoryVTable* request_type,
    const TypeFactoryVTable* response_type, const void* request, void* response) {
    pybind11::gil_scoped_acquire gil;
    pybind11::object callback = lookup_callback(token);
    if (!callback) throw std::runtime_error("python server handler is missing");
    PyObject* raw_request = request_type->to_python(request);
    if (!raw_request) {
        const std::string detail = consume_python_error();
        throw std::runtime_error("python request conversion failed: " + detail);
    }
    pybind11::object request_object = pybind11::reinterpret_steal<pybind11::object>(raw_request);
    pybind11::object result;
    try {
        result = callback(request_object);
    } catch (pybind11::error_already_set& error) {
        const std::string detail = error.what();
        throw std::runtime_error("python server handler exception: " + detail);
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string("python server handler exception: ") + error.what());
    } catch (...) {
        throw std::runtime_error("python server handler exception: unknown");
    }
    if (!response_type->copy_from_python(result.ptr(), response)) {
        const std::string detail = consume_python_error();
        throw std::runtime_error("python server response conversion failed: " + detail);
    }
}

}  // namespace dclpy
