#include "dmw/dynamic_value.hpp"

#include <cmath>
#include <limits>
#include <utility>

#include "dmw/error.hpp"
#include "impl/dynamic_value_access.hpp"
#include "impl/runtime_type_access.hpp"

namespace dmw {

namespace impl {

std::size_t estimate_dynamic_node_bytes(const DynamicNode& node) noexcept {
    std::size_t total = sizeof(DynamicNode) + node.str_val.size();
    for (const auto& c : node.children) {
        total += estimate_dynamic_node_bytes(c);
    }
    return total;
}

Result<DynamicNode> make_default_dynamic_node(
    const std::shared_ptr<const TypeModel>& model, std::size_t depth, std::size_t max_depth,
    std::size_t max_seq_elements, std::size_t max_bytes, std::size_t& running_bytes) {
    if (!model) {
        return Result<DynamicNode>::failure(
            Error(ErrorCode::InvalidArgument, "Null TypeModel in DynamicNode"));
    }
    if (depth > max_depth) {
        return Result<DynamicNode>::failure(
            Error(ErrorCode::ResourceExhausted, "DynamicValue depth exceeds limit"));
    }
    if (sizeof(DynamicNode) > max_bytes - running_bytes) {
        return Result<DynamicNode>::failure(
            Error(ErrorCode::ResourceExhausted, "DynamicValue exceeds max_dynamic_value_bytes"));
    }
    running_bytes += sizeof(DynamicNode);

    DynamicNode node;
    node.model = model;
    switch (model->kind) {
        case ModelKind::Enum:
            if (!model->enum_literals.empty()) {
                node.int_val = model->enum_literals.front().value;
            }
            break;
        case ModelKind::Struct:
            node.children.reserve(model->fields.size());
            for (const auto& f : model->fields) {
                auto child = make_default_dynamic_node(
                    f.type, depth + 1, max_depth, max_seq_elements, max_bytes, running_bytes);
                if (!child) return child;
                node.children.push_back(std::move(child.value()));
            }
            break;
        case ModelKind::Array:
            if (model->bound > max_seq_elements) {
                return Result<DynamicNode>::failure(Error(
                    ErrorCode::ResourceExhausted,
                    "Array length exceeds max_dynamic_sequence_elements"));
            }
            node.children.reserve(model->bound);
            for (std::uint32_t i = 0; i < model->bound; ++i) {
                auto child = make_default_dynamic_node(
                    model->element_type, depth + 1, max_depth, max_seq_elements, max_bytes,
                    running_bytes);
                if (!child) return child;
                node.children.push_back(std::move(child.value()));
            }
            break;
        case ModelKind::Sequence:
        default:
            break;
    }
    return Result<DynamicNode>::success(std::move(node));
}

}  // namespace impl

namespace {

bool models_compatible(const impl::TypeModel& a, const impl::TypeModel& b) noexcept {
    if (a.kind != b.kind || a.bound != b.bound || a.name != b.name) return false;
    if (a.kind == impl::ModelKind::Array || a.kind == impl::ModelKind::Sequence) {
        if (!a.element_type || !b.element_type) return false;
        return models_compatible(*a.element_type, *b.element_type);
    }
    if (a.kind == impl::ModelKind::Enum) {
        if (a.enum_literals.size() != b.enum_literals.size()) return false;
        for (std::size_t i = 0; i < a.enum_literals.size(); ++i) {
            if (a.enum_literals[i].name != b.enum_literals[i].name ||
                a.enum_literals[i].value != b.enum_literals[i].value) {
                return false;
            }
        }
        return true;
    }
    if (a.kind == impl::ModelKind::Struct) {
        if (a.fields.size() != b.fields.size()) return false;
        for (std::size_t i = 0; i < a.fields.size(); ++i) {
            if (a.fields[i].id != b.fields[i].id || a.fields[i].name != b.fields[i].name ||
                a.fields[i].key != b.fields[i].key || !a.fields[i].type || !b.fields[i].type ||
                !models_compatible(*a.fields[i].type, *b.fields[i].type)) {
                return false;
            }
        }
        return true;
    }
    return true;
}

Result<void> check_signed_range(impl::ModelKind kind, std::int64_t val) {
    switch (kind) {
        case impl::ModelKind::Int8:
            if (val < std::numeric_limits<std::int8_t>::min() ||
                val > std::numeric_limits<std::int8_t>::max()) {
                return Result<void>::failure(
                    Error(ErrorCode::InvalidArgument, "Value out of int8 range"));
            }
            return Result<void>::success();
        case impl::ModelKind::Int16:
            if (val < std::numeric_limits<std::int16_t>::min() ||
                val > std::numeric_limits<std::int16_t>::max()) {
                return Result<void>::failure(
                    Error(ErrorCode::InvalidArgument, "Value out of int16 range"));
            }
            return Result<void>::success();
        case impl::ModelKind::Int32:
            if (val < std::numeric_limits<std::int32_t>::min() ||
                val > std::numeric_limits<std::int32_t>::max()) {
                return Result<void>::failure(
                    Error(ErrorCode::InvalidArgument, "Value out of int32 range"));
            }
            return Result<void>::success();
        case impl::ModelKind::Int64:
            return Result<void>::success();
        default:
            return Result<void>::failure(
                Error(ErrorCode::TypeMismatch, "Target field is not a signed integer"));
    }
}

Result<void> check_unsigned_range(impl::ModelKind kind, std::uint64_t val) {
    switch (kind) {
        case impl::ModelKind::Uint8:
        case impl::ModelKind::Char8:
            if (val > std::numeric_limits<std::uint8_t>::max()) {
                return Result<void>::failure(
                    Error(ErrorCode::InvalidArgument, "Value out of uint8/char8 range"));
            }
            return Result<void>::success();
        case impl::ModelKind::Uint16:
            if (val > std::numeric_limits<std::uint16_t>::max()) {
                return Result<void>::failure(
                    Error(ErrorCode::InvalidArgument, "Value out of uint16 range"));
            }
            return Result<void>::success();
        case impl::ModelKind::Uint32:
            if (val > std::numeric_limits<std::uint32_t>::max()) {
                return Result<void>::failure(
                    Error(ErrorCode::InvalidArgument, "Value out of uint32 range"));
            }
            return Result<void>::success();
        case impl::ModelKind::Uint64:
            return Result<void>::success();
        default:
            return Result<void>::failure(
                Error(ErrorCode::TypeMismatch, "Target field is not an unsigned integer"));
    }
}

Result<void> check_enum_value(const impl::TypeModel& model, std::int64_t val) {
    for (const auto& lit : model.enum_literals) {
        if (static_cast<std::int64_t>(lit.value) == val) return Result<void>::success();
    }
    return Result<void>::failure(Error(ErrorCode::InvalidArgument, "Invalid enum numeric value"));
}

Result<std::int32_t> lookup_enum_name(const impl::TypeModel& model, std::string_view name) {
    for (const auto& lit : model.enum_literals) {
        if (lit.name == name) return Result<std::int32_t>::success(lit.value);
    }
    return Result<std::int32_t>::failure(
        Error(ErrorCode::InvalidArgument, "Unknown enum literal name"));
}

Result<impl::DynamicNode*> resolve_path(impl::DynamicNode& root, const MemberPath& path) {
    impl::DynamicNode* cur = &root;
    for (const auto& elem : path) {
        if (!cur->model) {
            return Result<impl::DynamicNode*>::failure(
                Error(ErrorCode::InvalidState, "Malformed dynamic node"));
        }
        if (elem.kind() == MemberPathElement::Kind::Member) {
            if (cur->model->kind != impl::ModelKind::Struct) {
                return Result<impl::DynamicNode*>::failure(
                    Error(ErrorCode::TypeMismatch, "Member path element on non-struct node"));
            }
            std::size_t idx = cur->model->fields.size();
            for (std::size_t i = 0; i < cur->model->fields.size(); ++i) {
                if (cur->model->fields[i].id == elem.member_id()) {
                    idx = i;
                    break;
                }
            }
            if (idx >= cur->children.size()) {
                return Result<impl::DynamicNode*>::failure(
                    Error(ErrorCode::NotFound, "MemberId not found in struct"));
            }
            cur = &cur->children[idx];
        } else {
            if (cur->model->kind != impl::ModelKind::Array &&
                cur->model->kind != impl::ModelKind::Sequence) {
                return Result<impl::DynamicNode*>::failure(
                    Error(ErrorCode::TypeMismatch, "Index path element on non-collection node"));
            }
            if (elem.index() >= cur->children.size()) {
                return Result<impl::DynamicNode*>::failure(
                    Error(ErrorCode::InvalidArgument, "Collection index out of range"));
            }
            cur = &cur->children[elem.index()];
        }
    }
    return Result<impl::DynamicNode*>::success(cur);
}

}  // namespace

struct DynamicValueStorage {
    TypeIdentity root_identity;
    impl::DynamicNode root_node;
    impl::BudgetPool::Lease lease;
};

class DynamicValue::Impl {
public:
    Impl(std::shared_ptr<const DynamicValueStorage> owner, const impl::DynamicNode* view) noexcept
    : storage(std::move(owner)), node(view) {}

