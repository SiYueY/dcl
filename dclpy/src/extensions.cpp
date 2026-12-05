#include "event.hpp"
#include "module.hpp"
#include "type_support.hpp"
#include "waitable.hpp"

#include <pybind11/chrono.h>
#include <pybind11/stl.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dmw/deployment_options.hpp"
#include "dmw/dynamic_value.hpp"
#include "dmw/extension_diagnostics.hpp"
#include "dmw/extension_resource_policy.hpp"
#include "dmw/generic_conversion.hpp"
#include "dmw/generic_instance_key.hpp"
#include "dmw/generic_publisher.hpp"
#include "dmw/generic_subscriber.hpp"
#include "dmw/observability.hpp"
#include "dmw/owned_payload.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/serialized_sample.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/type_archive.hpp"
#include "dmw/type_identity.hpp"
#include "dmw/type_schema.hpp"
#include "dmw/wait_timeout.hpp"

namespace py = pybind11;
namespace dclpy {

namespace {

dmw::WaitTimeout to_wait_timeout(std::optional<double> timeout_sec) {
    if (!timeout_sec.has_value()) return dmw::WaitTimeout::infinite();
    const double s = *timeout_sec;
    if (s <= 0.0) return dmw::WaitTimeout::poll();
    const auto ns = std::chrono::nanoseconds(static_cast<std::int64_t>(s * 1e9));
    auto res = dmw::WaitTimeout::finite(ns);
    if (!res) throw MiddlewareFailure(res.error());
    return res.value();
}

dmw::ByteView buffer_view(const py::buffer_info& info) {
    if (info.itemsize != 1 || info.ndim != 1) {
        throw MiddlewareFailure(
            dmw::Error(dmw::ErrorCode::InvalidArgument, "Expected contiguous 1-D bytes buffer"));
    }
    return dmw::ByteView(
        static_cast<const std::uint8_t*>(info.ptr), static_cast<std::size_t>(info.size));
}

py::object dynamic_value_to_python(const dmw::DynamicValue& val, int depth = 0) {
    if (depth > 64) {
        throw MiddlewareFailure(
            dmw::Error(dmw::ErrorCode::ResourceExhausted, "DynamicValue nesting depth exceeded"));
    }
    switch (val.kind()) {
        case dmw::DynamicKind::Boolean:
            return py::bool_(unwrap(val.as_bool()));
        case dmw::DynamicKind::SignedInteger:
            return py::int_(unwrap(val.as_int64()));
        case dmw::DynamicKind::UnsignedInteger:
            return py::int_(unwrap(val.as_uint64()));
        case dmw::DynamicKind::FloatingPoint:
            return py::float_(unwrap(val.as_double()));
        case dmw::DynamicKind::String:
            return py::str(unwrap(val.as_string()));
        case dmw::DynamicKind::Enum:
            return py::int_(unwrap(val.as_int64()));
        case dmw::DynamicKind::Array:
        case dmw::DynamicKind::Sequence: {
            const auto n = unwrap(val.size());
            py::list out;
            for (std::size_t i = 0; i < n; ++i) {
                out.append(dynamic_value_to_python(unwrap(val.element(i)), depth + 1));
            }
            return out;
        }
        case dmw::DynamicKind::Struct: {
            // Struct fields require RuntimeType members for names; provide indexed dict fallback.
            const auto n = unwrap(val.size());
            py::dict out;
            for (std::size_t i = 0; i < n; ++i) {
                auto m = val.member(static_cast<dmw::MemberId>(i));
                if (m) {
                    out[py::int_(i)] = dynamic_value_to_python(m.value(), depth + 1);
                }
            }
            return out;
        }
    }
    return py::none();
}

class NativeGenericPublisher {
public:
    NativeGenericPublisher(
        std::shared_ptr<NativeNode> node,
        const std::string& topic_name,
        const dmw::RuntimeType& runtime_type,
        const dmw::Qos& qos)
    : node_(std::move(node)),
      backing_(node_->context()->adopt(
          unwrap(node_->backing()->operation()->create_generic_publisher(
              runtime_type, topic_name, qos)))) {}

    const std::shared_ptr<EntityBacking<dmw::GenericPublisher>>& backing() const noexcept {
        return backing_;
    }

    void publish(const dmw::SerializedSample& sample) {
        unwrap(backing_->operation()->write(sample));
    }

    dmw::Qos actual_qos() { return unwrap(backing_->operation()->actual_qos()); }

    std::size_t matched_subscriber_count() {
        return unwrap(backing_->operation()->matched_subscriber_count());
    }

    std::string topic_name() { return std::string(backing_->operation()->topic_name()); }

private:
    std::shared_ptr<NativeNode> node_;
    std::shared_ptr<EntityBacking<dmw::GenericPublisher>> backing_;
};

class NativeGenericSubscription final : public NativeWaitable {
public:
    NativeGenericSubscription(
        std::shared_ptr<NativeNode> node,
        const std::string& topic_name,
        const dmw::RuntimeType& runtime_type,
        const dmw::Qos& qos)
    : node_(std::move(node)),
      backing_(node_->context()->adopt(
          unwrap(node_->backing()->operation()->create_generic_subscriber(
              runtime_type, topic_name, qos)))) {}

