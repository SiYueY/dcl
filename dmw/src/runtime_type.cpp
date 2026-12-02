#include "dmw/runtime_type.hpp"

#include <mutex>

#include "dmw/error.hpp"
#include "impl/runtime_type_access.hpp"

namespace dmw {

class RuntimeType::Impl {
public:
    Impl(
        TypeIdentity id,
        std::shared_ptr<const impl::TypeModel> mdl,
        std::shared_ptr<impl::ExtensionRuntime> rt,
        std::shared_ptr<impl::TypeIdentityRelations> rels,
        std::shared_ptr<impl::TypeIdentityRelations::Facts> f,
        eprosima::fastrtps::types::TypeObject complete_obj,
        impl::BudgetPool::Lease desc_lease) noexcept
    : identity(std::move(id)),
      model(std::move(mdl)),
      runtime(std::move(rt)),
      relations(std::move(rels)),
      facts(std::move(f)),
      complete_object(std::move(complete_obj)),
      descriptor_lease(std::move(desc_lease)) {}

    TypeIdentity identity;
    std::shared_ptr<const impl::TypeModel> model;
    std::shared_ptr<impl::ExtensionRuntime> runtime;
    std::shared_ptr<impl::TypeIdentityRelations> relations;
    std::shared_ptr<impl::TypeIdentityRelations::Facts> facts;
    eprosima::fastrtps::types::TypeObject complete_object;
    impl::BudgetPool::Lease descriptor_lease;

    mutable std::mutex schema_mutex;
    mutable std::optional<TypeSchema> cached_omg_idl;
    mutable impl::BudgetPool::Lease cached_idl_lease;
};

class TypeResolutionToken::Impl {
public:
    explicit Impl(std::shared_ptr<impl::WaiterSlot> s) noexcept : slot(std::move(s)) {}
    ~Impl() noexcept {
        if (!slot) return;
        std::lock_guard<std::mutex> lock(slot->mutex);
        if (slot->state == impl::WaiterSlot::State::Prepared ||
            slot->state == impl::WaiterSlot::State::Interrupted ||
            slot->state == impl::WaiterSlot::State::Retired) {
            slot->state = impl::WaiterSlot::State::Retired;
            slot->release_slot();
        }
    }