    std::shared_ptr<const DynamicValueStorage> storage;
    const impl::DynamicNode* node{nullptr};
};

DynamicKind DynamicValue::kind() const noexcept {
    if (!impl_ || !impl_->node || !impl_->node->model) return DynamicKind::Struct;
    return impl_->node->model->dynamic_kind();
}

const TypeIdentity& DynamicValue::root_type_identity() const noexcept {
    static const TypeIdentity empty;
    return (impl_ && impl_->storage) ? impl_->storage->root_identity : empty;
}

Result<std::size_t> DynamicValue::size() const {
    if (!impl_ || !impl_->node || !impl_->node->model) {
        return Result<std::size_t>::failure(
            Error(ErrorCode::InvalidState, "DynamicValue is invalid"));
    }
    switch (impl_->node->model->kind) {
        case impl::ModelKind::Struct:
        case impl::ModelKind::Array:
        case impl::ModelKind::Sequence:
            return Result<std::size_t>::success(impl_->node->children.size());
        case impl::ModelKind::String:
            return Result<std::size_t>::success(impl_->node->str_val.size());
        default:
            return Result<std::size_t>::failure(
                Error(ErrorCode::TypeMismatch, "size() is not valid for scalar DynamicValue"));
    }
}

Result<DynamicValue> DynamicValue::member(MemberId id) const {
    if (!impl_ || !impl_->node || !impl_->node->model) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::InvalidState, "DynamicValue is invalid"));
    }
    if (impl_->node->model->kind != impl::ModelKind::Struct) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::TypeMismatch, "member() requires a Struct DynamicValue"));
    }
    for (std::size_t i = 0; i < impl_->node->model->fields.size(); ++i) {
        if (impl_->node->model->fields[i].id == id && i < impl_->node->children.size()) {
            return Result<DynamicValue>::success(DynamicValue(
                std::make_shared<const DynamicValue::Impl>(impl_->storage, &impl_->node->children[i])));
        }
    }
    return Result<DynamicValue>::failure(
        Error(ErrorCode::NotFound, "Struct member id not found"));
}

