#include "dmw/type_identity.hpp"

#include <algorithm>
#include <string>
#include <vector>

#include "impl/type_identity.hpp"

namespace dmw {

class TypeIdentifierValue::Impl {
public:
    explicit Impl(std::vector<std::uint8_t> bytes) : bytes(std::move(bytes)) {}
    const std::vector<std::uint8_t> bytes;
};

class TypeIdentity::Impl {
public:
    Impl(std::string name, TypeIdentifierValue minimal, TypeIdentifierValue complete)
    : name(std::move(name)), minimal(std::move(minimal)), complete(std::move(complete)) {}
    const std::string name;
    const TypeIdentifierValue minimal;
    const TypeIdentifierValue complete;
};

bool TypeIdentifierValue::valid() const noexcept { return impl_ && !impl_->bytes.empty(); }

ByteView TypeIdentifierValue::bytes() const noexcept {
    return impl_ ? ByteView(impl_->bytes.data(), impl_->bytes.size()) : ByteView{};
}

bool operator==(const TypeIdentifierValue& lhs, const TypeIdentifierValue& rhs) noexcept {
    if (!lhs.valid() && !rhs.valid()) return true;
    if (!lhs.valid() || !rhs.valid()) return false;
    const auto a = lhs.bytes();
    const auto b = rhs.bytes();
    return a.size() == b.size() && std::equal(a.data(), a.data() + a.size(), b.data());
}

bool TypeIdentity::valid() const noexcept { return impl_ && !impl_->name.empty(); }

std::string_view TypeIdentity::wire_type_name() const noexcept {
    return impl_ ? std::string_view(impl_->name) : std::string_view{};
}

TypeIdentityLevel TypeIdentity::level() const noexcept {
    const bool minimal = minimal_identifier().valid();
    const bool complete = complete_identifier().valid();
    return minimal ? (complete ? TypeIdentityLevel::CompleteAndMinimal : TypeIdentityLevel::Minimal)
                   : (complete ? TypeIdentityLevel::Complete : TypeIdentityLevel::NameOnly);
}

const TypeIdentifierValue& TypeIdentity::minimal_identifier() const noexcept {
    static const TypeIdentifierValue missing;
    return impl_ ? impl_->minimal : missing;
}

const TypeIdentifierValue& TypeIdentity::complete_identifier() const noexcept {
    static const TypeIdentifierValue missing;
    return impl_ ? impl_->complete : missing;
}

namespace detail {

TypeIdentifierValue TypeIdentityAccess::create_identifier(std::vector<std::uint8_t> bytes) {
    if (bytes.empty()) return TypeIdentifierValue{};
    return TypeIdentifierValue(std::make_shared<const TypeIdentifierValue::Impl>(std::move(bytes)));
}

TypeIdentity TypeIdentityAccess::create(
    std::string name, std::vector<std::uint8_t> minimal, std::vector<std::uint8_t> complete) {
    return TypeIdentity(std::make_shared<const TypeIdentity::Impl>(
        std::move(name), create_identifier(std::move(minimal)),
        create_identifier(std::move(complete))));
}

}  // namespace detail

namespace impl {

TypeIdentity TypeIdentityAccess::create(
    std::string name, std::vector<std::uint8_t> minimal, std::vector<std::uint8_t> complete) {
    return dmw::detail::TypeIdentityAccess::create(
        std::move(name), std::move(minimal), std::move(complete));
}

bool equal_identifiers(const TypeIdentifierValue& left, const TypeIdentifierValue& right) noexcept {
    if (!left.valid() || !right.valid()) return false;
    const auto a = left.bytes(), b = right.bytes();
    return a.size() == b.size() && std::equal(a.data(), a.data() + a.size(), b.data());
}

TypeIdentityMatch compare_type_identities(
    const TypeIdentity& left, const TypeIdentity& right) noexcept {
    if (!left.valid() || !right.valid()) return TypeIdentityMatch::Unknown;
    if (left.complete_identifier().valid() && right.complete_identifier().valid())
        return equal_identifiers(left.complete_identifier(), right.complete_identifier())
                   ? TypeIdentityMatch::Same
                   : TypeIdentityMatch::Different;
    if (!left.complete_identifier().valid() && !right.complete_identifier().valid() &&
        left.minimal_identifier().valid() && right.minimal_identifier().valid())
        return equal_identifiers(left.minimal_identifier(), right.minimal_identifier())
                   ? TypeIdentityMatch::Same
                   : TypeIdentityMatch::Different;
    return TypeIdentityMatch::Unknown;
}

}  // namespace impl
}  // namespace dmw
