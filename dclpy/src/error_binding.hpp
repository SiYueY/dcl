#ifndef DCLPY_ERROR_BINDING_HPP_
#define DCLPY_ERROR_BINDING_HPP_

#include <pybind11/pybind11.h>
#include <string_view>

#include "dmw/error.hpp"

namespace dclpy {
pybind11::object make_middleware_exception(dmw::ErrorCode code, std::string_view message);
} // namespace dclpy

#endif // DCLPY_ERROR_BINDING_HPP_
