#pragma once

#include <dclcpp/dds.hpp>

#include <pybind11/pybind11.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>

namespace dclpy {

inline constexpr std::uint32_t kTypeFactoryAbiVersion = 1;
inline constexpr const char* kTypeFactoryCapsuleName = "dclpy.type_factory.v1";

struct TypeFactoryVTable {
    std::uint32_t abi_version = kTypeFactoryAbiVersion;
    dclcpp::MessageTypeDescriptor descriptor{};
    void* (*create_sample)() noexcept = nullptr;
    void (*destroy_sample)(void*) noexcept = nullptr;
    void* (*clone_sample)(const void*) noexcept = nullptr;
    bool (*copy_from_python)(PyObject*, void*) = nullptr;
    PyObject* (*to_python)(const void*) = nullptr;
    bool (*copy_to_python)(const void*, PyObject*) = nullptr;
};

inline const TypeFactoryVTable* resolve_type_factory(const pybind11::handle& type_object) {
    PyObject* attribute = PyObject_GetAttrString(type_object.ptr(), "_dclpy_factory");
    if (!attribute) {
        PyErr_Clear();
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter,
            "message type must define a _dclpy_factory capsule attribute");
    }
    pybind11::object factory = pybind11::reinterpret_steal<pybind11::object>(attribute);
    if (!PyCapsule_CheckExact(factory.ptr())) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter, "_dclpy_factory must be a type-factory capsule");
    }
    auto* table = static_cast<const TypeFactoryVTable*>(
        PyCapsule_GetPointer(factory.ptr(), kTypeFactoryCapsuleName));
    if (!table) {
        PyErr_Clear();
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "invalid dclpy type-factory capsule");
    }
    if (table->abi_version != kTypeFactoryAbiVersion) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::InconsistentPolicy, "unsupported dclpy type-factory ABI version");
    }
    if (!table->descriptor.create_topic_data_type || !table->descriptor.destroy_topic_data_type ||
        !table->create_sample || !table->destroy_sample || !table->clone_sample ||
        !table->copy_from_python || !table->to_python || !table->copy_to_python) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter, "incomplete dclpy type-factory function table");
    }
    return table;
}

class OwnedSample {
public:
    explicit OwnedSample(const TypeFactoryVTable* factory) : factory_(factory) {
        if (!factory_) throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "invalid type factory");
        data_ = factory_->create_sample();
        if (!data_) {
            throw dclcpp::Error(
                dclcpp::ErrorCode::OutOfResources, "failed to create message sample");
        }
    }
    ~OwnedSample() {
        if (data_ && factory_ && factory_->destroy_sample) factory_->destroy_sample(data_);
    }
    OwnedSample(const OwnedSample&) = delete;
    OwnedSample& operator=(const OwnedSample&) = delete;
    void* get() const noexcept { return data_; }

private:
    const TypeFactoryVTable* factory_;
    void* data_ = nullptr;
};

template <class PubSubType>
inline pybind11::capsule make_type_factory() {
    using Message = typename PubSubType::type;
    static const TypeFactoryVTable table{
        kTypeFactoryAbiVersion,
        dclcpp::MessageTypeDescriptor{
            []() -> void* { return new PubSubType(); },
            [](void* pointer) noexcept { delete static_cast<PubSubType*>(pointer); }},
        []() noexcept -> void* {
            try {
                return new Message();
            } catch (...) {
                return nullptr;
            }
        },
        [](void* pointer) noexcept { delete static_cast<Message*>(pointer); },
        [](const void* source) noexcept -> void* {
            if (!source) return nullptr;
            try {
                return new Message(*static_cast<const Message*>(source));
            } catch (...) {
                return nullptr;
            }
        },
        [](PyObject* value, void* sample) -> bool {
            if (!value || !sample) {
                PyErr_SetString(PyExc_TypeError, "message value is invalid");
                return false;
            }
            try {
                Message converted = pybind11::cast<Message>(pybind11::handle(value));
                *static_cast<Message*>(sample) = std::move(converted);
                return true;
            } catch (pybind11::error_already_set& error) {
                error.restore();
                return false;
            } catch (pybind11::cast_error& error) {
                PyErr_SetString(PyExc_TypeError, error.what());
                return false;
            } catch (const std::exception& error) {
                PyErr_SetString(PyExc_ValueError, error.what());
                return false;
            } catch (...) {
                PyErr_SetString(PyExc_RuntimeError, "message conversion failed");
                return false;
            }
        },
        [](const void* sample) -> PyObject* {
            if (!sample) {
                PyErr_SetString(PyExc_ValueError, "message sample is null");
                return nullptr;
            }
            try {
                return pybind11::cast(*static_cast<const Message*>(sample)).release().ptr();
            } catch (pybind11::error_already_set& error) {
                error.restore();
                return nullptr;
            } catch (const std::exception& error) {
                PyErr_SetString(PyExc_RuntimeError, error.what());
                return nullptr;
            } catch (...) {
                PyErr_SetString(PyExc_RuntimeError, "message conversion failed");
                return nullptr;
            }
        },
        [](const void* sample, PyObject* target) -> bool {
            if (!sample || !target) {
                PyErr_SetString(PyExc_TypeError, "message target is invalid");
                return false;
            }
            try {
                auto& message = pybind11::cast<Message&>(pybind11::handle(target));
                message = *static_cast<const Message*>(sample);
                return true;
            } catch (pybind11::error_already_set& error) {
                error.restore();
                return false;
            } catch (pybind11::cast_error& error) {
                PyErr_SetString(PyExc_TypeError, error.what());
                return false;
            } catch (const std::exception& error) {
                PyErr_SetString(PyExc_ValueError, error.what());
                return false;
            } catch (...) {
                PyErr_SetString(PyExc_RuntimeError, "message conversion failed");
                return false;
            }
        }};
    return pybind11::capsule(const_cast<TypeFactoryVTable*>(&table), kTypeFactoryCapsuleName);
}

}  // namespace dclpy