    const std::shared_ptr<EntityBacking<dmw::GenericSubscriber>>& backing() const noexcept {
        return backing_;
    }

    dmw::Result<dmw::WaitableRegistration> register_with(dmw::WaitSet& wait_set) override {
        return register_backing(backing_, wait_set);
    }

    void mark_unregistered() override { backing_->set_registered(false); }

    std::shared_ptr<DispatchPin> pin_dispatch() override {
        return std::make_shared<TypedDispatchPin<dmw::GenericSubscriber>>(backing_->dispatch());
    }

    bool quiescent() const noexcept override { return backing_->quiescent(); }

    std::optional<dmw::SerializedSample> take_with_pin(const std::shared_ptr<DispatchPin>& pin) {
        auto typed = std::dynamic_pointer_cast<TypedDispatchPin<dmw::GenericSubscriber>>(pin);
        if (!typed || !typed->lease.belongs_to(backing_.get())) {
            throw MiddlewareFailure(
                dmw::Error(dmw::ErrorCode::TypeMismatch, "Foreign generic subscription pin"));
        }
        if (!typed->lease) throw EntityClosed();
        dmw::SerializedSample sample;
        if (!unwrap(typed->lease->read(sample))) return std::nullopt;
        return sample;
    }

    std::optional<dmw::SerializedSample> take() {
        auto op = backing_->operation();
        dmw::SerializedSample sample;
        if (!unwrap(op->read(sample))) return std::nullopt;
        return sample;
    }

    dmw::Qos actual_qos() { return unwrap(backing_->operation()->actual_qos()); }

    std::size_t matched_publisher_count() {
        return unwrap(backing_->operation()->matched_publisher_count());
    }

    void retire_binding() {
        if (backing_->state() != EntityState::Closed) {
            throw MiddlewareFailure(
                dmw::Error(dmw::ErrorCode::Busy, "GenericSubscription is not physically closed"));
        }
    }

private:
    std::shared_ptr<NativeNode> node_;
    std::shared_ptr<EntityBacking<dmw::GenericSubscriber>> backing_;
};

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

    py::enum_<dmw::SchemaFormat>(module, "SchemaFormat")
        .value("OMG_IDL", dmw::SchemaFormat::OmgIdl)
        .value("ROS2_MSG", dmw::SchemaFormat::Ros2Msg)
        .value("ROS2_SRV", dmw::SchemaFormat::Ros2Srv)
        .value("ROS2_ACTION", dmw::SchemaFormat::Ros2Action);

    py::class_<dmw::TypeSchema>(module, "TypeSchema")
        .def_readonly("format", &dmw::TypeSchema::format)
        .def_readonly("text", &dmw::TypeSchema::text);

    py::class_<dmw::MemberInfo>(module, "MemberInfo")
        .def_readonly("id", &dmw::MemberInfo::id)
        .def_readonly("name", &dmw::MemberInfo::name)
        .def_readonly("key", &dmw::MemberInfo::key);

    py::class_<dmw::ExtensionResourcePolicy>(module, "ExtensionResourcePolicy")
        .def(py::init<>())
        .def_readwrite("max_type_registry_entries", &dmw::ExtensionResourcePolicy::max_type_registry_entries)
        .def_readwrite("max_type_archive_entries", &dmw::ExtensionResourcePolicy::max_type_archive_entries)
        .def_readwrite("max_type_archive_bytes", &dmw::ExtensionResourcePolicy::max_type_archive_bytes)
        .def_readwrite("max_generic_payload_bytes", &dmw::ExtensionResourcePolicy::max_generic_payload_bytes)
        .def_readwrite("max_generic_key_bytes", &dmw::ExtensionResourcePolicy::max_generic_key_bytes)
        .def_readwrite("max_dynamic_value_depth", &dmw::ExtensionResourcePolicy::max_dynamic_value_depth);

    py::class_<dmw::ExtensionDiagnostics>(module, "ExtensionDiagnostics")
        .def_readonly("type_registry_entries", &dmw::ExtensionDiagnostics::type_registry_entries)
        .def_readonly("type_resolution_success", &dmw::ExtensionDiagnostics::type_resolution_success)
        .def_readonly("type_resolution_timeout", &dmw::ExtensionDiagnostics::type_resolution_timeout)
        .def_readonly("type_resolution_failure", &dmw::ExtensionDiagnostics::type_resolution_failure)
        .def_readonly("type_archive_export_bytes", &dmw::ExtensionDiagnostics::type_archive_export_bytes)
        .def_readonly("type_archive_import_bytes", &dmw::ExtensionDiagnostics::type_archive_import_bytes)
        .def_readonly("type_archive_reject_count", &dmw::ExtensionDiagnostics::type_archive_reject_count)
        .def_readonly("generic_payload_bytes_current", &dmw::ExtensionDiagnostics::generic_payload_bytes_current)
        .def_readonly("generic_samples_taken", &dmw::ExtensionDiagnostics::generic_samples_taken)
        .def_readonly("generic_samples_written", &dmw::ExtensionDiagnostics::generic_samples_written)
        .def_readonly("metric_series_count", &dmw::ExtensionDiagnostics::metric_series_count)
        .def_readonly("statistics_samples_received", &dmw::ExtensionDiagnostics::statistics_samples_received)
        .def_readonly("statistics_samples_dropped", &dmw::ExtensionDiagnostics::statistics_samples_dropped)
        .def_readonly("statistics_unsupported_queries", &dmw::ExtensionDiagnostics::statistics_unsupported_queries);

