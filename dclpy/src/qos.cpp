#include "module.hpp"
#include <pybind11/stl.h>

namespace py = pybind11;
namespace dclpy {
void bind_qos(py::module_ &module) {
  py::enum_<dmw::HistoryKind>(module, "HistoryPolicy")
      .value("SYSTEM_DEFAULT", dmw::HistoryKind::SystemDefault)
      .value("KEEP_LAST", dmw::HistoryKind::KeepLast)
      .value("KEEP_ALL", dmw::HistoryKind::KeepAll)
      .value("UNKNOWN", dmw::HistoryKind::Unknown);
  py::enum_<dmw::ReliabilityKind>(module, "ReliabilityPolicy")
      .value("SYSTEM_DEFAULT", dmw::ReliabilityKind::SystemDefault)
      .value("RELIABLE", dmw::ReliabilityKind::Reliable)
      .value("BEST_EFFORT", dmw::ReliabilityKind::BestEffort)
      .value("UNKNOWN", dmw::ReliabilityKind::Unknown);
  py::enum_<dmw::DurabilityKind>(module, "DurabilityPolicy")
      .value("SYSTEM_DEFAULT", dmw::DurabilityKind::SystemDefault)
      .value("VOLATILE", dmw::DurabilityKind::Volatile)
      .value("TRANSIENT_LOCAL", dmw::DurabilityKind::TransientLocal)
      .value("UNKNOWN", dmw::DurabilityKind::Unknown);
  py::enum_<dmw::LivelinessKind>(module, "LivelinessPolicy")
      .value("SYSTEM_DEFAULT", dmw::LivelinessKind::SystemDefault)
      .value("AUTOMATIC", dmw::LivelinessKind::Automatic)
      .value("MANUAL_BY_TOPIC", dmw::LivelinessKind::ManualByTopic)
      .value("UNKNOWN", dmw::LivelinessKind::Unknown);
  py::enum_<dmw::QosDuration::Kind>(module, "QosDurationKind")
      .value("SYSTEM_DEFAULT", dmw::QosDuration::Kind::SystemDefault)
      .value("INFINITE", dmw::QosDuration::Kind::Infinite)
      .value("FINITE", dmw::QosDuration::Kind::Finite)
      .value("UNKNOWN", dmw::QosDuration::Kind::Unknown);
  py::class_<dmw::QosDuration>(module, "QosDuration")
      .def_static("system_default", &dmw::QosDuration::system_default)
      .def_static("infinite", &dmw::QosDuration::infinite)
      .def_static("finite",
                  [](std::int64_t nanoseconds) {
                    return unwrap(dmw::QosDuration::finite(
                        std::chrono::nanoseconds(nanoseconds)));
                  })
      .def_property_readonly("kind", &dmw::QosDuration::kind)
      .def_property_readonly("nanoseconds", [](const dmw::QosDuration &value) {
        if (value.kind() != dmw::QosDuration::Kind::Finite)
          throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                             "QoS duration is not finite"));
        return value.value().count();
      })
      .def_property_readonly("value", [](const dmw::QosDuration &value) {
        if (value.kind() != dmw::QosDuration::Kind::Finite)
          throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidState,
                                             "QoS duration is not finite"));
        return value.value().count();
      });
  py::enum_<dmw::QosCompatibility>(module, "QosCompatibility")
      .value("COMPATIBLE", dmw::QosCompatibility::Compatible)
      .value("WARNING", dmw::QosCompatibility::Warning)
      .value("INCOMPATIBLE", dmw::QosCompatibility::Incompatible);
  py::class_<dmw::QosCompatibilityResult>(module, "QosCompatibilityResult")
      .def_readonly("compatibility", &dmw::QosCompatibilityResult::compatibility)
      .def_readonly("reason", &dmw::QosCompatibilityResult::reason);
  module.def("_check_qos_compatibility", &dmw::check_qos_compatibility);
  py::class_<dmw::Qos>(module, "_Qos")
      .def(py::init<>())
      .def_static("keep_last",
                  [](std::size_t depth) { return unwrap(dmw::Qos::keep_last(depth)); })
      .def_static("system_default", &dmw::Qos::system_default)
      .def_static("ros2_default", &dmw::Qos::ros2_default)
      .def_static("services_default", &dmw::Qos::ros2_services_default)
      .def_static("sensor_data", &dmw::Qos::ros2_sensor_data)
      .def_static("parameters", &dmw::Qos::ros2_parameters)
      .def_static("parameter_events", &dmw::Qos::ros2_parameter_events)
      .def_static("action_status", &dmw::Qos::ros2_action_status_default)
      .def("set_history",
           [](dmw::Qos &self, dmw::HistoryKind kind, std::size_t depth) {
             unwrap(self.set_history({kind, depth}));
           })
      .def("set_reliability",
           [](dmw::Qos &self, dmw::ReliabilityKind value) {
             unwrap(self.set_reliability(value));
           })
      .def("set_durability",
           [](dmw::Qos &self, dmw::DurabilityKind value) {
             unwrap(self.set_durability(value));
           })
      .def("set_liveliness",
           [](dmw::Qos &self, dmw::LivelinessKind value) {
             unwrap(self.set_liveliness(value));
           })
      .def("set_deadline",
           [](dmw::Qos &self, dmw::QosDuration value) {
             unwrap(self.set_deadline(value));
           })
      .def("set_lifespan",
           [](dmw::Qos &self, dmw::QosDuration value) {
             unwrap(self.set_lifespan(value));
           })
      .def("set_liveliness_lease_duration",
           [](dmw::Qos &self, dmw::QosDuration value) {
             unwrap(self.set_liveliness_lease_duration(value));
           })
      .def("set_max_blocking_time",
           [](dmw::Qos &self, dmw::QosDuration value) {
             unwrap(self.set_max_blocking_time(value));
           })
      .def_property_readonly(
          "deadline", py::overload_cast<>(&dmw::Qos::deadline, py::const_))
      .def_property_readonly(
          "lifespan", py::overload_cast<>(&dmw::Qos::lifespan, py::const_))
      .def_property_readonly(
          "liveliness", py::overload_cast<>(&dmw::Qos::liveliness, py::const_))
      .def_property_readonly(
          "liveliness_lease_duration",
          py::overload_cast<>(&dmw::Qos::liveliness_lease_duration, py::const_))
      .def_property_readonly(
          "history", [](const dmw::Qos &value) { return value.history().kind; })
      .def_property_readonly(
          "depth", [](const dmw::Qos &value) { return value.history().depth; })
      .def_property_readonly("reliability", &dmw::Qos::reliability)
      .def_property_readonly("durability", &dmw::Qos::durability)
      .def_property_readonly("max_blocking_time", &dmw::Qos::max_blocking_time);
}

} // namespace dclpy