Result<DynamicValue> DynamicValue::member(std::string_view name) const {
    if (!impl_ || !impl_->node || !impl_->node->model) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::InvalidState, "DynamicValue is invalid"));
    }
    if (impl_->node->model->kind != impl::ModelKind::Struct) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::TypeMismatch, "member() requires a Struct DynamicValue"));
    }
    for (std::size_t i = 0; i < impl_->node->model->fields.size(); ++i) {
        if (impl_->node->model->fields[i].name == name && i < impl_->node->children.size()) {
            return Result<DynamicValue>::success(DynamicValue(
                std::make_shared<const DynamicValue::Impl>(impl_->storage, &impl_->node->children[i])));
        }
    }
    return Result<DynamicValue>::failure(
        Error(ErrorCode::NotFound, "Struct member name not found"));
}

Result<DynamicValue> DynamicValue::element(std::size_t index) const {
    if (!impl_ || !impl_->node || !impl_->node->model) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::InvalidState, "DynamicValue is invalid"));
    }
    if (impl_->node->model->kind != impl::ModelKind::Array &&
        impl_->node->model->kind != impl::ModelKind::Sequence) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::TypeMismatch, "element() requires an Array or Sequence DynamicValue"));
    }
    if (index >= impl_->node->children.size()) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::InvalidArgument, "DynamicValue element index out of range"));
    }
    return Result<DynamicValue>::success(DynamicValue(
        std::make_shared<const DynamicValue::Impl>(impl_->storage, &impl_->node->children[index])));
}

Result<std::int64_t> DynamicValue::as_int64() const {
    if (!impl_ || !impl_->node || !impl_->node->model) {
        return Result<std::int64_t>::failure(
            Error(ErrorCode::InvalidState, "DynamicValue is invalid"));
    }
    const auto dk = impl_->node->model->dynamic_kind();
    if (dk != DynamicKind::SignedInteger && dk != DynamicKind::Enum) {
        return Result<std::int64_t>::failure(
            Error(ErrorCode::TypeMismatch, "DynamicValue is not a SignedInteger or Enum"));
    }
    return Result<std::int64_t>::success(impl_->node->int_val);
}