    // --- OwnedPayload ---
    py::enum_<dmw::DataRepresentation>(module, "DataRepresentation")
        .value("XCDR1", dmw::DataRepresentation::Xcdr1)
        .value("XCDR2", dmw::DataRepresentation::Xcdr2);

    py::enum_<dmw::CdrEndianness>(module, "CdrEndianness")
        .value("BIG", dmw::CdrEndianness::Big)
        .value("LITTLE", dmw::CdrEndianness::Little);

    py::class_<dmw::OwnedPayload>(module, "OwnedPayload")
        .def_property_readonly("valid", &dmw::OwnedPayload::valid)
        .def_property_readonly("size", &dmw::OwnedPayload::size)
        .def_property_readonly("representation", &dmw::OwnedPayload::representation)
        .def_property_readonly("endianness", &dmw::OwnedPayload::endianness)
        .def_property_readonly("encapsulation_identifier", &dmw::OwnedPayload::encapsulation_identifier)
        .def_property_readonly("encapsulation_options", &dmw::OwnedPayload::encapsulation_options)
        .def_property_readonly("data", [](const dmw::OwnedPayload& self) {
            auto bv = self.bytes();
            return py::memoryview::from_memory(bv.data(), static_cast<py::ssize_t>(bv.size()));
        }, py::keep_alive<0, 1>())
        .def("__len__", &dmw::OwnedPayload::size)
        .def("__bytes__", [](const dmw::OwnedPayload& self) {
            auto bv = self.bytes();
            return py::bytes(reinterpret_cast<const char*>(bv.data()), bv.size());
        })
        .def("to_bytes", [](const dmw::OwnedPayload& self) {
            auto bv = self.bytes();
            return py::bytes(reinterpret_cast<const char*>(bv.data()), bv.size());
        });

    // --- KeyHash / GenericInstanceKey / GenericInstanceIdentity ---
    py::class_<dmw::KeyHash>(module, "KeyHash")
        .def(py::init<>())
        .def_property_readonly("bytes", [](const dmw::KeyHash& self) {
            return py::bytes(reinterpret_cast<const char*>(self.bytes.data()), self.bytes.size());
        })
        .def("__bytes__", [](const dmw::KeyHash& self) {
            return py::bytes(reinterpret_cast<const char*>(self.bytes.data()), self.bytes.size());
        })
        .def("__eq__", [](const dmw::KeyHash& a, const dmw::KeyHash& b) { return a == b; });

    py::class_<dmw::GenericInstanceKey>(module, "GenericInstanceKey")
        .def_property_readonly("valid", &dmw::GenericInstanceKey::valid)
        .def_property_readonly("type", &dmw::GenericInstanceKey::type, py::return_value_policy::copy)
        .def_property_readonly("key_hash", &dmw::GenericInstanceKey::key_hash, py::return_value_policy::copy)
        .def_property_readonly("canonical_key_bytes", [](const dmw::GenericInstanceKey& self) {
            auto bv = self.canonical_key_bytes();
            return py::bytes(reinterpret_cast<const char*>(bv.data()), bv.size());
        });

    py::class_<dmw::GenericInstanceIdentity>(module, "GenericInstanceIdentity")
        .def_property_readonly("has_key_hash", &dmw::GenericInstanceIdentity::has_key_hash)
        .def_property_readonly("key_hash", &dmw::GenericInstanceIdentity::key_hash, py::return_value_policy::copy)
        .def_property_readonly("has_key", &dmw::GenericInstanceIdentity::has_key)
        .def_property_readonly("key", &dmw::GenericInstanceIdentity::key, py::return_value_policy::copy);

    // --- TypeArchive ---
    py::enum_<dmw::TypeArchiveCodec>(module, "TypeArchiveCodec")
        .value("FAST_DDS2_COMPAT_DDS_CDR_LE", dmw::TypeArchiveCodec::FastDds2CompatDdsCdrLe);

    py::class_<dmw::TypeArchive>(module, "TypeArchive")
        .def_property_readonly("valid", &dmw::TypeArchive::valid)
        .def_property_readonly("format_major", &dmw::TypeArchive::format_major)
        .def_property_readonly("format_minor", &dmw::TypeArchive::format_minor)
        .def_property_readonly("codec", &dmw::TypeArchive::codec)
        .def_property_readonly("root_identity", &dmw::TypeArchive::root_identity, py::return_value_policy::copy)
        .def("to_bytes", [](const dmw::TypeArchive& self) {
            auto encoded = unwrap(dmw::encode_type_archive(self));
            return py::bytes(reinterpret_cast<const char*>(encoded.data()), encoded.size());
        })
        .def_static("from_bytes",
            [](py::buffer data, const dmw::ExtensionResourcePolicy& limits) {
                auto info = data.request();
                return unwrap(dmw::decode_type_archive(buffer_view(info), limits));
            },
            py::arg("data"), py::arg("limits") = dmw::ExtensionResourcePolicy{});

