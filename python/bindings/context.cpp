#include "handles.hpp"

#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace dclpy {

PyContext::PyContext(std::shared_ptr<dds::Context> context) : context_(std::move(context)) {}

PyContext::~PyContext() {
    if (context_) dds::shutdown_context_noexcept(context_);
}

std::shared_ptr<PyNode> PyContext::create_node(std::string name) {
    std::shared_ptr<dds::Node> node;
    {
        pybind11::gil_scoped_release release;
        node = dds::create_node(context_, name);
    }
    return std::make_shared<PyNode>(context_, std::move(node), std::move(name));
}

void PyContext::shutdown() {
    pybind11::gil_scoped_release release;
    dds::shutdown_context(context_);
}

bool PyContext::is_shutdown() const noexcept { return dds::is_context_shutdown(context_); }

void bind_context(pybind11::module_& module) {
    pybind11::class_<PyContext, std::shared_ptr<PyContext>>(module, "_Context")
        .def(
            pybind11::init([](std::optional<std::uint32_t> domain_id, std::string xml_path,
                              std::string participant_profile) {
                pybind11::gil_scoped_release release;
                auto context = dds::create_context(
                    domain_id, std::move(xml_path), std::move(participant_profile));
                return std::make_shared<PyContext>(std::move(context));
            }),
            pybind11::arg("domain_id") = pybind11::none(), pybind11::arg("xml_path") = "",
            pybind11::arg("participant_profile") = "")
        .def("create_node", &PyContext::create_node, pybind11::arg("name"))
        .def("shutdown", &PyContext::shutdown)
        .def("is_shutdown", &PyContext::is_shutdown);
}

}  // namespace dclpy
