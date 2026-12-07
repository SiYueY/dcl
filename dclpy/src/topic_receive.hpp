#ifndef DCLPY_TOPIC_RECEIVE_HPP_
#define DCLPY_TOPIC_RECEIVE_HPP_

#include <pybind11/pybind11.h>

#include "dmw/message_info.hpp"
#include "type_support.hpp"
#include "response_storage.hpp"

namespace dclpy {
// Owner-only Python receive. Native middleware temporaries remain governed by
// its QoS; the Provider instance is admitted before the destructive read and
// its logical charge follows the actual callback/Task owner.
template <typename Reader>
pybind11::object receive_topic(const std::shared_ptr<const MessageBindingHandle>& type,
                              Reader&& reader, pybind11::object prepaid = pybind11::none(),
                              std::uint64_t entity = 0, bool discard = false) {
    namespace py = pybind11;
    auto storage = prepaid;
    std::shared_ptr<ResponseStorage::Loan> loan;
    OwnedSampleBudget::Lease* reservation = nullptr;
    if (!prepaid.is_none()) {
        loan = prepaid.cast<std::shared_ptr<ResponseStorage::Loan>>();
        if (!loan) throw std::logic_error("Missing receive scratch loan");
        loan->validate_scratch(type->budget, entity);
    } else {
        storage = py::cast(OwnedSampleBudget::Lease{});
        reservation = &storage.cast<OwnedSampleBudget::Lease&>();
        *reservation = OwnedSampleBudget::reserve(type->budget, type->budget->max_sample());
    }
    auto object = py::reinterpret_steal<py::object>(type->binding->create_instance());
    if (!object) throw py::error_already_set();
    auto* sample = type->binding->sample_ptr(object.ptr());
    if (!sample) {
        if (PyErr_Occurred()) throw py::error_already_set();
        throw py::type_error("Provider created an invalid topic receive instance");
    }
    dmw::MessageInfo info;
    if (!unwrap(reader(sample, info))) return py::none();
    const auto bytes = OwnedSample::measure_python(type, object);
    if (bytes > type->budget->max_sample() || discard) {
        type->budget->record_drop();
        return py::none();
    }
    if (loan) loan->check_size(bytes);
    else reservation->shrink(bytes);
    return py::make_tuple(object, info, storage);
}
} // namespace dclpy
#endif // DCLPY_TOPIC_RECEIVE_HPP_