Result<std::uint64_t> DynamicValue::as_uint64() const {
    if (!impl_ || !impl_->node || !impl_->node->model) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::InvalidState, "DynamicValue is invalid"));
    }
    if (impl_->node->model->dynamic_kind() != DynamicKind::UnsignedInteger) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::TypeMismatch, "DynamicValue is not an UnsignedInteger"));
    }
    return Result<std::uint64_t>::success(impl_->node->uint_val);
}

Result<double> DynamicValue::as_double() const {
    if (!impl_ || !impl_->node || !impl_->node->model) {
        return Result<double>::failure(
            Error(ErrorCode::InvalidState, "DynamicValue is invalid"));
    }
    if (impl_->node->model->dynamic_kind() != DynamicKind::FloatingPoint) {
        return Result<double>::failure(
            Error(ErrorCode::TypeMismatch, "DynamicValue is not a FloatingPoint"));
    }
    return Result<double>::success(impl_->node->double_val);
}

Result<bool> DynamicValue::as_bool() const {
    if (!impl_ || !impl_->node || !impl_->node->model) {
        return Result<bool>::failure(
            Error(ErrorCode::InvalidState, "DynamicValue is invalid"));
    }
    if (impl_->node->model->dynamic_kind() != DynamicKind::Boolean) {
        return Result<bool>::failure(
            Error(ErrorCode::TypeMismatch, "DynamicValue is not a Boolean"));
    }
    return Result<bool>::success(impl_->node->bool_val);
}

Result<std::string> DynamicValue::as_string() const {
    if (!impl_ || !impl_->node || !impl_->node->model) {
        return Result<std::string>::failure(
            Error(ErrorCode::InvalidState, "DynamicValue is invalid"));
    }
    const auto dk = impl_->node->model->dynamic_kind();
    if (dk == DynamicKind::String) {
        return Result<std::string>::success(impl_->node->str_val);
    }
    if (dk == DynamicKind::Enum) {
        for (const auto& lit : impl_->node->model->enum_literals) {
            if (static_cast<std::int64_t>(lit.value) == impl_->node->int_val) {
                return Result<std::string>::success(lit.name);
            }
        }
        return Result<std::string>::failure(
            Error(ErrorCode::ProtocolFault, "Enum value does not match any known literal"));
    }
    return Result<std::string>::failure(
        Error(ErrorCode::TypeMismatch, "DynamicValue is not a String or Enum"));
}

class DynamicValueBuilder::Impl {
public:
    TypeIdentity root_identity;
    std::shared_ptr<impl::ExtensionRuntime> runtime;
    ExtensionResourcePolicy limits;
    impl::DynamicNode root;
    std::size_t current_bytes{0};

    Result<void> check_budget_delta(std::size_t old_bytes, std::size_t new_bytes) const {
        if (new_bytes <= old_bytes) return Result<void>::success();
        const std::size_t delta = new_bytes - old_bytes;
        if (delta > limits.max_dynamic_value_bytes - current_bytes) {
            return Result<void>::failure(Error(
                ErrorCode::ResourceExhausted,
                "DynamicValueBuilder exceeds max_dynamic_value_bytes"));
        }
        return Result<void>::success();
    }

    void commit_budget_delta(std::size_t old_bytes, std::size_t new_bytes) noexcept {
        if (new_bytes >= old_bytes) {
            current_bytes += (new_bytes - old_bytes);
        } else {
            current_bytes -= (old_bytes - new_bytes);
        }
    }
};

Result<DynamicValueBuilder> DynamicValueBuilder::create(const RuntimeType& type) {
    if (!detail::RuntimeTypeAccess::valid(type)) {
        return Result<DynamicValueBuilder>::failure(
            Error(ErrorCode::InvalidArgument, "RuntimeType is invalid"));
    }
    auto impl_ptr = std::make_unique<Impl>();
    impl_ptr->root_identity = type.identity();
    impl_ptr->runtime = detail::RuntimeTypeAccess::runtime(type);
    impl_ptr->limits = impl_ptr->runtime ? impl_ptr->runtime->policy() : ExtensionResourcePolicy{};

    std::size_t running_bytes = 0;
    auto node = impl::make_default_dynamic_node(
        detail::RuntimeTypeAccess::model(type), 0, impl_ptr->limits.max_dynamic_value_depth,
        impl_ptr->limits.max_dynamic_sequence_elements, impl_ptr->limits.max_dynamic_value_bytes,
        running_bytes);
    if (!node) return Result<DynamicValueBuilder>::failure(node.error());
    impl_ptr->root = std::move(node.value());
    impl_ptr->current_bytes = running_bytes;
    return Result<DynamicValueBuilder>::success(DynamicValueBuilder(std::move(impl_ptr)));
}

