#include "handles.hpp"
#include "qos.hpp"
#include "translation.hpp"

#include <dclcpp/dds.hpp>

#include <pybind11/pybind11.h>

#include <cstdint>
#include <exception>
#include <string>

namespace {

void translate_dclcpp_error(std::exception_ptr error) {
    try {
        if (error) std::rethrow_exception(error);
    } catch (const dclcpp::Error& failure) {
        try {
            pybind11::object package = pybind11::module_::import("dclpy");
            pybind11::object code_type = package.attr("ErrorCode");
            pybind11::object error_type = package.attr("DclpyError");
            pybind11::object code(
                code_type(pybind11::int_(static_cast<std::uint32_t>(failure.code()))));
            pybind11::object instance(error_type(code, pybind11::str(failure.what())));
            PyObject* type_pointer = error_type.ptr();
            Py_INCREF(type_pointer);
            PyErr_Restore(type_pointer, instance.release().ptr(), nullptr);
        } catch (pybind11::error_already_set& nested) {
            nested.restore();
        } catch (const std::exception& nested) {
            PyErr_SetString(PyExc_RuntimeError, nested.what());
        }
    }
}

}  // namespace

PYBIND11_MODULE(_dclpy, module) {
    module.doc() = "DCL Python runtime bindings";
    module.attr("__version__") = DCLCPP_VERSION;
    module.attr("_callbacks") = pybind11::dict();
    pybind11::register_exception_translator(&translate_dclcpp_error);

    dclpy::bind_qos(module);
    dclpy::bind_context(module);
    dclpy::bind_node(module);
    dclpy::bind_executor(module);
    dclpy::bind_publisher(module);
    dclpy::bind_subscriber(module);
    dclpy::bind_client(module);
    dclpy::bind_server(module);
    dclpy::bind_response_future(module);
}
