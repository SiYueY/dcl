#include "handles.hpp"
#include "translation.hpp"

#include <memory>
#include <utility>

namespace dclpy {

PyResponseFuture::PyResponseFuture(
    std::shared_ptr<dds::ResponseFutureState> state, const TypeFactoryVTable* response_type)
: state_(std::move(state)), response_type_(response_type) {}

pybind11::object PyResponseFuture::result() const {
    const void* sample = nullptr;
    {
        pybind11::gil_scoped_release release;
        sample = dds::get_response(state_);
    }
    PyObject* raw = response_type_->to_python(sample);
    if (!raw) throw pybind11::error_already_set();
    return pybind11::reinterpret_steal<pybind11::object>(raw);
}

bool PyResponseFuture::wait_for(double timeout) const {
    const dclcpp::Duration duration = seconds_to_duration(timeout, true, "timeout");
    pybind11::gil_scoped_release release;
    return dds::wait_for_response(state_, duration);
}

bool PyResponseFuture::cancel() const {
    pybind11::gil_scoped_release release;
    return dds::cancel_response(state_);
}

bool PyResponseFuture::done() const { return dds::is_response_done(state_); }

int PyResponseFuture::state() const noexcept {
    return static_cast<int>(dds::get_response_state(state_));
}

void bind_response_future(pybind11::module_& module) {
    pybind11::class_<PyResponseFuture, std::shared_ptr<PyResponseFuture>>(module, "_ResponseFuture")
        .def("result", &PyResponseFuture::result)
        .def("wait_for", &PyResponseFuture::wait_for, pybind11::arg("timeout"))
        .def("cancel", &PyResponseFuture::cancel)
        .def("done", &PyResponseFuture::done)
        .def("state", &PyResponseFuture::state);
}

}  // namespace dclpy