DynamicValueBuilder::DynamicValueBuilder(std::unique_ptr<Impl> impl) noexcept
: impl_(std::move(impl)) {}

DynamicValueBuilder::~DynamicValueBuilder() noexcept = default;
DynamicValueBuilder::DynamicValueBuilder(DynamicValueBuilder&&) noexcept = default;
DynamicValueBuilder& DynamicValueBuilder::operator=(DynamicValueBuilder&&) noexcept = default;

Result<void> DynamicValueBuilder::set(const MemberPath& path, const DynamicValue& value) {
    if (!impl_) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidState, "DynamicValueBuilder is moved-from"));
    }
    const auto* src = detail::DynamicValueAccess::root_node(value);
    if (!src || !src->model) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "DynamicValue is invalid"));
    }
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    if (!models_compatible(*target->model, *src->model)) {
        return Result<void>::failure(
            Error(ErrorCode::TypeMismatch, "DynamicValue schema does not match target path"));
    }
    const std::size_t old_bytes = impl::estimate_dynamic_node_bytes(*target);
    const std::size_t new_bytes = impl::estimate_dynamic_node_bytes(*src);
    auto budget = impl_->check_budget_delta(old_bytes, new_bytes);
    if (!budget) return budget;

    impl::DynamicNode copy = *src;
    *target = std::move(copy);
    impl_->commit_budget_delta(old_bytes, new_bytes);
    return Result<void>::success();
}

Result<void> DynamicValueBuilder::resize(const MemberPath& path, std::size_t size) {
    if (!impl_) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidState, "DynamicValueBuilder is moved-from"));
    }
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    if (target->model->kind != impl::ModelKind::Sequence) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "resize() is only valid on a Sequence"));
    }
    if (target->model->bound > 0 && size > target->model->bound) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Sequence resize exceeds type bound"));
    }
    if (size > impl_->limits.max_dynamic_sequence_elements) {
        return Result<void>::failure(Error(
            ErrorCode::ResourceExhausted,
            "Sequence resize exceeds max_dynamic_sequence_elements"));
    }

    const std::size_t old_size = target->children.size();
    if (size == old_size) return Result<void>::success();

    if (size < old_size) {
        std::size_t removed_bytes = 0;
        for (std::size_t i = size; i < old_size; ++i) {
            removed_bytes += impl::estimate_dynamic_node_bytes(target->children[i]);
        }
        target->children.resize(size);
        impl_->commit_budget_delta(removed_bytes, 0);
        return Result<void>::success();
    }

    std::vector<impl::DynamicNode> added;
    added.reserve(size - old_size);
    std::size_t running = impl_->current_bytes;
    for (std::size_t i = old_size; i < size; ++i) {
        auto elem = impl::make_default_dynamic_node(
            target->model->element_type, path.size() + 1, impl_->limits.max_dynamic_value_depth,
            impl_->limits.max_dynamic_sequence_elements, impl_->limits.max_dynamic_value_bytes,
            running);
        if (!elem) return Result<void>::failure(elem.error());
        added.push_back(std::move(elem.value()));
    }
    target->children.reserve(size);
    for (auto& e : added) target->children.push_back(std::move(e));
    impl_->current_bytes = running;
    return Result<void>::success();
}

