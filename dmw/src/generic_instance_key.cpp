#include "dmw/generic_instance_key.hpp"

#include "dmw/error.hpp"
#include "impl/generic_sample_access.hpp"

namespace dmw {

class GenericInstanceKey::Impl {
public:
    Impl(
        TypeIdentity type, std::vector<std::uint8_t> bytes, KeyHash hash,
        impl::BudgetPool::Lease lease) noexcept
    : type_(std::move(type)),
      bytes_(std::move(bytes)),
      hash_(hash),
      lease_(std::move(lease)) {}

    TypeIdentity type_;
    std::vector<std::uint8_t> bytes_;
    KeyHash hash_{};
    impl::BudgetPool::Lease lease_;
};

class GenericInstanceIdentity::Impl {
public:
    explicit Impl(KeyHash hash) noexcept : has_hash_(true), hash_(hash) {}
    explicit Impl(GenericInstanceKey key) noexcept
    : has_hash_(true), hash_(key.key_hash()), has_key_(true), key_(std::move(key)) {}

    bool has_hash_{false};
    KeyHash hash_{};
    bool has_key_{false};
    GenericInstanceKey key_;
};

bool GenericInstanceKey::valid() const noexcept { return impl_ != nullptr && impl_->type_.valid(); }

const TypeIdentity& GenericInstanceKey::type() const noexcept {
    static const TypeIdentity empty;
    return impl_ ? impl_->type_ : empty;
}

ByteView GenericInstanceKey::canonical_key_bytes() const noexcept {
    if (!impl_) return ByteView{};
    return ByteView(impl_->bytes_.data(), impl_->bytes_.size());
}

const KeyHash& GenericInstanceKey::key_hash() const noexcept {
    static const KeyHash empty{};
    return impl_ ? impl_->hash_ : empty;
}

bool GenericInstanceIdentity::has_key_hash() const noexcept {
    return impl_ != nullptr && impl_->has_hash_;
}

const KeyHash& GenericInstanceIdentity::key_hash() const noexcept {
    static const KeyHash empty{};
    return impl_ ? impl_->hash_ : empty;
}

bool GenericInstanceIdentity::has_key() const noexcept {
    return impl_ != nullptr && impl_->has_key_;
}

const GenericInstanceKey& GenericInstanceIdentity::key() const noexcept {
    static const GenericInstanceKey empty;
    return impl_ ? impl_->key_ : empty;
}

namespace detail {

Result<GenericInstanceKey> GenericInstanceKeyAccess::create_key(
    TypeIdentity type, std::vector<std::uint8_t> canonical_bytes, KeyHash hash,
    const std::shared_ptr<dmw::impl::BudgetPool>& pool) {
    if (!type.valid()) {
        return Result<GenericInstanceKey>::failure(
            Error(ErrorCode::InvalidArgument, "GenericInstanceKey requires a valid TypeIdentity"));
    }
    auto lease = dmw::impl::BudgetPool::reserve(pool, canonical_bytes.size());
    if (!lease) return Result<GenericInstanceKey>::failure(lease.error());
    try {
        auto impl = std::make_shared<const GenericInstanceKey::Impl>(
            std::move(type), std::move(canonical_bytes), hash, std::move(lease.value()));
        return Result<GenericInstanceKey>::success(GenericInstanceKey(std::move(impl)));
    } catch (const std::bad_alloc&) {
        return Result<GenericInstanceKey>::failure(
            Error(ErrorCode::ResourceExhausted, "Failed to allocate GenericInstanceKey"));
    }
}

GenericInstanceIdentity GenericInstanceKeyAccess::create_empty_identity() noexcept {
    return GenericInstanceIdentity{};
}

GenericInstanceIdentity GenericInstanceKeyAccess::create_hash_identity(KeyHash hash) {
    return GenericInstanceIdentity(std::make_shared<const GenericInstanceIdentity::Impl>(hash));
}

GenericInstanceIdentity GenericInstanceKeyAccess::create_full_identity(GenericInstanceKey key) {
    if (!key.valid()) return GenericInstanceIdentity{};
    return GenericInstanceIdentity(
        std::make_shared<const GenericInstanceIdentity::Impl>(std::move(key)));
}

}  // namespace detail

}  // namespace dmw
