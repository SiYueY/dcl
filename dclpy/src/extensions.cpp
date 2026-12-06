#include "event.hpp"
#include "error_binding.hpp"
#include "module.hpp"
#include "type_support.hpp"
#include "waitable.hpp"

#include <pybind11/chrono.h>
#include <pybind11/stl.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "dmw/deployment_options.hpp"
#include "dmw/owned_payload.hpp"
#include "dmw/serialized_sample.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/type_identity.hpp"

namespace py = pybind11;
namespace dclpy {
namespace {

dmw::ByteView buffer_view(const py::buffer_info& info) {
    if (info.itemsize != 1 || info.ndim != 1 || info.size < 0 ||
        (info.size > 1 && info.strides[0] != 1)) {
        throw MiddlewareFailure(
            dmw::Error(dmw::ErrorCode::InvalidArgument, "Expected contiguous 1-D bytes buffer"));
    }
    return dmw::ByteView(
        static_cast<const std::uint8_t*>(info.ptr), static_cast<std::size_t>(info.size));
}

py::memoryview payload_view(const dmw::OwnedPayload& payload) {
    // Finish allocating/registering an empty Python wrapper before giving it
    // a reference to the charged native backing.
    auto wrapper = py::cast(dmw::OwnedPayload{});
    wrapper.cast<dmw::OwnedPayload&>() = payload;
    return py::memoryview(wrapper);
}

}  // namespace

void bind_extensions(py::module_& module) {
    // --- Core value types ---
    py::class_<dmw::TopicIdentity>(module, "TopicIdentity")
        .def(py::init<>())
        .def(py::init([](std::string topic_name, std::string wire_type_name) {
            dmw::TopicIdentity id;
            id.topic_name = std::move(topic_name);
            id.wire_type_name = std::move(wire_type_name);
            return id;
        }), py::arg("topic_name"), py::arg("wire_type_name"))
        .def_readwrite("topic_name", &dmw::TopicIdentity::topic_name)
        .def_readwrite("wire_type_name", &dmw::TopicIdentity::wire_type_name);

    py::enum_<dmw::TypeIdentityLevel>(module, "TypeIdentityLevel")
        .value("NAME_ONLY", dmw::TypeIdentityLevel::NameOnly)
        .value("MINIMAL", dmw::TypeIdentityLevel::Minimal)
        .value("COMPLETE", dmw::TypeIdentityLevel::Complete)
        .value("COMPLETE_AND_MINIMAL", dmw::TypeIdentityLevel::CompleteAndMinimal);

    py::class_<dmw::TypeIdentifierValue>(module, "TypeIdentifierValue")
        .def_property_readonly("valid", &dmw::TypeIdentifierValue::valid)
        .def_property_readonly("bytes", [](const dmw::TypeIdentifierValue& self) {
            const auto v = self.bytes();
            return py::bytes(reinterpret_cast<const char*>(v.data()), v.size());
        });

    py::class_<dmw::TypeIdentity>(module, "TypeIdentity")
        .def(py::init<>())
        .def_property_readonly("wire_type_name",
            [](const dmw::TypeIdentity& self) { return std::string(self.wire_type_name()); })
        .def_property_readonly("level", &dmw::TypeIdentity::level)
        .def_property_readonly("has_minimal",
            [](const dmw::TypeIdentity& self) { return self.minimal_identifier().valid(); })
        .def_property_readonly("has_complete",
            [](const dmw::TypeIdentity& self) { return self.complete_identifier().valid(); })
        .def_property_readonly("minimal_identifier",
            [](const dmw::TypeIdentity& self) -> py::object {
                if (!self.minimal_identifier().valid()) return py::none();
                return py::cast(self.minimal_identifier());
            })
        .def_property_readonly("complete_identifier",
            [](const dmw::TypeIdentity& self) -> py::object {
                if (!self.complete_identifier().valid()) return py::none();
                return py::cast(self.complete_identifier());
            })
        .def_property_readonly("minimal_identifier_bytes",
            [](const dmw::TypeIdentity& self) -> py::object {
                if (!self.minimal_identifier().valid()) {
                    return py::none();
                }
                const auto v = self.minimal_identifier().bytes();
                return py::bytes(reinterpret_cast<const char*>(v.data()), v.size());
            })
        .def_property_readonly("complete_identifier_bytes",
            [](const dmw::TypeIdentity& self) -> py::object {
                if (!self.complete_identifier().valid()) {
                    return py::none();
                }
                const auto v = self.complete_identifier().bytes();
                return py::bytes(reinterpret_cast<const char*>(v.data()), v.size());
            })
        .def_property_readonly("valid", &dmw::TypeIdentity::valid);

    // --- OwnedPayload ---
    py::enum_<dmw::DataRepresentation>(module, "DataRepresentation")
        .value("XCDR1", dmw::DataRepresentation::Xcdr1)
        .value("XCDR2", dmw::DataRepresentation::Xcdr2);

    py::enum_<dmw::CdrEndianness>(module, "CdrEndianness")
        .value("BIG", dmw::CdrEndianness::Big)
        .value("LITTLE", dmw::CdrEndianness::Little);

    py::class_<dmw::OwnedPayload>(module, "OwnedPayload", py::buffer_protocol())
        .def_buffer([](dmw::OwnedPayload& self) {
            const auto bytes = self.bytes();
            return py::buffer_info(
                const_cast<std::uint8_t*>(bytes.data()), sizeof(std::uint8_t),
                py::format_descriptor<std::uint8_t>::format(), 1,
                {static_cast<py::ssize_t>(bytes.size())}, {1}, true);
        })
        .def_property_readonly("valid", &dmw::OwnedPayload::valid)
        .def_property_readonly("size", &dmw::OwnedPayload::size)
        .def_property_readonly("representation", &dmw::OwnedPayload::representation)
        .def_property_readonly("endianness", &dmw::OwnedPayload::endianness)
        .def_property_readonly("encapsulation_identifier", &dmw::OwnedPayload::encapsulation_identifier)
        .def_property_readonly("encapsulation_options", &dmw::OwnedPayload::encapsulation_options)
        .def_property_readonly("data", [](const dmw::OwnedPayload& self) {
            return payload_view(self);
        })
        .def("__len__", &dmw::OwnedPayload::size)
        .def("__bytes__", [](const dmw::OwnedPayload& self) {
            auto bv = self.bytes();
            return py::bytes(reinterpret_cast<const char*>(bv.data()), bv.size());
        })
        .def("to_bytes", [](const dmw::OwnedPayload& self) {
            auto bv = self.bytes();
            return py::bytes(reinterpret_cast<const char*>(bv.data()), bv.size());
        });

    py::class_<dmw::SerializedSample>(module, "SerializedSample")
        .def_property_readonly("valid", &dmw::SerializedSample::valid)
        .def_property_readonly("type", &dmw::SerializedSample::type, py::return_value_policy::copy)
        .def_property_readonly("topic", &dmw::SerializedSample::topic, py::return_value_policy::copy)
        .def_property_readonly("payload", [](const dmw::SerializedSample& self) {
            return payload_view(self.payload());
        })
        .def_property_readonly("info", &dmw::SerializedSample::info, py::return_value_policy::copy)
        .def_property_readonly("provider_schema_digest",
            [](const dmw::SerializedSample& self) -> py::object {
                auto d = self.provider_schema_digest();
                if (!d.has_value()) return py::none();
                return py::str(std::string(*d));
            });
    py::enum_<dmw::ShutdownState>(module, "ShutdownState")
        .value("ACTIVE", dmw::ShutdownState::Active)
        .value("SHUTTING_DOWN", dmw::ShutdownState::ShuttingDown)
        .value("SHUTDOWN", dmw::ShutdownState::Shutdown)
        .value("DESTROYED", dmw::ShutdownState::Destroyed)
        .value("FAULT_RETAINED", dmw::ShutdownState::FaultRetained);

    py::class_<dmw::ShutdownInfo>(module, "ShutdownInfo")
        .def_readonly("state", &dmw::ShutdownInfo::state)
        .def_property_readonly("first_error", [](const dmw::ShutdownInfo& self) -> py::object {
            if (!self.first_error) return py::none();
            return make_middleware_exception(self.first_error->code(), self.first_error->message());
        })
        .def_readonly("retained_native_roots", &dmw::ShutdownInfo::retained_native_roots);

    py::enum_<dmw::TransportPolicy>(module, "TransportPolicy")
        .value("DEFAULT", dmw::TransportPolicy::Default)
        .value("UDPV4", dmw::TransportPolicy::UDPv4)
        .value("SHM", dmw::TransportPolicy::SHM)
        .value("UDPV4_AND_SHM", dmw::TransportPolicy::UDPv4AndSHM)
        .value("Default", dmw::TransportPolicy::Default)
        .value("UDPv4", dmw::TransportPolicy::UDPv4)
        .value("UDPv4AndSHM", dmw::TransportPolicy::UDPv4AndSHM);

    py::enum_<dmw::DiscoveryMode>(module, "DiscoveryMode")
        .value("SIMPLE", dmw::DiscoveryMode::Simple)
        .value("DISCOVERY_SERVER", dmw::DiscoveryMode::DiscoveryServer)
        .value("Simple", dmw::DiscoveryMode::Simple)
        .value("DiscoveryServer", dmw::DiscoveryMode::DiscoveryServer);

    // --- Event / TimeJumpEvent / GuardCondition ---
    py::enum_<dmw::EventType>(module, "EventType")
        .value("LIVELINESS_CHANGED", dmw::EventType::LivelinessChanged)
        .value("REQUESTED_DEADLINE_MISSED", dmw::EventType::RequestedDeadlineMissed)
        .value("REQUESTED_INCOMPATIBLE_QOS", dmw::EventType::RequestedIncompatibleQos)
        .value("MESSAGE_LOST", dmw::EventType::MessageLost)
        .value("LIVELINESS_LOST", dmw::EventType::LivelinessLost)
        .value("OFFERED_DEADLINE_MISSED", dmw::EventType::OfferedDeadlineMissed)
        .value("OFFERED_INCOMPATIBLE_QOS", dmw::EventType::OfferedIncompatibleQos);

    py::enum_<dmw::QosPolicyKind>(module, "QosPolicyKind")
        .value("UNKNOWN", dmw::QosPolicyKind::Unknown)
        .value("HISTORY", dmw::QosPolicyKind::History)
        .value("RELIABILITY", dmw::QosPolicyKind::Reliability)
        .value("DURABILITY", dmw::QosPolicyKind::Durability)
        .value("DEADLINE", dmw::QosPolicyKind::Deadline)
        .value("LIFESPAN", dmw::QosPolicyKind::Lifespan)
        .value("LIVELINESS", dmw::QosPolicyKind::Liveliness);

    py::class_<dmw::DeadlineMissedInfo>(module, "DeadlineMissedInfo")
        .def_readonly("total_count", &dmw::DeadlineMissedInfo::total_count)
        .def_readonly("total_count_change", &dmw::DeadlineMissedInfo::total_count_change);
    py::class_<dmw::LivelinessLostInfo>(module, "LivelinessLostInfo")
        .def_readonly("total_count", &dmw::LivelinessLostInfo::total_count)
        .def_readonly("total_count_change", &dmw::LivelinessLostInfo::total_count_change);
    py::class_<dmw::LivelinessChangedInfo>(module, "LivelinessChangedInfo")
        .def_readonly("alive_count", &dmw::LivelinessChangedInfo::alive_count)
        .def_readonly("not_alive_count", &dmw::LivelinessChangedInfo::not_alive_count)
        .def_readonly("alive_count_change", &dmw::LivelinessChangedInfo::alive_count_change)
        .def_readonly("not_alive_count_change", &dmw::LivelinessChangedInfo::not_alive_count_change);
    py::class_<dmw::IncompatibleQosInfo>(module, "IncompatibleQosInfo")
        .def_readonly("total_count", &dmw::IncompatibleQosInfo::total_count)
        .def_readonly("total_count_change", &dmw::IncompatibleQosInfo::total_count_change)
        .def_readonly("last_policy_kind", &dmw::IncompatibleQosInfo::last_policy_kind);
    py::class_<dmw::MessageLostInfo>(module, "MessageLostInfo")
        .def_readonly("total_count", &dmw::MessageLostInfo::total_count)
        .def_readonly("total_count_change", &dmw::MessageLostInfo::total_count_change);

    auto ev = py::class_<NativeEvent, NativeWaitable, std::shared_ptr<NativeEvent>>(module, "_Event");
    ev.def("work_lease", [](NativeEvent& self) -> std::shared_ptr<WorkPin> {
          return std::make_shared<TypedWorkPin<dmw::Event>>(self.backing()->work());
      }, py::call_guard<py::gil_scoped_release>())
      .def("dispatch_lease", &NativeEvent::pin_dispatch, py::call_guard<py::gil_scoped_release>())
      .def("take", [](NativeEvent& self) -> py::object {
          auto info = self.take();
          if (!info) return py::none();
          return std::visit([](const auto& v) { return py::cast(v); }, *info);
      })
      .def("take_with_pin", [](NativeEvent& self, const std::shared_ptr<DispatchPin>& pin) -> py::object {
          auto info = self.take_with_pin(pin);
          if (!info) return py::none();
          return std::visit([](const auto& v) { return py::cast(v); }, *info);
      })
      .def("retire_binding", &NativeEvent::retire_binding);
    bind_lifecycle(ev);

    py::enum_<dmw::TimeJumpKind>(module, "TimeJumpKind")
        .value("ACTIVATED", dmw::TimeJumpKind::Activated)
        .value("DEACTIVATED", dmw::TimeJumpKind::Deactivated)
        .value("FORWARD", dmw::TimeJumpKind::Forward)
        .value("BACKWARD", dmw::TimeJumpKind::Backward);

    py::class_<dmw::TimeJumpInfo>(module, "TimeJumpInfo")
        .def_readonly("kind", &dmw::TimeJumpInfo::kind)
        .def_readonly("previous", &dmw::TimeJumpInfo::previous)
        .def_readonly("current", &dmw::TimeJumpInfo::current)
        .def_readonly("revision", &dmw::TimeJumpInfo::revision)
        .def_readonly("skipped", &dmw::TimeJumpInfo::skipped);

    auto tje = py::class_<NativeTimeJumpEvent, NativeWaitable, std::shared_ptr<NativeTimeJumpEvent>>(
        module, "_TimeJumpEvent");
    tje.def(py::init<std::shared_ptr<NativeNode>>(), py::call_guard<py::gil_scoped_release>())
       .def("work_lease", [](NativeTimeJumpEvent& self) -> std::shared_ptr<WorkPin> {
           return std::make_shared<TypedWorkPin<dmw::TimeJumpEvent>>(self.backing()->work());
       }, py::call_guard<py::gil_scoped_release>())
       .def("dispatch_lease", &NativeTimeJumpEvent::pin_dispatch, py::call_guard<py::gil_scoped_release>())
       .def("take", &NativeTimeJumpEvent::take, py::call_guard<py::gil_scoped_release>())
       .def("take_with_pin", &NativeTimeJumpEvent::take_with_pin, py::call_guard<py::gil_scoped_release>())
       .def("retire_binding", &NativeTimeJumpEvent::retire_binding);
    bind_lifecycle(tje);

    auto gc = py::class_<NativeGuardCondition, NativeWaitable, std::shared_ptr<NativeGuardCondition>>(
        module, "_GuardCondition");
    gc.def(py::init<std::shared_ptr<NativeContext>>(), py::call_guard<py::gil_scoped_release>())
      .def("work_lease", [](NativeGuardCondition& self) -> std::shared_ptr<WorkPin> {
          return std::make_shared<TypedWorkPin<dmw::GuardCondition>>(self.backing()->work());
      }, py::call_guard<py::gil_scoped_release>())
      .def("dispatch_lease", &NativeGuardCondition::pin_dispatch, py::call_guard<py::gil_scoped_release>())
      .def("trigger", &NativeGuardCondition::trigger, py::call_guard<py::gil_scoped_release>())
      .def("retire_binding", &NativeGuardCondition::retire_binding);
    bind_lifecycle(gc);

    py::class_<dmw::NetworkEndpoint>(module, "NetworkEndpoint")
        .def(py::init<>())
        .def_readwrite("ipv4", &dmw::NetworkEndpoint::ipv4)
        .def_readwrite("port", &dmw::NetworkEndpoint::port);

    py::class_<dmw::NativeResourceLimits>(module, "NativeResourceLimits")
        .def(py::init<>())
        .def_readwrite("max_samples", &dmw::NativeResourceLimits::max_samples)
        .def_readwrite("max_instances",
                       &dmw::NativeResourceLimits::max_instances)
        .def_readwrite("max_samples_per_instance",
                       &dmw::NativeResourceLimits::max_samples_per_instance)
        .def_readwrite("allocated_samples",
                       &dmw::NativeResourceLimits::allocated_samples)
        .def_readwrite("extra_samples",
                       &dmw::NativeResourceLimits::extra_samples)
        .def_property(
            "max_blocking_time",
            [](const dmw::NativeResourceLimits &value) {
              return value.max_blocking_time.count();
            },
            [](dmw::NativeResourceLimits &value, std::int64_t nanoseconds) {
              value.max_blocking_time = std::chrono::nanoseconds(nanoseconds);
            })
        .def_readwrite("max_serialized_bytes",
                       &dmw::NativeResourceLimits::max_serialized_bytes)
        .def_readwrite(
            "max_live_serialized_payload_bytes",
            &dmw::NativeResourceLimits::max_live_serialized_payload_bytes)
        .def_readwrite("max_nodes", &dmw::NativeResourceLimits::max_nodes)
        .def_readwrite("max_endpoints",
                       &dmw::NativeResourceLimits::max_endpoints)
        .def_readwrite("max_discovered_participants",
                       &dmw::NativeResourceLimits::max_discovered_participants)
        .def_readwrite("max_discovered_endpoints",
                       &dmw::NativeResourceLimits::max_discovered_endpoints)
        .def_readwrite("max_metadata_bytes",
                       &dmw::NativeResourceLimits::max_metadata_bytes);

    py::class_<dmw::EffectiveDeployment>(module, "EffectiveDeployment")
        .def_readonly("transport", &dmw::EffectiveDeployment::transport)
        .def_readonly("discovery", &dmw::EffectiveDeployment::discovery)
        .def_readonly("interface_allowlist", &dmw::EffectiveDeployment::interface_allowlist)
        .def_readonly("initial_peers", &dmw::EffectiveDeployment::initial_peers)
        .def_readonly("discovery_servers", &dmw::EffectiveDeployment::discovery_servers)
        .def_readonly("profile_digest", &dmw::EffectiveDeployment::profile_digest)
        .def_readonly("native_limits", &dmw::EffectiveDeployment::native_limits);

    // --- Owned CDR and effective configuration ---
    module.def("_ctx_make_owned_payload", [](NativeContext& ctx, py::buffer data) {
        auto info = data.request();
        auto bv = buffer_view(info);
        auto wrapper = py::cast(dmw::OwnedPayload{});
        auto& output = wrapper.cast<dmw::OwnedPayload&>();
        {
            py::gil_scoped_release release;
            output = unwrap(ctx.operation()->make_owned_payload(bv));
        }
        return wrapper;
    });

    module.def("_ctx_effective_deployment", [](NativeContext& ctx) {
        return unwrap(ctx.operation()->effective_deployment());
    }, py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_shutdown_info", [](NativeContext& ctx) {
        return ctx.shutdown_info();
    }, py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_serialize_message",
        [](NativeContext& ctx, const std::shared_ptr<const MessageBindingHandle>& handle,
           const dmw::TopicIdentity& topic, const OwnedSample& sample) {
            if (!handle || sample.binding().get() != handle.get()) {
                throw MiddlewareFailure(
                    dmw::Error(dmw::ErrorCode::TypeMismatch, "OwnedSample binding mismatch"));
            }
            auto wrapper = py::cast(dmw::SerializedSample{});
            auto& output = wrapper.cast<dmw::SerializedSample&>();
            {
                py::gil_scoped_release release;
                output = unwrap(ctx.operation()->serialize_message(handle->type, topic, sample.get()));
            }
            return wrapper;
        });