Result<void> DynamicValueBuilder::append(const MemberPath& path, const DynamicValue& value) {
    if (!impl_) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidState, "DynamicValueBuilder is moved-from"));
    }
    const auto* src = detail::DynamicValueAccess::root_node(value);
    if (!src || !src->model) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "DynamicValue is invalid"));
    }
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    if (target->model->kind != impl::ModelKind::Sequence) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "append() is only valid on a Sequence"));
    }
    if (target->model->bound > 0 && target->children.size() >= target->model->bound) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Sequence append exceeds type bound"));
    }
    if (target->children.size() >= impl_->limits.max_dynamic_sequence_elements) {
        return Result<void>::failure(Error(
            ErrorCode::ResourceExhausted,
            "Sequence append exceeds max_dynamic_sequence_elements"));
    }
    if (!target->model->element_type || !models_compatible(*target->model->element_type, *src->model)) {
        return Result<void>::failure(
            Error(ErrorCode::TypeMismatch, "Appended DynamicValue does not match element type"));
    }
    const std::size_t add_bytes = impl::estimate_dynamic_node_bytes(*src);
    auto budget = impl_->check_budget_delta(0, add_bytes);
    if (!budget) return budget;

    impl::DynamicNode copy = *src;
    target->children.push_back(std::move(copy));
    impl_->commit_budget_delta(0, add_bytes);
    return Result<void>::success();
}

Result<void> DynamicValueBuilder::set_bool(const MemberPath& path, bool value) {
    if (!impl_) return Result<void>::failure(Error(ErrorCode::InvalidState, "Builder moved-from"));
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    if (target->model->kind != impl::ModelKind::Bool) {
        return Result<void>::failure(
            Error(ErrorCode::TypeMismatch, "Target path is not a Boolean"));
    }
    target->bool_val = value;
    return Result<void>::success();
}

Result<void> DynamicValueBuilder::set_int64(const MemberPath& path, std::int64_t value) {
    if (!impl_) return Result<void>::failure(Error(ErrorCode::InvalidState, "Builder moved-from"));
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    if (target->model->kind == impl::ModelKind::Enum) {
        auto ok = check_enum_value(*target->model, value);
        if (!ok) return ok;
        target->int_val = value;
        return Result<void>::success();
    }
    auto ok = check_signed_range(target->model->kind, value);
    if (!ok) return ok;
    target->int_val = value;
    return Result<void>::success();
}

Result<void> DynamicValueBuilder::set_uint64(const MemberPath& path, std::uint64_t value) {
    if (!impl_) return Result<void>::failure(Error(ErrorCode::InvalidState, "Builder moved-from"));
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    auto ok = check_unsigned_range(target->model->kind, value);
    if (!ok) return ok;
    target->uint_val = value;
    return Result<void>::success();
}

Result<void> DynamicValueBuilder::set_double(const MemberPath& path, double value) {
    if (!impl_) return Result<void>::failure(Error(ErrorCode::InvalidState, "Builder moved-from"));
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    if (target->model->kind != impl::ModelKind::Float32 &&
        target->model->kind != impl::ModelKind::Float64) {
        return Result<void>::failure(
            Error(ErrorCode::TypeMismatch, "Target path is not a FloatingPoint"));
    }
    if (target->model->kind == impl::ModelKind::Float32) {
        target->double_val = static_cast<double>(static_cast<float>(value));
    } else {
        target->double_val = value;
    }
    return Result<void>::success();
}

Result<void> DynamicValueBuilder::set_string(const MemberPath& path, std::string_view value) {
    if (!impl_) return Result<void>::failure(Error(ErrorCode::InvalidState, "Builder moved-from"));
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    if (target->model->kind == impl::ModelKind::Enum) {
        auto ev = lookup_enum_name(*target->model, value);
        if (!ev) return Result<void>::failure(ev.error());
        target->int_val = ev.value();
        return Result<void>::success();
    }
    if (target->model->kind != impl::ModelKind::String) {
        return Result<void>::failure(
            Error(ErrorCode::TypeMismatch, "Target path is not a String or Enum"));
    }
    if (target->model->bound > 0 && value.size() > target->model->bound) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "String exceeds type bound"));
    }
    const std::size_t old_sz = target->str_val.size();
    const std::size_t new_sz = value.size();
    auto budget = impl_->check_budget_delta(old_sz, new_sz);
    if (!budget) return budget;
    target->str_val.assign(value.data(), value.size());
    impl_->commit_budget_delta(old_sz, new_sz);
    return Result<void>::success();
}

