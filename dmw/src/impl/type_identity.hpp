#ifndef DMW_IMPL_TYPE_IDENTITY_HPP_
#define DMW_IMPL_TYPE_IDENTITY_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "dmw/type_identity.hpp"

namespace dmw::detail {

class TypeIdentityAccess {
public:
    static TypeIdentifierValue create_identifier(std::vector<std::uint8_t> bytes);
    static TypeIdentity create(
        std::string wire_name, std::vector<std::uint8_t> minimal,
        std::vector<std::uint8_t> complete);
};

}  // namespace dmw::detail

namespace dmw::impl {

class TypeIdentityAccess {
public:
    // Only validated provider/discovery/archive adapters may supply canonical bytes.
    static TypeIdentifierValue create_identifier(std::vector<std::uint8_t> bytes) {
        return dmw::detail::TypeIdentityAccess::create_identifier(std::move(bytes));
    }
    static TypeIdentity create(
        std::string wire_name, std::vector<std::uint8_t> minimal,
        std::vector<std::uint8_t> complete);
};

bool equal_identifiers(const TypeIdentifierValue& left, const TypeIdentifierValue& right) noexcept;
TypeIdentityMatch compare_type_identities(
    const TypeIdentity& left, const TypeIdentity& right) noexcept;

}  // namespace dmw::impl

#endif  // DMW_IMPL_TYPE_IDENTITY_HPP_
