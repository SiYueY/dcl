#include "callback_bridge.hpp"
#include "handles.hpp"
#include "type_support.hpp"

#include <memory>
#include <string>
#include <utility>

namespace dclpy {

PyServer::PyServer(
    std::weak_ptr<dds::Context> context, std::shared_ptr<dds::Server> server,
    std::uint64_t callback_token)
: context_(std::move(context)), server_(std::move(server)), callback_token_(callback_token) {}

PyServer::~PyServer() { release_callback(); }

void PyServer::release_callback() noexcept {
    if (callback_token_ == 0) return;
    const std::uint64_t token = callback_token_;
    callback_token_ = 0;
    unregister_callback(token);
}

std::string PyServer::get_request_topic_name() const {
    pybind11::gil_scoped_release release;
    return dds::get_request_topic_name(server_);
}

std::string PyServer::get_response_topic_name() const {
    pybind11::gil_scoped_release release;
    return dds::get_response_topic_name(server_);
}

void PyServer::close() {
    {
        pybind11::gil_scoped_release release;
        dds::close_server(context_, server_);
    }
    release_callback();
}

void bind_server(pybind11::module_& module) {
    pybind11::class_<PyServer, std::shared_ptr<PyServer>>(module, "_Server")
        .def("get_request_topic_name", &PyServer::get_request_topic_name)
        .def("get_response_topic_name", &PyServer::get_response_topic_name)
        .def("close", &PyServer::close);
}

}  // namespace dclpy