    // --- DynamicValue & Builder ---
    py::enum_<dmw::DynamicKind>(module, "DynamicKind")
        .value("BOOLEAN", dmw::DynamicKind::Boolean)
        .value("SIGNED_INTEGER", dmw::DynamicKind::SignedInteger)
        .value("UNSIGNED_INTEGER", dmw::DynamicKind::UnsignedInteger)
        .value("FLOATING_POINT", dmw::DynamicKind::FloatingPoint)
        .value("STRING", dmw::DynamicKind::String)
        .value("ENUM", dmw::DynamicKind::Enum)
        .value("STRUCT", dmw::DynamicKind::Struct)
        .value("ARRAY", dmw::DynamicKind::Array)
        .value("SEQUENCE", dmw::DynamicKind::Sequence);

    py::class_<dmw::MemberPathElement>(module, "MemberPathElement")
        .def_static("member", &dmw::MemberPathElement::member)
        .def_static(
            "index",
            static_cast<dmw::MemberPathElement (*)(std::size_t)>(&dmw::MemberPathElement::index));

    py::class_<dmw::DynamicValue>(module, "DynamicValue")
        .def_property_readonly("kind", &dmw::DynamicValue::kind)
        .def_property_readonly("root_type_identity", &dmw::DynamicValue::root_type_identity,
            py::return_value_policy::copy)
        .def("size", [](const dmw::DynamicValue& self) { return unwrap(self.size()); })
        .def("member", [](const dmw::DynamicValue& self, const std::string& name) {
            return unwrap(self.member(name));
        })
        .def("member", [](const dmw::DynamicValue& self, dmw::MemberId id) {
            return unwrap(self.member(id));
        })
        .def("member_by_id", [](const dmw::DynamicValue& self, dmw::MemberId id) {
            return unwrap(self.member(id));
        })
        .def("element", [](const dmw::DynamicValue& self, std::size_t idx) {
            return unwrap(self.element(idx));
        })
        .def("as_bool", [](const dmw::DynamicValue& self) { return unwrap(self.as_bool()); })
        .def("as_int", [](const dmw::DynamicValue& self) { return unwrap(self.as_int64()); })
        .def("as_int64", [](const dmw::DynamicValue& self) { return unwrap(self.as_int64()); })
        .def("as_uint", [](const dmw::DynamicValue& self) { return unwrap(self.as_uint64()); })
        .def("as_uint64", [](const dmw::DynamicValue& self) { return unwrap(self.as_uint64()); })
        .def("as_float", [](const dmw::DynamicValue& self) { return unwrap(self.as_double()); })
        .def("as_double", [](const dmw::DynamicValue& self) { return unwrap(self.as_double()); })
        .def("as_string", [](const dmw::DynamicValue& self) { return unwrap(self.as_string()); })
        .def("to_python", [](const dmw::DynamicValue& self) { return dynamic_value_to_python(self); })
        .def("to_builtin", [](const dmw::DynamicValue& self) { return dynamic_value_to_python(self); });

