#include "module.hpp"
#include "early_response_storage.hpp"
#include "dmw/action_common.hpp"
#include <pybind11/stl.h>

namespace py = pybind11;
namespace dclpy {
void bind_context(py::module_& module) {
    py::class_<EarlyResponseStorage>(module, "_EarlyResponseStorage")
        .def(py::init<const std::shared_ptr<OwnedSampleBudget>&, std::size_t>(),
             py::call_guard<py::gil_scoped_release>())
        .def("append", &EarlyResponseStorage::append)
        .def("discard", &EarlyResponseStorage::discard)
        .def("__contains__", &EarlyResponseStorage::contains)
        .def("__len__", &EarlyResponseStorage::size)
        .def("__iter__", [](const EarlyResponseStorage& self) {
            return py::make_iterator(self.begin(), self.end());
        }, py::keep_alive<0, 1>())
        .def_property_readonly("bytes", &EarlyResponseStorage::bytes);
    py::class_<GoalStorageBudget::Lease>(module, "_GoalStorageReservation")
        .def_property_readonly("bytes", &GoalStorageBudget::Lease::bytes)
        .def("shrink", &GoalStorageBudget::Lease::shrink);
    py::class_<GoalStorageBudget, std::shared_ptr<GoalStorageBudget>>(module, "_GoalStorageBudget")
        .def(py::init<std::size_t, std::size_t>())
        .def("snapshot", &GoalStorageBudget::snapshot)
        .def("reserve_scratch", [](const std::shared_ptr<GoalStorageBudget>& self,
                                   std::uint64_t server_id, std::size_t bytes) {
            auto wrapper = py::cast(GoalStorageBudget::Lease{});
            wrapper.cast<GoalStorageBudget::Lease&>() =
                GoalStorageBudget::reserve(self, server_id, bytes);
            return wrapper;
        });
    py::class_<OperationBudget::Lease, std::shared_ptr<OperationBudget::Lease>>(module, "_OperationReservation");
    py::class_<OperationBudget, std::shared_ptr<OperationBudget>>(module, "_OperationBudget")
        .def(py::init<std::size_t, std::size_t, std::size_t, std::size_t>())
        .def("reserve", [](const std::shared_ptr<OperationBudget>& self) {
            return OperationBudget::reserve(self);
        })
        .def("snapshot", &OperationBudget::snapshot);
    py::class_<OwnedSampleBudget::Lease>(module, "_OwnedStorageReservation")
        .def_property_readonly("bytes", &OwnedSampleBudget::Lease::bytes)
        .def("shrink", &OwnedSampleBudget::Lease::shrink);
    // UUID plus handle/state/feedback/map/storage owner fields and the native
    // bookkeeping lease. Logical retained storage, not Python heap/RSS bytes.
    constexpr auto goal_record_bytes = sizeof(dmw::GoalId) + 8 * sizeof(std::size_t) +
                                       sizeof(OwnedSampleBudget::Lease);
    module.attr("_CLIENT_GOAL_RECORD_BYTES") = goal_record_bytes;
    // Correlation ID, steady expiry, ordered-map links/owners and its lease.
    constexpr auto tombstone_bytes = sizeof(dmw::RequestId) + sizeof(double) +
                                    4 * sizeof(std::size_t) + sizeof(OwnedSampleBudget::Lease);
    module.attr("_TOMBSTONE_BYTES") = tombstone_bytes;
    py::class_<OwnedSampleBudget, std::shared_ptr<OwnedSampleBudget>>(module, "_OwnedSampleBudget")
        .def(py::init<std::size_t, std::size_t, std::size_t, std::size_t, std::size_t>())
        .def("snapshot", &OwnedSampleBudget::snapshot)
        .def("receive_available", [](const OwnedSampleBudget& self) {
            return self.available(self.max_sample());
        })
        .def("reserve_sample", [](const std::shared_ptr<OwnedSampleBudget>& self,
                                  const std::optional<std::size_t>& bytes) {
            auto wrapper = py::cast(OwnedSampleBudget::Lease{});
            wrapper.cast<OwnedSampleBudget::Lease&>() =
                OwnedSampleBudget::reserve(self, bytes.value_or(self->max_sample()));
            return wrapper;
        }, py::arg("bytes") = py::none())
        .def("reserve_control_sample", [](const std::shared_ptr<OwnedSampleBudget>& self,
                                          const std::optional<std::size_t>& bytes,
                                          bool cancel) {
            const auto kind = cancel ? PayloadClass::CancelControl : PayloadClass::GoalControl;
            auto wrapper = py::cast(OwnedSampleBudget::Lease{});
            wrapper.cast<OwnedSampleBudget::Lease&>() =
                OwnedSampleBudget::reserve(self, bytes.value_or(self->max_control_sample()), kind);
            return wrapper;
        }, py::arg("bytes") = py::none(), py::arg("cancel") = false)
        .def("reserve_goal_record", [](const std::shared_ptr<OwnedSampleBudget>& self) {
            return OwnedSampleBudget::reserve_metadata(self, goal_record_bytes);
        }, py::call_guard<py::gil_scoped_release>())
        .def("reserve_tombstone", [](const std::shared_ptr<OwnedSampleBudget>& self) {
            return OwnedSampleBudget::reserve_metadata(self, tombstone_bytes);
        }, py::call_guard<py::gil_scoped_release>());

    py::enum_<EntityState>(module, "_EntityState")
        .value("OPEN", EntityState::Open).value("CLOSING", EntityState::Closing)
        .value("CLOSED", EntityState::Closed);
    py::enum_<dmw::RuntimeMode>(module, "RuntimeMode")
        .value("DDS", dmw::RuntimeMode::DDS).value("ROS2", dmw::RuntimeMode::ROS2);
    py::class_<dmw::Arguments>(module, "_Arguments");
    module.def("_parse_arguments", [](const std::vector<std::string>& arguments) {
        return unwrap(dmw::parse_arguments(arguments));
    });
    py::class_<dmw::FastDdsProfileRef>(module, "FastDdsProfileRef")
        .def(py::init<>())
        .def(py::init([](std::string xml_path, std::string participant_profile) {
            return dmw::FastDdsProfileRef{std::move(xml_path), std::move(participant_profile)};
        }), py::arg("xml_path"), py::arg("participant_profile"))
        .def_readwrite("xml_path", &dmw::FastDdsProfileRef::xml_path)
        .def_readwrite("participant_profile", &dmw::FastDdsProfileRef::participant_profile);
    py::class_<dmw::DeploymentOptions>(module, "DeploymentOptions")
        .def(py::init<>())
        .def_readwrite("profile", &dmw::DeploymentOptions::profile)
        .def_readwrite("transport", &dmw::DeploymentOptions::transport)
        .def_readwrite("interface_allowlist", &dmw::DeploymentOptions::interface_allowlist)
        .def_readwrite("initial_peers", &dmw::DeploymentOptions::initial_peers)
        .def_readwrite("discovery", &dmw::DeploymentOptions::discovery)
        .def_readwrite("discovery_servers", &dmw::DeploymentOptions::discovery_servers);
    py::class_<dmw::ContextOptions>(module, "_ContextOptions")
        .def(py::init<>()).def_readwrite("domain_id", &dmw::ContextOptions::domain_id)
        .def_readwrite("participant_name", &dmw::ContextOptions::participant_name)
        .def_readwrite("runtime_mode", &dmw::ContextOptions::runtime_mode)
        .def_readwrite("arguments", &dmw::ContextOptions::arguments)
        .def_readwrite("deployment", &dmw::ContextOptions::deployment)
        .def_readwrite("native_limits", &dmw::ContextOptions::native_limits);
    py::class_<NativeContext, std::shared_ptr<NativeContext>>(module, "_Context")
        .def(py::init<const dmw::ContextOptions&, std::shared_ptr<OwnedSampleBudget>, std::shared_ptr<OperationBudget>, std::shared_ptr<GoalStorageBudget>>(),
             py::arg("options"), py::arg("sample_budget") = nullptr, py::arg("operation_budget") = nullptr,
             py::arg("goal_storage_budget") = nullptr,
             py::call_guard<py::gil_scoped_release>())
        .def("stop_admission", &NativeContext::stop_admission,
             py::call_guard<py::gil_scoped_release>())
        .def("close_children", &NativeContext::close_children,
             py::call_guard<py::gil_scoped_release>())
        .def("finish_shutdown", [](NativeContext& self, std::optional<double> timeout) {
            const auto deadline = deadline_from_timeout(timeout);
            py::gil_scoped_release release;
            return self.finish_shutdown(deadline);
        }, py::arg("timeout") = py::none())
        .def_property_readonly("accepting", &NativeContext::is_accepting)
        .def("graph_revision", [](NativeContext& self) {
            return unwrap(self.operation()->graph_revision());
        }, py::call_guard<py::gil_scoped_release>())
        .def("graph_snapshot", [](NativeContext& self) {
            return unwrap(self.operation()->graph_snapshot());
        }, py::call_guard<py::gil_scoped_release>());
    py::class_<dmw::NodeOptions>(module, "_NodeOptions")
        .def(py::init<>()).def_readwrite("node_name", &dmw::NodeOptions::node_name)
        .def_readwrite("namespace", &dmw::NodeOptions::node_namespace)
        .def_readwrite("arguments", &dmw::NodeOptions::arguments)
        .def_readwrite("use_global_arguments", &dmw::NodeOptions::use_global_arguments)
        .def_readwrite("allow_undeclared_parameters", &dmw::NodeOptions::allow_undeclared_parameters)
        .def_readwrite("parameter_overrides", &dmw::NodeOptions::parameter_overrides);
    auto node = py::class_<NativeNode, std::shared_ptr<NativeNode>>(module, "_Node");
    node.def(py::init<std::shared_ptr<NativeContext>, const dmw::NodeOptions&>(),
             py::call_guard<py::gil_scoped_release>())
        .def_property_readonly("name", [](NativeNode& self) {
            return std::string(self.backing()->operation()->name());
        })
        .def_property_readonly("namespace", [](NativeNode& self) {
            return std::string(self.backing()->operation()->node_namespace());
        })
        .def_property_readonly("fully_qualified_name", [](NativeNode& self) {
            return std::string(self.backing()->operation()->fully_qualified_name());
        })
        .def("ros_clock", [](const std::shared_ptr<NativeNode>& self) {
            return std::make_shared<NativeClock>(self);
        }, py::call_guard<py::gil_scoped_release>());
    bind_lifecycle(node);
    py::enum_<dmw::ClockType>(module, "ClockType")
        .value("SYSTEM_TIME", dmw::ClockType::System)
        .value("STEADY_TIME", dmw::ClockType::Steady)
        .value("ROS_TIME", dmw::ClockType::Ros);
    py::class_<dmw::TimePoint>(module, "Time")
        .def(py::init<>()).def_readwrite("nanoseconds", &dmw::TimePoint::nanoseconds)
        .def_readwrite("clock_type", &dmw::TimePoint::clock_type);
    auto clock = py::class_<NativeClock, std::shared_ptr<NativeClock>>(module, "_Clock");
    clock.def(py::init<std::shared_ptr<NativeContext>, dmw::ClockType>(),
              py::call_guard<py::gil_scoped_release>())
        .def("now", [](NativeClock& self) { return unwrap(self.backing()->operation()->now()); },
             py::call_guard<py::gil_scoped_release>())
        .def("enable_ros_time_override", [](NativeClock& self, bool enabled) {
            unwrap(self.backing()->operation()->enable_ros_time_override(enabled));
        }, py::call_guard<py::gil_scoped_release>())
        .def("set_ros_time", [](NativeClock& self, dmw::TimePoint time) {
            unwrap(self.backing()->operation()->set_ros_time(time));
        }, py::call_guard<py::gil_scoped_release>())
        .def("ros_time_override_enabled", [](NativeClock& self) {
            return unwrap(self.backing()->operation()->ros_time_override_enabled());
        }, py::call_guard<py::gil_scoped_release>());
    bind_lifecycle(clock);
}

}  // namespace dclpy
