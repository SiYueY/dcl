#pragma once

#include <type_traits>

namespace dds {

namespace Enum {

template <class Enum>
constexpr auto to_underlying(Enum value) noexcept -> std::underlying_type_t<Enum> {
    static_assert(std::is_enum_v<Enum>, "to_underlying requires an enum type");
    return static_cast<std::underlying_type_t<Enum>>(value);
}

template <class Enum, class Raw>
constexpr Enum from_underlying(Raw value) noexcept {
    static_assert(std::is_enum_v<Enum>, "from_underlying requires an enum result type");
    static_assert(std::is_integral_v<Raw>, "from_underlying requires an integral value");
    return static_cast<Enum>(static_cast<std::underlying_type_t<Enum>>(value));
}

}  // namespace Enum

}  // namespace dds