    module.def("_ctx_deserialize_sample",
        [](NativeContext& ctx, const std::shared_ptr<const MessageBindingHandle>& handle,
           const dmw::SerializedSample& sample) {
            if (!handle) {
                throw MiddlewareFailure(
                    dmw::Error(dmw::ErrorCode::InvalidArgument, "Message binding handle is null"));
            }
            auto* inst = handle->binding->create_instance();
            if (!inst) throw py::error_already_set();
            auto py_obj = py::reinterpret_steal<py::object>(inst);
            auto* dest = handle->binding->sample_ptr(py_obj.ptr());
            if (!dest) {
                throw MiddlewareFailure(
                    dmw::Error(dmw::ErrorCode::InvalidState, "Provider returned invalid instance"));
            }
            {
                py::gil_scoped_release release;
                unwrap(ctx.operation()->deserialize_message(handle->type, sample, dest));
            }
            return py_obj;
        });

    module.def("_ctx_deserialize_bytes",
        [](NativeContext& ctx, const std::shared_ptr<const MessageBindingHandle>& handle,
           const dmw::TopicIdentity& topic, py::buffer cdr,
           const std::string& recorded_schema_digest) {
            if (!handle) {
                throw MiddlewareFailure(
                    dmw::Error(dmw::ErrorCode::InvalidArgument, "Message binding handle is null"));
            }
            auto info = cdr.request();
            auto bv = buffer_view(info);
            auto* inst = handle->binding->create_instance();
            if (!inst) throw py::error_already_set();
            auto py_obj = py::reinterpret_steal<py::object>(inst);
            auto* dest = handle->binding->sample_ptr(py_obj.ptr());
            if (!dest) {
                throw MiddlewareFailure(
                    dmw::Error(dmw::ErrorCode::InvalidState, "Provider returned invalid instance"));
            }
            {
                py::gil_scoped_release release;
                unwrap(ctx.operation()->deserialize_message(
                    handle->type, topic, bv, recorded_schema_digest, dest));
            }
            return py_obj;
        });
}

}  // namespace dclpy