    py::class_<dmw::DynamicValueBuilder>(module, "DynamicValueBuilder")
        .def_static("create", [](const dmw::RuntimeType& rt) {
            return unwrap(dmw::DynamicValueBuilder::create(rt));
        })
        .def("set", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, const dmw::DynamicValue& v) {
            unwrap(self.set(path, v));
        })
        .def("append", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, const dmw::DynamicValue& v) {
            unwrap(self.append(path, v));
        })
        .def("set_bool", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, bool v) {
            unwrap(self.set_bool(path, v));
        })
        .def("set_int", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, std::int64_t v) {
            unwrap(self.set_int64(path, v));
        })
        .def("set_int64", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, std::int64_t v) {
            unwrap(self.set_int64(path, v));
        })
        .def("set_uint", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, std::uint64_t v) {
            unwrap(self.set_uint64(path, v));
        })
        .def("set_uint64", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, std::uint64_t v) {
            unwrap(self.set_uint64(path, v));
        })
        .def("set_float", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, double v) {
            unwrap(self.set_double(path, v));
        })
        .def("set_double", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, double v) {
            unwrap(self.set_double(path, v));
        })
        .def("set_string", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, const std::string& v) {
            unwrap(self.set_string(path, v));
        })
        .def("append_bool", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, bool v) {
            unwrap(self.append_bool(path, v));
        })
        .def("append_int64", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, std::int64_t v) {
            unwrap(self.append_int64(path, v));
        })
        .def("append_uint64", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, std::uint64_t v) {
            unwrap(self.append_uint64(path, v));
        })
        .def("append_double", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, double v) {
            unwrap(self.append_double(path, v));
        })
        .def("append_string", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, const std::string& v) {
            unwrap(self.append_string(path, v));
        })
        .def("resize", [](dmw::DynamicValueBuilder& self, const dmw::MemberPath& path, std::size_t n) {
            unwrap(self.resize(path, n));
        })
        .def("build", [](const dmw::DynamicValueBuilder& self) { return unwrap(self.build()); });

    // --- SerializedSample ---
    py::enum_<dmw::SampleKind>(module, "SampleKind")
        .value("DATA", dmw::SampleKind::Data)
        .value("DISPOSE", dmw::SampleKind::Dispose)
        .value("UNREGISTER", dmw::SampleKind::Unregister);

    py::class_<dmw::SerializedSample>(module, "SerializedSample")
        .def_property_readonly("valid", &dmw::SerializedSample::valid)
        .def_property_readonly("kind", &dmw::SerializedSample::kind)
        .def_property_readonly("type", &dmw::SerializedSample::type, py::return_value_policy::copy)
        .def_property_readonly("topic", &dmw::SerializedSample::topic, py::return_value_policy::copy)
        .def_property_readonly("payload", &dmw::SerializedSample::payload, py::return_value_policy::copy)
        .def_property_readonly("info", &dmw::SerializedSample::info, py::return_value_policy::copy)
        .def_property_readonly("instance", &dmw::SerializedSample::instance, py::return_value_policy::copy)
        .def_property_readonly("provider_schema_digest",
            [](const dmw::SerializedSample& self) -> py::object {
                auto d = self.provider_schema_digest();
                if (!d.has_value()) return py::none();
                return py::str(std::string(*d));
            })
        .def("decode", [](const dmw::SerializedSample& self, const dmw::RuntimeType& rt) {
            return unwrap(dmw::decode(rt, self));
        });

    // --- RuntimeType ---
    py::class_<dmw::RuntimeType>(module, "RuntimeType")
        .def_property_readonly("identity", &dmw::RuntimeType::identity, py::return_value_policy::copy)
        .def("schema", [](const dmw::RuntimeType& self, dmw::SchemaFormat fmt) {
            return unwrap(self.schema(fmt));
        }, py::arg("format") = dmw::SchemaFormat::OmgIdl)
        .def("members", [](const dmw::RuntimeType& self) { return unwrap(self.members()); })
        .def("key_members", [](const dmw::RuntimeType& self) { return unwrap(self.key_members()); })
        .def("export_archive", [](const dmw::RuntimeType& self) {
            return unwrap(self.export_archive());
        })
        .def("make_data_sample", [](const dmw::RuntimeType& self,
                                    const dmw::TopicIdentity& topic,
                                    const dmw::OwnedPayload& payload) {
            return unwrap(dmw::make_data_sample(self, topic, payload));
        })
        .def("encode", [](const dmw::RuntimeType& self,
                          const dmw::TopicIdentity& topic,
                          const dmw::DynamicValue& value) {
            return unwrap(dmw::encode(topic, self, value));
        })
        .def("decode", [](const dmw::RuntimeType& self, const dmw::SerializedSample& sample) {
            return unwrap(dmw::decode(self, sample));
        })
        .def("extract_instance_key", [](const dmw::RuntimeType& self, const dmw::SerializedSample& sample) {
            return unwrap(dmw::extract_instance_key(self, sample));
        })
        .def("extract_instance_key", [](const dmw::RuntimeType& self, const dmw::DynamicValue& value) {
            return unwrap(dmw::extract_instance_key(self, value));
        });

    py::class_<dmw::TypeResolutionToken>(module, "_TypeResolutionToken")
        .def_property_readonly("valid", &dmw::TypeResolutionToken::valid);

    // --- Observability ---
    py::enum_<dmw::MetricKind>(module, "MetricKind")
        .value("HISTORY_LATENCY", dmw::MetricKind::HistoryLatency)
        .value("NETWORK_LATENCY", dmw::MetricKind::NetworkLatency)
        .value("PUBLICATION_THROUGHPUT", dmw::MetricKind::PublicationThroughput)
        .value("SUBSCRIPTION_THROUGHPUT", dmw::MetricKind::SubscriptionThroughput)
        .value("RTPS_PACKETS_SENT", dmw::MetricKind::RtpsPacketsSent)
        .value("RTPS_BYTES_SENT", dmw::MetricKind::RtpsBytesSent)
        .value("RTPS_PACKETS_LOST", dmw::MetricKind::RtpsPacketsLost)
        .value("RTPS_BYTES_LOST", dmw::MetricKind::RtpsBytesLost)
        .value("RESENT_DATA", dmw::MetricKind::ResentData)
        .value("HEARTBEAT_COUNT", dmw::MetricKind::HeartbeatCount)
        .value("ACKNACK_COUNT", dmw::MetricKind::AckNackCount)
        .value("NACKFRAG_COUNT", dmw::MetricKind::NackFragCount)
        .value("GAP_COUNT", dmw::MetricKind::GapCount)
        .value("DATA_COUNT", dmw::MetricKind::DataCount)
        .value("PDP_PACKETS", dmw::MetricKind::PdpPackets)
        .value("EDP_PACKETS", dmw::MetricKind::EdpPackets)
        .value("DISCOVERY_TIME", dmw::MetricKind::DiscoveryTime)
        .value("SAMPLE_DATA_FRAGMENTS", dmw::MetricKind::SampleDataFragments);

    py::class_<dmw::MetricKindMask>(module, "MetricKindMask")
        .def(py::init<>())
        .def_static("none", &dmw::MetricKindMask::none)
        .def_static("all", &dmw::MetricKindMask::all)
        .def("contains", &dmw::MetricKindMask::contains)
        .def("with_kind", [](dmw::MetricKindMask self, dmw::MetricKind kind) {
            self.enable(kind);
            return self;
        });

    py::enum_<dmw::LocatorKind>(module, "LocatorKind")
        .value("UDPV4", dmw::LocatorKind::UdpV4)
        .value("UDPV6", dmw::LocatorKind::UdpV6)
        .value("TCPV4", dmw::LocatorKind::TcpV4)
        .value("TCPV6", dmw::LocatorKind::TcpV6)
        .value("SHARED_MEMORY", dmw::LocatorKind::SharedMemory)
        .value("OTHER", dmw::LocatorKind::Other);

    py::class_<dmw::LocatorKey>(module, "LocatorKey")
        .def_static("create",
            [](dmw::LocatorKind kind, py::buffer address, std::uint32_t port, std::int32_t opaque_kind) {
                auto info = address.request();
                if (info.itemsize != 1 || info.ndim != 1 || info.size != 16) {
                    throw MiddlewareFailure(dmw::Error(
                        dmw::ErrorCode::InvalidArgument, "LocatorKey address must be 16 bytes"));
                }
                std::array<std::uint8_t, 16> arr{};
                std::memcpy(arr.data(), info.ptr, 16);
                return unwrap(dmw::LocatorKey::create(kind, arr, port, opaque_kind));
            },
            py::arg("kind"), py::arg("address"), py::arg("port"), py::arg("opaque_kind") = 0)
        .def_property_readonly("kind", &dmw::LocatorKey::kind)
        .def_property_readonly("address", [](const dmw::LocatorKey& self) {
            const auto& a = self.address();
            return py::bytes(reinterpret_cast<const char*>(a.data()), a.size());
        })
        .def_property_readonly("port", &dmw::LocatorKey::port)
        .def_property_readonly("opaque_kind", &dmw::LocatorKey::opaque_kind);

    py::enum_<dmw::MetricTargetKind>(module, "MetricTargetKind")
        .value("PARTICIPANT", dmw::MetricTargetKind::Participant)
        .value("WRITER", dmw::MetricTargetKind::Writer)
        .value("READER", dmw::MetricTargetKind::Reader)
        .value("ENDPOINT_PAIR", dmw::MetricTargetKind::EndpointPair)
        .value("PARTICIPANT_LOCATOR", dmw::MetricTargetKind::ParticipantLocator)
        .value("DISCOVERY_PAIR", dmw::MetricTargetKind::DiscoveryPair);

    py::class_<dmw::MetricTarget>(module, "MetricTarget")
        .def(py::init<>())
        .def_static("participant", [](const dmw::Gid& g) { return unwrap(dmw::MetricTarget::participant(g)); })
        .def_static("writer", [](const dmw::Gid& g) { return unwrap(dmw::MetricTarget::writer(g)); })
        .def_static("reader", [](const dmw::Gid& g) { return unwrap(dmw::MetricTarget::reader(g)); })
        .def_static("endpoint_pair", [](const dmw::Gid& w, const dmw::Gid& r) {
            return unwrap(dmw::MetricTarget::endpoint_pair(w, r));
        })
        .def_property_readonly("valid", &dmw::MetricTarget::valid)
        .def_property_readonly("kind", &dmw::MetricTarget::kind)
        .def_property_readonly("source", &dmw::MetricTarget::source, py::return_value_policy::copy);

    py::enum_<dmw::MetricAvailability>(module, "MetricAvailability")
        .value("AVAILABLE", dmw::MetricAvailability::Available)
        .value("NOT_ENABLED", dmw::MetricAvailability::NotEnabled)
        .value("UNSUPPORTED", dmw::MetricAvailability::Unsupported)
        .value("INSUFFICIENT_DATA", dmw::MetricAvailability::InsufficientData)
        .value("STALE", dmw::MetricAvailability::Stale);

    py::enum_<dmw::MetricAggregation>(module, "MetricAggregation")
        .value("RAW", dmw::MetricAggregation::Raw)
        .value("LATEST", dmw::MetricAggregation::Latest)
        .value("COUNT", dmw::MetricAggregation::Count)
        .value("MEAN", dmw::MetricAggregation::Mean)
        .value("MIN", dmw::MetricAggregation::Min)
        .value("MAX", dmw::MetricAggregation::Max);

    py::enum_<dmw::MetricUnit>(module, "MetricUnit")
        .value("NANOSECONDS", dmw::MetricUnit::Nanoseconds)
        .value("BYTES_PER_SECOND", dmw::MetricUnit::BytesPerSecond)
        .value("COUNT", dmw::MetricUnit::Count)
        .value("BYTES", dmw::MetricUnit::Bytes);

    py::enum_<dmw::MetricValueKind>(module, "MetricValueKind")
        .value("FLOAT64", dmw::MetricValueKind::Float64)
        .value("UINT64", dmw::MetricValueKind::UInt64);

    py::class_<dmw::MetricValue>(module, "MetricValue")
        .def_property_readonly("valid", &dmw::MetricValue::valid)
        .def_property_readonly("kind", &dmw::MetricValue::kind)
        .def_property_readonly("unit", &dmw::MetricValue::unit)
        .def("as_float64", [](const dmw::MetricValue& self) { return unwrap(self.as_float64()); })
        .def("as_uint64", [](const dmw::MetricValue& self) { return unwrap(self.as_uint64()); });

    py::class_<dmw::SteadyTimePoint>(module, "SteadyTimePoint")
        .def_readonly("nanoseconds", &dmw::SteadyTimePoint::nanoseconds);

    py::class_<dmw::MetricSample>(module, "MetricSample")
        .def_readonly("kind", &dmw::MetricSample::kind)
        .def_readonly("target", &dmw::MetricSample::target)
        .def_readonly("value", &dmw::MetricSample::value)
        .def_readonly("observed_at", &dmw::MetricSample::observed_at);

    py::class_<dmw::MetricBin>(module, "MetricBin")
        .def_readonly("begin", &dmw::MetricBin::begin)
        .def_readonly("end", &dmw::MetricBin::end)
        .def_readonly("has_value", &dmw::MetricBin::has_value)
        .def_readonly("value", &dmw::MetricBin::value)
        .def_readonly("source_sample_count", &dmw::MetricBin::source_sample_count);

    py::class_<dmw::StatisticsSnapshot>(module, "StatisticsSnapshot")
        .def_readonly("availability", &dmw::StatisticsSnapshot::availability)
        .def_readonly("kind", &dmw::StatisticsSnapshot::kind)
        .def_readonly("target", &dmw::StatisticsSnapshot::target)
        .def_readonly("aggregation", &dmw::StatisticsSnapshot::aggregation)
        .def_readonly("raw_samples", &dmw::StatisticsSnapshot::raw_samples)
        .def_readonly("bins", &dmw::StatisticsSnapshot::bins)
        .def_readonly("diagnostic", &dmw::StatisticsSnapshot::diagnostic);

    py::class_<dmw::MetricQuery>(module, "MetricQuery")
        .def(py::init<>())
        .def_readwrite("kind", &dmw::MetricQuery::kind)
        .def_readwrite("target", &dmw::MetricQuery::target)
        .def_property("window_sec",
            [](const dmw::MetricQuery& q) { return static_cast<double>(q.window.count()) * 1e-9; },
            [](dmw::MetricQuery& q, double s) {
                q.window = std::chrono::nanoseconds(static_cast<std::int64_t>(s * 1e9));
            })
        .def_readwrite("aggregation", &dmw::MetricQuery::aggregation)
        .def_readwrite("bins", &dmw::MetricQuery::bins);

    py::class_<dmw::ObservabilityOptions>(module, "ObservabilityOptions")
        .def(py::init<>())
        .def_readwrite("collect_native_statistics", &dmw::ObservabilityOptions::collect_native_statistics)
        .def_readwrite("publish_local_statistics", &dmw::ObservabilityOptions::publish_local_statistics)
        .def_readwrite("metrics", &dmw::ObservabilityOptions::metrics)
        .def_readwrite("max_series", &dmw::ObservabilityOptions::max_series)
        .def_readwrite("max_samples_per_series", &dmw::ObservabilityOptions::max_samples_per_series);

    // --- Deployment / Shutdown info ---
    py::enum_<dmw::ShutdownState>(module, "ShutdownState")
        .value("ACTIVE", dmw::ShutdownState::Active)
        .value("SHUTTING_DOWN", dmw::ShutdownState::ShuttingDown)
        .value("SHUTDOWN", dmw::ShutdownState::Shutdown)
        .value("DESTROYED", dmw::ShutdownState::Destroyed)
        .value("FAULT_RETAINED", dmw::ShutdownState::FaultRetained);

    py::class_<dmw::ShutdownInfo>(module, "ShutdownInfo")
        .def_readonly("state", &dmw::ShutdownInfo::state)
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

    // --- Generic Publisher & Subscription ---
    auto gpub = py::class_<NativeGenericPublisher, std::shared_ptr<NativeGenericPublisher>>(
        module, "_GenericPublisher");
    gpub.def(py::init<std::shared_ptr<NativeNode>, const std::string&, const dmw::RuntimeType&, const dmw::Qos&>(),
             py::call_guard<py::gil_scoped_release>())
        .def("publish", &NativeGenericPublisher::publish, py::call_guard<py::gil_scoped_release>())
        .def("actual_qos", &NativeGenericPublisher::actual_qos, py::call_guard<py::gil_scoped_release>())
        .def("matched_subscriber_count", &NativeGenericPublisher::matched_subscriber_count,
             py::call_guard<py::gil_scoped_release>())
        .def("quiescent", [](const NativeGenericPublisher& self) { return self.backing()->quiescent(); })
        .def("retire_binding", [](const NativeGenericPublisher&) {})
        .def_property_readonly("topic_name", &NativeGenericPublisher::topic_name);
    bind_lifecycle(gpub);

    auto gsub = py::class_<NativeGenericSubscription, NativeWaitable, std::shared_ptr<NativeGenericSubscription>>(
        module, "_GenericSubscription");
    gsub.def(py::init<std::shared_ptr<NativeNode>, const std::string&, const dmw::RuntimeType&, const dmw::Qos&>(),
             py::call_guard<py::gil_scoped_release>())
        .def("work_lease", [](NativeGenericSubscription& self) -> std::shared_ptr<WorkPin> {
            return std::make_shared<TypedWorkPin<dmw::GenericSubscriber>>(self.backing()->work());
        }, py::call_guard<py::gil_scoped_release>())
        .def("dispatch_lease", &NativeGenericSubscription::pin_dispatch,
             py::call_guard<py::gil_scoped_release>())
        .def("take", &NativeGenericSubscription::take, py::call_guard<py::gil_scoped_release>())
        .def("take_with_pin", &NativeGenericSubscription::take_with_pin,
             py::call_guard<py::gil_scoped_release>())
        .def("actual_qos", &NativeGenericSubscription::actual_qos,
             py::call_guard<py::gil_scoped_release>())
        .def("matched_publisher_count", &NativeGenericSubscription::matched_publisher_count,
             py::call_guard<py::gil_scoped_release>())
        .def("retire_binding", &NativeGenericSubscription::retire_binding);
    bind_lifecycle(gsub);

    // --- Context extension & public CDR bridge functions ---
    module.def("_ctx_prepare_type_resolution", [](NativeContext& ctx) {
        return unwrap(ctx.operation()->prepare_type_resolution());
    }, py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_resolve_runtime_type", [](NativeContext& ctx, const dmw::TypeIdentity& id,
                                               std::optional<double> timeout_sec) {
        return unwrap(ctx.operation()->resolve_runtime_type(id, to_wait_timeout(timeout_sec)));
    }, py::arg("ctx"), py::arg("identity"), py::arg("timeout_sec") = py::none(),
       py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_resolve_runtime_type_token", [](NativeContext& ctx, const dmw::TypeIdentity& id,
                                                     std::optional<double> timeout_sec,
                                                     const dmw::TypeResolutionToken& token) {
        return unwrap(ctx.operation()->resolve_runtime_type(id, to_wait_timeout(timeout_sec), token));
    }, py::arg("ctx"), py::arg("identity"), py::arg("timeout_sec"), py::arg("token"),
       py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_resolve_topic_type", [](NativeContext& ctx, const std::string& topic_name,
                                             std::optional<double> timeout_sec) {
        return unwrap(ctx.operation()->resolve_topic_type(topic_name, to_wait_timeout(timeout_sec)));
    }, py::arg("ctx"), py::arg("topic_name"), py::arg("timeout_sec") = py::none(),
       py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_resolve_topic_type_token", [](NativeContext& ctx, const std::string& topic_name,
                                                   std::optional<double> timeout_sec,
                                                   const dmw::TypeResolutionToken& token) {
        return unwrap(ctx.operation()->resolve_topic_type(topic_name, to_wait_timeout(timeout_sec), token));
    }, py::arg("ctx"), py::arg("topic_name"), py::arg("timeout_sec"), py::arg("token"),
       py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_interrupt_type_resolution",
        [](NativeContext& ctx, const dmw::TypeResolutionToken& token) {
            unwrap(ctx.operation()->interrupt_type_resolution(token));
        }, py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_interrupt_type_resolutions", [](NativeContext& ctx) {
        unwrap(ctx.operation()->interrupt_type_resolutions());
    }, py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_import_type_archive", [](NativeContext& ctx, const dmw::TypeArchive& archive) {
        return unwrap(ctx.operation()->import_type_archive(archive));
    }, py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_make_owned_payload", [](NativeContext& ctx, py::buffer data) {
        auto info = data.request();
        auto bv = buffer_view(info);
        py::gil_scoped_release release;
        return unwrap(ctx.operation()->make_owned_payload(bv));
    });

    module.def("_ctx_metric_targets", [](NativeContext& ctx, dmw::MetricKind kind) {
        return unwrap(ctx.operation()->metric_targets(kind));
    }, py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_query_statistics", [](NativeContext& ctx, const dmw::MetricQuery& query) {
        return unwrap(ctx.operation()->query_statistics(query));
    }, py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_extension_diagnostics", [](NativeContext& ctx) {
        return ctx.operation()->extension_diagnostics();
    }, py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_effective_deployment", [](NativeContext& ctx) {
        return unwrap(ctx.operation()->effective_deployment());
    }, py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_shutdown_info", [](NativeContext& ctx) {
        return ctx.operation()->shutdown_info();
    }, py::call_guard<py::gil_scoped_release>());

    module.def("_ctx_serialize_message",
        [](NativeContext& ctx, const std::shared_ptr<const MessageBindingHandle>& handle,
           const dmw::TopicIdentity& topic, const OwnedSample& sample) {
            if (!handle || sample.binding().get() != handle.get()) {
                throw MiddlewareFailure(
                    dmw::Error(dmw::ErrorCode::TypeMismatch, "OwnedSample binding mismatch"));
            }
            return unwrap(ctx.operation()->serialize_message(handle->type, topic, sample.get()));
        }, py::call_guard<py::gil_scoped_release>());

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
