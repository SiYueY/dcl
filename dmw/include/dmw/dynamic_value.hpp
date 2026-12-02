#ifndef DMW_DYNAMIC_VALUE_HPP_
#define DMW_DYNAMIC_VALUE_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "dmw/result.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/type_identity.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {

namespace detail {
class DynamicValueAccess;
}  // namespace detail

enum class DynamicKind {
    Boolean,
    SignedInteger,
    UnsignedInteger,
    FloatingPoint,
    String,
    Enum,
    Struct,
    Array,
    Sequence
};

class MemberPathElement {
public:
    enum class Kind {
        Member,
        Index
    };

    static MemberPathElement member(MemberId id) noexcept {
        return MemberPathElement(Kind::Member, static_cast<std::uint64_t>(id));
    }

    static MemberPathElement index(std::size_t index) noexcept {
        return MemberPathElement(Kind::Index, static_cast<std::uint64_t>(index));
    }

    Kind kind() const noexcept { return kind_; }

    MemberId member_id() const noexcept {
        return static_cast<MemberId>(value_);
    }

    std::size_t index() const noexcept {
        return static_cast<std::size_t>(value_);
    }

private:
    MemberPathElement(Kind kind, std::uint64_t value) noexcept
    : kind_(kind), value_(value) {}

    Kind kind_;
    std::uint64_t value_;
};

using MemberPath = std::vector<MemberPathElement>;

class DMW_PUBLIC DynamicValue {
public:
    DynamicValue(const DynamicValue&) noexcept = default;
    DynamicValue& operator=(const DynamicValue&) noexcept = default;
    DynamicValue(DynamicValue&&) noexcept = default;
    DynamicValue& operator=(DynamicValue&&) noexcept = default;

    DynamicKind kind() const noexcept;

    const TypeIdentity& root_type_identity() const noexcept;

    Result<std::size_t> size() const;

    Result<DynamicValue> member(MemberId id) const;

    Result<DynamicValue> member(std::string_view name) const;

    Result<DynamicValue> element(std::size_t index) const;

    Result<std::int64_t> as_int64() const;

    Result<std::uint64_t> as_uint64() const;

    Result<double> as_double() const;

    Result<bool> as_bool() const;

    Result<std::string> as_string() const;

private:
    friend class DynamicValueBuilder;
    friend class detail::DynamicValueAccess;

    class Impl;

    explicit DynamicValue(std::shared_ptr<const Impl> impl) noexcept
    : impl_(std::move(impl)) {}

    std::shared_ptr<const Impl> impl_;
};

class DMW_PUBLIC DynamicValueBuilder {
public:
    static Result<DynamicValueBuilder> create(const RuntimeType& type);

    ~DynamicValueBuilder() noexcept;

    DynamicValueBuilder(const DynamicValueBuilder&) = delete;
    DynamicValueBuilder& operator=(const DynamicValueBuilder&) = delete;

    DynamicValueBuilder(DynamicValueBuilder&&) noexcept;
    DynamicValueBuilder& operator=(DynamicValueBuilder&&) noexcept;

    Result<void> set(const MemberPath& path, const DynamicValue& value);

    Result<void> resize(const MemberPath& path, std::size_t size);

    Result<void> append(const MemberPath& path, const DynamicValue& value);

    Result<void> set_bool(const MemberPath& path, bool value);

    Result<void> set_int64(const MemberPath& path, std::int64_t value);

    Result<void> set_uint64(const MemberPath& path, std::uint64_t value);

    Result<void> set_double(const MemberPath& path, double value);

    Result<void> set_string(const MemberPath& path, std::string_view value);

    Result<void> append_bool(const MemberPath& path, bool value);

    Result<void> append_int64(const MemberPath& path, std::int64_t value);

    Result<void> append_uint64(const MemberPath& path, std::uint64_t value);

    Result<void> append_double(const MemberPath& path, double value);

    Result<void> append_string(const MemberPath& path, std::string_view value);

    Result<DynamicValue> build() const;

private:
    class Impl;

    explicit DynamicValueBuilder(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> impl_;
};

}  // namespace dmw

#endif  // DMW_DYNAMIC_VALUE_HPP_