Result<void> DynamicValueBuilder::append_bool(const MemberPath& path, bool value) {
    if (!impl_) return Result<void>::failure(Error(ErrorCode::InvalidState, "Builder moved-from"));
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    if (target->model->kind != impl::ModelKind::Sequence) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "append_bool() requires a Sequence"));
    }
    if (!target->model->element_type || target->model->element_type->kind != impl::ModelKind::Bool) {
        return Result<void>::failure(
            Error(ErrorCode::TypeMismatch, "Sequence element type is not Boolean"));
    }
    if (target->model->bound > 0 && target->children.size() >= target->model->bound) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "Sequence bound exceeded"));
    }
    if (target->children.size() >= impl_->limits.max_dynamic_sequence_elements) {
        return Result<void>::failure(
            Error(ErrorCode::ResourceExhausted, "max_dynamic_sequence_elements exceeded"));
    }
    auto budget = impl_->check_budget_delta(0, sizeof(impl::DynamicNode));
    if (!budget) return budget;
    impl::DynamicNode elem;
    elem.model = target->model->element_type;
    elem.bool_val = value;
    target->children.push_back(std::move(elem));
    impl_->commit_budget_delta(0, sizeof(impl::DynamicNode));
    return Result<void>::success();
}

Result<void> DynamicValueBuilder::append_int64(const MemberPath& path, std::int64_t value) {
    if (!impl_) return Result<void>::failure(Error(ErrorCode::InvalidState, "Builder moved-from"));
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    if (target->model->kind != impl::ModelKind::Sequence) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "append_int64() requires a Sequence"));
    }
    if (!target->model->element_type) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Missing element type"));
    }
    if (target->model->element_type->kind == impl::ModelKind::Enum) {
        auto ok = check_enum_value(*target->model->element_type, value);
        if (!ok) return ok;
    } else {
        auto ok = check_signed_range(target->model->element_type->kind, value);
        if (!ok) return ok;
    }
    if (target->model->bound > 0 && target->children.size() >= target->model->bound) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "Sequence bound exceeded"));
    }
    if (target->children.size() >= impl_->limits.max_dynamic_sequence_elements) {
        return Result<void>::failure(
            Error(ErrorCode::ResourceExhausted, "max_dynamic_sequence_elements exceeded"));
    }
    auto budget = impl_->check_budget_delta(0, sizeof(impl::DynamicNode));
    if (!budget) return budget;
    impl::DynamicNode elem;
    elem.model = target->model->element_type;
    elem.int_val = value;
    target->children.push_back(std::move(elem));
    impl_->commit_budget_delta(0, sizeof(impl::DynamicNode));
    return Result<void>::success();
}

Result<void> DynamicValueBuilder::append_uint64(const MemberPath& path, std::uint64_t value) {
    if (!impl_) return Result<void>::failure(Error(ErrorCode::InvalidState, "Builder moved-from"));
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    if (target->model->kind != impl::ModelKind::Sequence) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "append_uint64() requires a Sequence"));
    }
    if (!target->model->element_type) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Missing element type"));
    }
    auto ok = check_unsigned_range(target->model->element_type->kind, value);
    if (!ok) return ok;
    if (target->model->bound > 0 && target->children.size() >= target->model->bound) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "Sequence bound exceeded"));
    }
    if (target->children.size() >= impl_->limits.max_dynamic_sequence_elements) {
        return Result<void>::failure(
            Error(ErrorCode::ResourceExhausted, "max_dynamic_sequence_elements exceeded"));
    }
    auto budget = impl_->check_budget_delta(0, sizeof(impl::DynamicNode));
    if (!budget) return budget;
    impl::DynamicNode elem;
    elem.model = target->model->element_type;
    elem.uint_val = value;
    target->children.push_back(std::move(elem));
    impl_->commit_budget_delta(0, sizeof(impl::DynamicNode));
    return Result<void>::success();
}

Result<void> DynamicValueBuilder::append_double(const MemberPath& path, double value) {
    if (!impl_) return Result<void>::failure(Error(ErrorCode::InvalidState, "Builder moved-from"));
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    if (target->model->kind != impl::ModelKind::Sequence) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "append_double() requires a Sequence"));
    }
    if (!target->model->element_type ||
        (target->model->element_type->kind != impl::ModelKind::Float32 &&
         target->model->element_type->kind != impl::ModelKind::Float64)) {
        return Result<void>::failure(
            Error(ErrorCode::TypeMismatch, "Sequence element type is not FloatingPoint"));
    }
    if (target->model->bound > 0 && target->children.size() >= target->model->bound) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "Sequence bound exceeded"));
    }
    if (target->children.size() >= impl_->limits.max_dynamic_sequence_elements) {
        return Result<void>::failure(
            Error(ErrorCode::ResourceExhausted, "max_dynamic_sequence_elements exceeded"));
    }
    auto budget = impl_->check_budget_delta(0, sizeof(impl::DynamicNode));
    if (!budget) return budget;
    impl::DynamicNode elem;
    elem.model = target->model->element_type;
    elem.double_val = (elem.model->kind == impl::ModelKind::Float32)
                          ? static_cast<double>(static_cast<float>(value))
                          : value;
    target->children.push_back(std::move(elem));
    impl_->commit_budget_delta(0, sizeof(impl::DynamicNode));
    return Result<void>::success();
}

