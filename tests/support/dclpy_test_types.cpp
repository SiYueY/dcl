#include "test_message.hpp"
#include "type_support.hpp"

#include <pybind11/pybind11.h>

namespace py = pybind11;

PYBIND11_MODULE(_dclpy_test_types, module) {
    py::class_<testtypes::TestMessage>(module, "TestMessage")
        .def(py::init<>())
        .def(
            py::init([](int value) {
                testtypes::TestMessage message;
                message.value = value;
                return message;
            }),
            py::arg("value") = 0)
        .def_readwrite("value", &testtypes::TestMessage::value)
        .attr("_dclpy_factory") = dclpy::make_type_factory<testtypes::TestMessagePubSubType>();

    py::object message_type = module.attr("TestMessage");
    py::dict attributes;
    attributes["Request"] = message_type;
    attributes["Response"] = message_type;
    module.attr("TestService") =
        py::module_::import("builtins")
            .attr("type")(py::str("TestService"), py::make_tuple(), attributes);
}
