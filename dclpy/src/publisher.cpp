#include "event.hpp"
#include "module.hpp"
#include "topic.hpp"
#include <pybind11/stl.h>

namespace py = pybind11;
namespace dclpy {
void bind_publisher(py::module_& module) {
    auto publisher = py::class_<NativePublisher, std::shared_ptr<NativePublisher>>(module, "_Publisher");
    publisher.def(py::init<std::shared_ptr<NativeNode>, std::shared_ptr<const MessageBindingHandle>,
                          const std::string&, const dmw::Qos&>(),
                  py::call_guard<py::gil_scoped_release>())
        .def_property_readonly("entity_id", &NativePublisher::entity_id)
        .def("quiescent", &NativePublisher::quiescent, py::call_guard<py::gil_scoped_release>())
        .def("write", &NativePublisher::write, py::call_guard<py::gil_scoped_release>())
        .def("retire_binding", &NativePublisher::retire_binding)
        .def("actual_qos", [](NativePublisher& self) {
            return unwrap(self.backing()->operation()->actual_qos());
        }, py::call_guard<py::gil_scoped_release>())
        .def("matched_subscriber_count", [](NativePublisher& self) {
            return unwrap(self.backing()->operation()->matched_subscriber_count());
        }, py::call_guard<py::gil_scoped_release>())
        .def("assert_liveliness", [](NativePublisher& self) {
            unwrap(self.backing()->operation()->assert_liveliness());
        }, py::call_guard<py::gil_scoped_release>())
        .def("wait_for_all_acked", [](NativePublisher& self, std::optional<double> timeout_sec) {
            dmw::WaitTimeout to = dmw::WaitTimeout::infinite();
            if (timeout_sec.has_value()) {
                if (*timeout_sec <= 0.0) {
                    to = dmw::WaitTimeout::poll();
                } else {
                    to = unwrap(dmw::WaitTimeout::finite(
                        std::chrono::nanoseconds(static_cast<std::int64_t>(*timeout_sec * 1e9))));
                }
            }
            return unwrap(self.backing()->operation()->wait_for_all_acked(to));
        }, py::arg("timeout_sec") = py::none(), py::call_guard<py::gil_scoped_release>())
        .def("create_event", [](NativePublisher& self, dmw::EventType event_type) {
            return std::make_shared<NativeEvent>(
                self.context(), unwrap(self.backing()->operation()->create_event(event_type)));
        }, py::call_guard<py::gil_scoped_release>());
    bind_lifecycle(publisher);
}
}  // namespace dclpy
