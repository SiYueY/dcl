#include "handles.hpp"
#include "translation.hpp"

#include <chrono>
#include <memory>
#include <utility>

namespace dclpy {

PyExecutor::PyExecutor(const std::shared_ptr<PyContext>& context) {
    if (!context) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "context must not be null");
    }
    context_ = context->context();
    pybind11::gil_scoped_release release;
    executor_ = dds::create_executor(context_);
}

void PyExecutor::add_node(const std::shared_ptr<PyNode>& node) {
    if (!node) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "node must not be null");
    }
    pybind11::gil_scoped_release release;
    dds::add_node_to_executor(executor_, node->handle());
}

void PyExecutor::remove_node(const std::shared_ptr<PyNode>& node) {
    if (!node) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "node must not be null");
    }
    pybind11::gil_scoped_release release;
    dds::remove_node_from_executor(executor_, node->handle());
}

void PyExecutor::handle_python_signals() {
    if (PyErr_CheckSignals() == 0) return;
    pybind11::error_already_set signal_error;
    try {
        pybind11::gil_scoped_release release;
        dds::request_executor_stop(executor_);
    } catch (...) {
    }
    throw signal_error;
}

void PyExecutor::spin() {
    for (;;) {
        if (dds::is_executor_stopped(executor_)) break;
        {
            pybind11::gil_scoped_release release;
            dds::spin_executor_once(executor_, std::chrono::milliseconds(100));
        }
        handle_python_signals();
        if (dds::is_executor_stopped(executor_)) break;
    }
}

void PyExecutor::spin_once(std::optional<double> timeout) {
    handle_python_signals();
    if (timeout) {
        const dclcpp::Duration duration = seconds_to_duration(*timeout, true, "timeout_sec");
        {
            pybind11::gil_scoped_release release;
            (void)dds::spin_executor_once(executor_, duration);
        }
        handle_python_signals();
        return;
    }
    for (;;) {
        if (dds::is_executor_stopped(executor_) || dds::is_executor_closed(executor_)) return;
        bool progress = false;
        {
            pybind11::gil_scoped_release release;
            progress = dds::spin_executor_once(executor_, std::chrono::milliseconds(50));
        }
        handle_python_signals();
        if (progress) return;
    }
}

bool PyExecutor::is_stopped() const noexcept { return dds::is_executor_stopped(executor_); }

void PyExecutor::request_stop() {
    pybind11::gil_scoped_release release;
    dds::request_executor_stop(executor_);
}

void PyExecutor::reset_stop() {
    pybind11::gil_scoped_release release;
    dds::reset_executor_stop(executor_);
}

void PyExecutor::close() {
    pybind11::gil_scoped_release release;
    dds::close_executor(executor_);
}

bool PyExecutor::is_closed() const noexcept { return dds::is_executor_closed(executor_); }

void bind_executor(pybind11::module_& module) {
    pybind11::class_<PyExecutor, std::shared_ptr<PyExecutor>>(module, "_Executor")
        .def(pybind11::init<const std::shared_ptr<PyContext>&>(), pybind11::arg("context"))
        .def("add_node", &PyExecutor::add_node, pybind11::arg("node"))
        .def("remove_node", &PyExecutor::remove_node, pybind11::arg("node"))
        .def("spin", &PyExecutor::spin)
        .def("spin_once", &PyExecutor::spin_once, pybind11::arg("timeout_sec") = pybind11::none())
        .def("is_stopped", &PyExecutor::is_stopped)
        .def("request_stop", &PyExecutor::request_stop)
        .def("reset_stop", &PyExecutor::reset_stop)
        .def("close", &PyExecutor::close)
        .def("is_closed", &PyExecutor::is_closed);
}

}  // namespace dclpy