    std::shared_ptr<impl::WaiterSlot> slot;
};

const TypeIdentity& RuntimeType::identity() const noexcept {
    static const TypeIdentity empty;
    return impl_ ? impl_->identity : empty;
}

Result<TypeSchema> RuntimeType::schema(SchemaFormat format) const {
    if (!impl_ || !impl_->model) {
        return Result<TypeSchema>::failure(
            Error(ErrorCode::InvalidState, "RuntimeType is moved-from or invalid"));
    }
    if (format != SchemaFormat::OmgIdl) {
        return Result<TypeSchema>::failure(Error(
            ErrorCode::Unsupported,
            "Only SchemaFormat::OmgIdl can be derived from runtime TypeObject metadata"));
    }

    std::lock_guard<std::mutex> lock(impl_->schema_mutex);
    if (impl_->cached_omg_idl.has_value()) {
        return Result<TypeSchema>::success(*impl_->cached_omg_idl);
    }

    const std::size_t max_bytes =
        impl_->runtime ? impl_->runtime->policy().max_schema_bytes : (1024U * 1024U);
    auto rendered = impl::render_omg_idl(*impl_->model, max_bytes);
    if (!rendered) return Result<TypeSchema>::failure(rendered.error());

    impl::BudgetPool::Lease lease;
    if (impl_->runtime) {
        auto res = impl::BudgetPool::reserve(
            impl_->runtime->schema_cache_pool(), rendered.value().size());
        if (!res) return Result<TypeSchema>::failure(res.error());
        lease = std::move(res.value());
    }

    TypeSchema schema_val{SchemaFormat::OmgIdl, std::move(rendered.value())};
    impl_->cached_omg_idl = schema_val;
    impl_->cached_idl_lease = std::move(lease);
    return Result<TypeSchema>::success(std::move(schema_val));
}

Result<std::vector<MemberInfo>> RuntimeType::members() const {
    if (!impl_ || !impl_->model) {
        return Result<std::vector<MemberInfo>>::failure(
            Error(ErrorCode::InvalidState, "RuntimeType is moved-from or invalid"));
    }
    std::vector<MemberInfo> out;
    out.reserve(impl_->model->fields.size());
    for (const auto& f : impl_->model->fields) {
        out.push_back(MemberInfo{f.id, f.name, f.type_identifier, f.key});
    }
    return Result<std::vector<MemberInfo>>::success(std::move(out));
}

Result<std::vector<MemberInfo>> RuntimeType::key_members() const {
    if (!impl_ || !impl_->model) {
        return Result<std::vector<MemberInfo>>::failure(
            Error(ErrorCode::InvalidState, "RuntimeType is moved-from or invalid"));
    }
    std::vector<MemberInfo> out;
    for (const auto& f : impl_->model->fields) {
        if (f.key) {
            out.push_back(MemberInfo{f.id, f.name, f.type_identifier, true});
        }
    }
    return Result<std::vector<MemberInfo>>::success(std::move(out));
}

Result<TypeArchive> RuntimeType::export_archive() const {
    if (!impl_ || !impl_->model) {
        return Result<TypeArchive>::failure(
            Error(ErrorCode::InvalidState, "RuntimeType is moved-from or invalid"));
    }
    return Result<TypeArchive>::failure(
        Error(ErrorCode::Unsupported, "TypeArchive export is pending S2-12"));
}

TypeResolutionToken::TypeResolutionToken(std::unique_ptr<Impl> impl) noexcept
: impl_(std::move(impl)) {}

TypeResolutionToken::~TypeResolutionToken() noexcept = default;
TypeResolutionToken::TypeResolutionToken(TypeResolutionToken&&) noexcept = default;
TypeResolutionToken& TypeResolutionToken::operator=(TypeResolutionToken&&) noexcept = default;

bool TypeResolutionToken::valid() const noexcept {
    if (!impl_ || !impl_->slot) return false;
    std::lock_guard<std::mutex> lock(impl_->slot->mutex);
    return impl_->slot->state == impl::WaiterSlot::State::Prepared ||
           impl_->slot->state == impl::WaiterSlot::State::Active;
}

namespace detail {

RuntimeType RuntimeTypeAccess::create(
    TypeIdentity identity,
    std::shared_ptr<const dmw::impl::TypeModel> model,
    std::shared_ptr<dmw::impl::ExtensionRuntime> runtime,
    std::shared_ptr<dmw::impl::TypeIdentityRelations> relations,
    std::shared_ptr<dmw::impl::TypeIdentityRelations::Facts> facts,
    eprosima::fastrtps::types::TypeObject complete_object,
    dmw::impl::BudgetPool::Lease descriptor_lease) {
    return RuntimeType(std::make_shared<const RuntimeType::Impl>(
        std::move(identity), std::move(model), std::move(runtime), std::move(relations),
        std::move(facts), std::move(complete_object), std::move(descriptor_lease)));
}

bool RuntimeTypeAccess::valid(const RuntimeType& type) noexcept {
    return type.impl_ != nullptr && type.impl_->model != nullptr && type.impl_->identity.valid();
}

const std::shared_ptr<const dmw::impl::TypeModel>& RuntimeTypeAccess::model(
    const RuntimeType& type) noexcept {
    static const std::shared_ptr<const dmw::impl::TypeModel> empty;
    return type.impl_ ? type.impl_->model : empty;
}

const std::shared_ptr<dmw::impl::ExtensionRuntime>& RuntimeTypeAccess::runtime(
    const RuntimeType& type) noexcept {
    static const std::shared_ptr<dmw::impl::ExtensionRuntime> empty;
    return type.impl_ ? type.impl_->runtime : empty;
}

const std::shared_ptr<dmw::impl::TypeIdentityRelations>& RuntimeTypeAccess::relations(
    const RuntimeType& type) noexcept {
    static const std::shared_ptr<dmw::impl::TypeIdentityRelations> empty;
    return type.impl_ ? type.impl_->relations : empty;
}

const std::shared_ptr<dmw::impl::TypeIdentityRelations::Facts>& RuntimeTypeAccess::facts(
    const RuntimeType& type) noexcept {
    static const std::shared_ptr<dmw::impl::TypeIdentityRelations::Facts> empty;
    return type.impl_ ? type.impl_->facts : empty;
}

const eprosima::fastrtps::types::TypeObject& RuntimeTypeAccess::complete_object(
    const RuntimeType& type) noexcept {
    static const eprosima::fastrtps::types::TypeObject empty;
    return type.impl_ ? type.impl_->complete_object : empty;
}

TypeResolutionToken RuntimeTypeAccess::create_token(std::shared_ptr<dmw::impl::WaiterSlot> slot) {
    return TypeResolutionToken(std::make_unique<TypeResolutionToken::Impl>(std::move(slot)));
}

std::shared_ptr<dmw::impl::WaiterSlot> RuntimeTypeAccess::token_slot(
    const TypeResolutionToken& token) noexcept {
    return token.impl_ ? token.impl_->slot : nullptr;
}

}  // namespace detail

}  // namespace dmw
