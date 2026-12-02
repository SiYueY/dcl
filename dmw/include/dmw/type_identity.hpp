#ifndef DMW_TYPE_IDENTITY_HPP_
#define DMW_TYPE_IDENTITY_HPP_

#include <memory>
#include <string_view>
#include <utility>

#include "dmw/byte_view.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {
namespace detail {
class TypeIdentityAccess;
}  // namespace detail
namespace impl {
class TypeIdentityAccess;
}

enum class TypeIdentityLevel { NameOnly, Minimal, Complete, CompleteAndMinimal };
enum class TypeIdentityMatch { Same, Different, Unknown };

class DMW_PUBLIC TypeIdentifierValue {
public:
    TypeIdentifierValue() noexcept = default;
    TypeIdentifierValue(const TypeIdentifierValue&) noexcept = default;
    TypeIdentifierValue& operator=(const TypeIdentifierValue&) noexcept = default;
    TypeIdentifierValue(TypeIdentifierValue&&) noexcept = default;
    TypeIdentifierValue& operator=(TypeIdentifierValue&&) noexcept = default;

    bool valid() const noexcept;
    ByteView bytes() const noexcept;

    friend DMW_PUBLIC bool operator==(
        const TypeIdentifierValue& lhs, const TypeIdentifierValue& rhs) noexcept;

    friend bool operator!=(
        const TypeIdentifierValue& lhs, const TypeIdentifierValue& rhs) noexcept {
        return !(lhs == rhs);
    }

private:
    friend class detail::TypeIdentityAccess;
    friend class impl::TypeIdentityAccess;
    class Impl;
    explicit TypeIdentifierValue(std::shared_ptr<const Impl> impl) noexcept
    : impl_(std::move(impl)) {}
    std::shared_ptr<const Impl> impl_;
};

/// An immutable snapshot of proven identity facts, independent of native storage.
class DMW_PUBLIC TypeIdentity {
public:
    TypeIdentity() noexcept = default;
    TypeIdentity(const TypeIdentity&) noexcept = default;
    TypeIdentity& operator=(const TypeIdentity&) noexcept = default;
    TypeIdentity(TypeIdentity&&) noexcept = default;
    TypeIdentity& operator=(TypeIdentity&&) noexcept = default;

    bool valid() const noexcept;
    std::string_view wire_type_name() const noexcept;
    TypeIdentityLevel level() const noexcept;
    const TypeIdentifierValue& minimal_identifier() const noexcept;
    const TypeIdentifierValue& complete_identifier() const noexcept;

private:
    friend class detail::TypeIdentityAccess;
    friend class impl::TypeIdentityAccess;
    class Impl;
    explicit TypeIdentity(std::shared_ptr<const Impl> impl) noexcept : impl_(std::move(impl)) {}
    std::shared_ptr<const Impl> impl_;
};

}  // namespace dmw

#endif  // DMW_TYPE_IDENTITY_HPP_