Result<void> DynamicValueBuilder::append_string(const MemberPath& path, std::string_view value) {
    if (!impl_) return Result<void>::failure(Error(ErrorCode::InvalidState, "Builder moved-from"));
    auto target_res = resolve_path(impl_->root, path);
    if (!target_res) return Result<void>::failure(target_res.error());
    auto* target = target_res.value();
    if (target->model->kind != impl::ModelKind::Sequence) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "append_string() requires a Sequence"));
    }
    if (!target->model->element_type) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Missing element type"));
    }
    if (target->model->bound > 0 && target->children.size() >= target->model->bound) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "Sequence bound exceeded"));
    }
    if (target->children.size() >= impl_->limits.max_dynamic_sequence_elements) {
        return Result<void>::failure(
            Error(ErrorCode::ResourceExhausted, "max_dynamic_sequence_elements exceeded"));
    }

    if (target->model->element_type->kind == impl::ModelKind::Enum) {
        auto ev = lookup_enum_name(*target->model->element_type, value);
        if (!ev) return Result<void>::failure(ev.error());
        auto budget = impl_->check_budget_delta(0, sizeof(impl::DynamicNode));
        if (!budget) return budget;
        impl::DynamicNode elem;
        elem.model = target->model->element_type;
        elem.int_val = ev.value();
        target->children.push_back(std::move(elem));
        impl_->commit_budget_delta(0, sizeof(impl::DynamicNode));
        return Result<void>::success();
    }

    if (target->model->element_type->kind != impl::ModelKind::String) {
        return Result<void>::failure(
            Error(ErrorCode::TypeMismatch, "Sequence element type is not String or Enum"));
    }
    if (target->model->element_type->bound > 0 &&
        value.size() > target->model->element_type->bound) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Appended string exceeds type bound"));
    }
    const std::size_t add_bytes = sizeof(impl::DynamicNode) + value.size();
    auto budget = impl_->check_budget_delta(0, add_bytes);
    if (!budget) return budget;
    impl::DynamicNode elem;
    elem.model = target->model->element_type;
    elem.str_val.assign(value.data(), value.size());
    target->children.push_back(std::move(elem));
    impl_->commit_budget_delta(0, add_bytes);
    return Result<void>::success();
}

Result<DynamicValue> DynamicValueBuilder::build() const {
    if (!impl_) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::InvalidState, "DynamicValueBuilder is moved-from"));
    }
    impl::DynamicNode snapshot = impl_->root;
    return detail::DynamicValueAccess::create(
        impl_->root_identity, std::move(snapshot), impl_->runtime);
}

namespace detail {

Result<DynamicValue> DynamicValueAccess::create(
    TypeIdentity root_identity, dmw::impl::DynamicNode node,
    const std::shared_ptr<dmw::impl::ExtensionRuntime>& runtime) {
    const std::size_t bytes = dmw::impl::estimate_dynamic_node_bytes(node);
    dmw::impl::BudgetPool::Lease lease;
    if (runtime) {
        auto res = dmw::impl::BudgetPool::reserve(runtime->dynamic_value_pool(), bytes);
        if (!res) return Result<DynamicValue>::failure(res.error());
        lease = std::move(res.value());
    }
    try {
        auto storage = std::make_shared<DynamicValueStorage>();
        storage->root_identity = std::move(root_identity);
        storage->root_node = std::move(node);
        storage->lease = std::move(lease);
        const auto* root_ptr = &storage->root_node;
        return Result<DynamicValue>::success(
            DynamicValue(std::make_shared<const DynamicValue::Impl>(std::move(storage), root_ptr)));
    } catch (const std::bad_alloc&) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::ResourceExhausted, "Failed to allocate DynamicValue snapshot"));
    }
}

const dmw::impl::DynamicNode* DynamicValueAccess::root_node(const DynamicValue& value) noexcept {
    return value.impl_ ? value.impl_->node : nullptr;
}

}  // namespace detail

}  // namespace dmw
