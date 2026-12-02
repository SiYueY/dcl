#ifndef DMW_GENERIC_INSTANCE_KEY_HPP_
#define DMW_GENERIC_INSTANCE_KEY_HPP_

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "dmw/byte_view.hpp"
#include "dmw/type_identity.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {

namespace detail {
class GenericInstanceKeyAccess;
}  // namespace detail

struct KeyHash {
    static constexpr std::size_t Size = 16;

    std::array<std::uint8_t, Size> bytes{};
};

inline bool operator==(const KeyHash& lhs, const KeyHash& rhs) noexcept {
    return lhs.bytes == rhs.bytes;
}

inline bool operator!=(const KeyHash& lhs, const KeyHash& rhs) noexcept {
    return !(lhs == rhs);
}

class DMW_PUBLIC GenericInstanceKey {
public:
    GenericInstanceKey() noexcept = default;

    GenericInstanceKey(const GenericInstanceKey&) noexcept = default;
    GenericInstanceKey& operator=(const GenericInstanceKey&) noexcept = default;
    GenericInstanceKey(GenericInstanceKey&&) noexcept = default;
    GenericInstanceKey& operator=(GenericInstanceKey&&) noexcept = default;

    bool valid() const noexcept;

    const TypeIdentity& type() const noexcept;

    ByteView canonical_key_bytes() const noexcept;

    const KeyHash& key_hash() const noexcept;

private:
    friend class detail::GenericInstanceKeyAccess;

    class Impl;

    explicit GenericInstanceKey(std::shared_ptr<const Impl> impl) noexcept
    : impl_(std::move(impl)) {}

    std::shared_ptr<const Impl> impl_;
};

class DMW_PUBLIC GenericInstanceIdentity {
public:
    GenericInstanceIdentity() noexcept = default;

    GenericInstanceIdentity(const GenericInstanceIdentity&) noexcept = default;
    GenericInstanceIdentity& operator=(const GenericInstanceIdentity&) noexcept = default;
    GenericInstanceIdentity(GenericInstanceIdentity&&) noexcept = default;
    GenericInstanceIdentity& operator=(GenericInstanceIdentity&&) noexcept = default;

    bool has_key_hash() const noexcept;

    const KeyHash& key_hash() const noexcept;

    bool has_key() const noexcept;

    const GenericInstanceKey& key() const noexcept;

private:
    friend class detail::GenericInstanceKeyAccess;

    class Impl;

    explicit GenericInstanceIdentity(std::shared_ptr<const Impl> impl) noexcept
    : impl_(std::move(impl)) {}

    std::shared_ptr<const Impl> impl_;
};

}  // namespace dmw

#endif  // DMW_GENERIC_INSTANCE_KEY_HPP_
