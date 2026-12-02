#ifndef DMW_RUNTIME_TYPE_HPP_
#define DMW_RUNTIME_TYPE_HPP_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "dmw/result.hpp"
#include "dmw/type_archive.hpp"
#include "dmw/type_identity.hpp"
#include "dmw/type_schema.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {

class Context;

namespace detail {
class RuntimeTypeAccess;
}  // namespace detail

using MemberId = std::uint32_t;

struct MemberInfo {
    MemberId id{0};
    std::string name;
    TypeIdentifierValue type_identifier;
    bool key{false};
};

class DMW_PUBLIC RuntimeType {
public:
    RuntimeType(const RuntimeType&) noexcept = default;
    RuntimeType& operator=(const RuntimeType&) noexcept = default;
    RuntimeType(RuntimeType&&) noexcept = default;
    RuntimeType& operator=(RuntimeType&&) noexcept = default;

    const TypeIdentity& identity() const noexcept;

    Result<TypeSchema> schema(SchemaFormat format) const;

    Result<std::vector<MemberInfo>> members() const;

    Result<std::vector<MemberInfo>> key_members() const;

    Result<TypeArchive> export_archive() const;

private:
    friend class Context;
    friend class detail::RuntimeTypeAccess;

    class Impl;

    explicit RuntimeType(std::shared_ptr<const Impl> impl) noexcept
    : impl_(std::move(impl)) {}

    std::shared_ptr<const Impl> impl_;
};

class DMW_PUBLIC TypeResolutionToken {
public:
    TypeResolutionToken() noexcept = default;

    ~TypeResolutionToken() noexcept;

    TypeResolutionToken(const TypeResolutionToken&) = delete;
    TypeResolutionToken& operator=(const TypeResolutionToken&) = delete;

    TypeResolutionToken(TypeResolutionToken&&) noexcept;
    TypeResolutionToken& operator=(TypeResolutionToken&&) noexcept;

    bool valid() const noexcept;

private:
    friend class Context;
    friend class detail::RuntimeTypeAccess;

    class Impl;

    explicit TypeResolutionToken(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> impl_;
};

}  // namespace dmw

#endif  // DMW_RUNTIME_TYPE_HPP_
