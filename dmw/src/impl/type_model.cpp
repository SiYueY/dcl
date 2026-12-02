#include "impl/type_model.hpp"

#include <algorithm>
#include <set>
#include <sstream>
#include <unordered_set>

#include <fastcdr/Cdr.h>
#include <fastcdr/FastBuffer.h>
#include <fastcdr/config.h>
#include <fastcdr/exceptions/Exception.h>
#include <fastrtps/types/TypeObjectFactory.h>

#include "dmw/error.hpp"
#include "impl/type_identity.hpp"

namespace dmw::impl {

namespace xt = eprosima::fastrtps::types;

namespace {

#if FASTCDR_VERSION_MAJOR >= 2
constexpr auto kCdrVersion = eprosima::fastcdr::DDS_CDR;
#else
constexpr auto kCdrVersion = eprosima::fastcdr::Cdr::DDS_CDR;
#endif

std::size_t cdr_pos(const eprosima::fastcdr::Cdr& cdr) {
#if FASTCDR_VERSION_MAJOR >= 2
    return cdr.get_serialized_data_length();
#else
    return cdr.getSerializedDataLength();
#endif
}

std::string bytes_key(const std::vector<std::uint8_t>& b) {
    return std::string(reinterpret_cast<const char*>(b.data()), b.size());
}

Result<std::shared_ptr<const TypeModel>> parse_type_identifier(
    const xt::TypeIdentifier& id, const TypeObjectResolver& resolver,
    std::size_t depth, std::size_t max_depth, std::size_t max_id_bytes,
    std::size_t max_deps, std::set<std::string>& visiting, std::size_t& dep_count);

Result<std::shared_ptr<const TypeModel>> parse_complete_object(
    const xt::CompleteTypeObject& obj, const std::string& fallback_name,
    const TypeObjectResolver& resolver, std::size_t depth, std::size_t max_depth,
    std::size_t max_id_bytes, std::size_t max_deps, std::set<std::string>& visiting,
    std::size_t& dep_count) {
    if (depth > max_depth) {
        return Result<std::shared_ptr<const TypeModel>>::failure(
            Error(ErrorCode::ResourceExhausted, "Type nesting exceeds max_dynamic_value_depth"));
    }

    switch (obj._d()) {
        case xt::TK_STRUCTURE: {
            const auto& st = obj.struct_type();
            auto model = std::make_shared<TypeModel>();
            model->kind = ModelKind::Struct;
            model->name = st.header().detail().type_name();
            if (model->name.empty()) model->name = fallback_name;

            // Inherited base type (if present) precedes derived fields.
            if (st.header().base_type()._d() != xt::TK_NONE) {
                auto base = parse_type_identifier(
                    st.header().base_type(), resolver, depth + 1, max_depth, max_id_bytes,
                    max_deps, visiting, dep_count);
                if (!base) return base;
                if (base.value()->kind != ModelKind::Struct) {
                    return Result<std::shared_ptr<const TypeModel>>::failure(
                        Error(ErrorCode::ProtocolFault, "Struct base_type is not a struct"));
                }
                model->fields = base.value()->fields;
            }

            std::unordered_set<MemberId> seen_ids;
            std::unordered_set<std::string> seen_names;
            for (const auto& f : model->fields) {
                seen_ids.insert(f.id);
                seen_names.insert(f.name);
            }

            for (const auto& m : st.member_seq()) {
                const MemberId mid = m.common().member_id();
                const std::string mname = m.detail().name();
                if (mname.empty()) {
                    return Result<std::shared_ptr<const TypeModel>>::failure(
                        Error(ErrorCode::ProtocolFault, "Struct member has empty name"));
                }
                if (!seen_ids.insert(mid).second || !seen_names.insert(mname).second) {
                    return Result<std::shared_ptr<const TypeModel>>::failure(
                        Error(ErrorCode::ProtocolFault, "Duplicate struct member id or name"));
                }
                auto encoded_id =
                    encode_canonical_type_identifier(m.common().member_type_id(), max_id_bytes);
                if (!encoded_id) {
                    return Result<std::shared_ptr<const TypeModel>>::failure(encoded_id.error());
                }
                auto member_model = parse_type_identifier(
                    m.common().member_type_id(), resolver, depth + 1, max_depth, max_id_bytes,
                    max_deps, visiting, dep_count);
                if (!member_model) return member_model;

                TypeModel::Field field;
                field.id = mid;
                field.name = mname;
                field.type_identifier =
                    TypeIdentityAccess::create_identifier(std::move(encoded_id.value()));
                field.type = std::move(member_model.value());
                field.key = m.common().member_flags().IS_KEY();
                model->fields.push_back(std::move(field));
            }
            return Result<std::shared_ptr<const TypeModel>>::success(std::move(model));
        }

        case xt::TK_ENUM: {
            const auto& en = obj.enumerated_type();
            auto model = std::make_shared<TypeModel>();
            model->kind = ModelKind::Enum;
            model->name = en.header().detail().type_name();
            if (model->name.empty()) model->name = fallback_name;
            model->bound = static_cast<std::uint32_t>(en.header().common().bit_bound());
            if (model->bound == 0) model->bound = 32;
            for (const auto& lit : en.literal_seq()) {
                model->enum_literals.push_back(
                    TypeModel::EnumLiteral{lit.detail().name(), lit.common().value()});
            }
            if (model->enum_literals.empty()) {
                return Result<std::shared_ptr<const TypeModel>>::failure(
                    Error(ErrorCode::ProtocolFault, "Enum type has no literals"));
            }
            return Result<std::shared_ptr<const TypeModel>>::success(std::move(model));
        }

        case xt::TK_ALIAS: {
            const auto& al = obj.alias_type();
            return parse_type_identifier(
                al.body().common().related_type(), resolver, depth + 1, max_depth, max_id_bytes,
                max_deps, visiting, dep_count);
        }

        default:
            return Result<std::shared_ptr<const TypeModel>>::failure(
                Error(ErrorCode::Unsupported, "Unsupported CompleteTypeObject kind"));
    }
}

Result<std::shared_ptr<const TypeModel>> parse_type_identifier(
    const xt::TypeIdentifier& id, const TypeObjectResolver& resolver,
    std::size_t depth, std::size_t max_depth, std::size_t max_id_bytes,
    std::size_t max_deps, std::set<std::string>& visiting, std::size_t& dep_count) {
    if (depth > max_depth) {
        return Result<std::shared_ptr<const TypeModel>>::failure(
            Error(ErrorCode::ResourceExhausted, "Type nesting exceeds max_dynamic_value_depth"));
    }

    auto make_prim = [](ModelKind k) {
        auto m = std::make_shared<TypeModel>();
        m->kind = k;
        return Result<std::shared_ptr<const TypeModel>>::success(std::move(m));
    };

    switch (id._d()) {
        case xt::TK_BOOLEAN:
            return make_prim(ModelKind::Bool);
        case xt::TK_BYTE:
        case 0x0D:  // XTypes 1.3 TK_UINT8
            return make_prim(ModelKind::Uint8);
        case 0x0C:  // XTypes 1.3 TK_INT8
            return make_prim(ModelKind::Int8);
        case xt::TK_INT16:
            return make_prim(ModelKind::Int16);
        case xt::TK_UINT16:
            return make_prim(ModelKind::Uint16);
        case xt::TK_INT32:
            return make_prim(ModelKind::Int32);
        case xt::TK_UINT32:
            return make_prim(ModelKind::Uint32);
        case xt::TK_INT64:
            return make_prim(ModelKind::Int64);
        case xt::TK_UINT64:
            return make_prim(ModelKind::Uint64);
        case xt::TK_FLOAT32:
            return make_prim(ModelKind::Float32);
        case xt::TK_FLOAT64:
            return make_prim(ModelKind::Float64);
        case xt::TK_CHAR8:
            return make_prim(ModelKind::Char8);

        case xt::TI_STRING8_SMALL: {
            auto m = std::make_shared<TypeModel>();
            m->kind = ModelKind::String;
            m->bound = id.string_sdefn().bound();
            return Result<std::shared_ptr<const TypeModel>>::success(std::move(m));
        }
        case xt::TI_STRING8_LARGE: {
            auto m = std::make_shared<TypeModel>();
            m->kind = ModelKind::String;
            m->bound = id.string_ldefn().bound();
            return Result<std::shared_ptr<const TypeModel>>::success(std::move(m));
        }

        case xt::TI_PLAIN_SEQUENCE_SMALL: {
            const auto* elem_id = id.seq_sdefn().element_identifier();
            if (!elem_id) {
                return Result<std::shared_ptr<const TypeModel>>::failure(
                    Error(ErrorCode::ProtocolFault, "Sequence TypeIdentifier missing element"));
            }
            auto elem = parse_type_identifier(
                *elem_id, resolver, depth + 1, max_depth, max_id_bytes, max_deps, visiting,
                dep_count);
            if (!elem) return elem;
            auto m = std::make_shared<TypeModel>();
            m->kind = ModelKind::Sequence;
            m->bound = id.seq_sdefn().bound();
            m->element_type = std::move(elem.value());
            return Result<std::shared_ptr<const TypeModel>>::success(std::move(m));
        }
        case xt::TI_PLAIN_SEQUENCE_LARGE: {
            const auto* elem_id = id.seq_ldefn().element_identifier();
            if (!elem_id) {
                return Result<std::shared_ptr<const TypeModel>>::failure(
                    Error(ErrorCode::ProtocolFault, "Sequence TypeIdentifier missing element"));
            }
            auto elem = parse_type_identifier(
                *elem_id, resolver, depth + 1, max_depth, max_id_bytes, max_deps, visiting,
                dep_count);
            if (!elem) return elem;
            auto m = std::make_shared<TypeModel>();
            m->kind = ModelKind::Sequence;
            m->bound = id.seq_ldefn().bound();
            m->element_type = std::move(elem.value());
            return Result<std::shared_ptr<const TypeModel>>::success(std::move(m));
        }

        case xt::TI_PLAIN_ARRAY_SMALL: {
            const auto* elem_id = id.array_sdefn().element_identifier();
            const auto& dims = id.array_sdefn().array_bound_seq();
            if (!elem_id || dims.empty()) {
                return Result<std::shared_ptr<const TypeModel>>::failure(
                    Error(ErrorCode::ProtocolFault, "Array TypeIdentifier missing element/bounds"));
            }
            auto inner = parse_type_identifier(
                *elem_id, resolver, depth + dims.size(), max_depth, max_id_bytes, max_deps,
                visiting, dep_count);
            if (!inner) return inner;
            std::shared_ptr<const TypeModel> current = std::move(inner.value());
            for (auto it = dims.rbegin(); it != dims.rend(); ++it) {
                if (*it == 0) {
                    return Result<std::shared_ptr<const TypeModel>>::failure(
                        Error(ErrorCode::ProtocolFault, "Array dimension must be positive"));
                }
                auto arr = std::make_shared<TypeModel>();
                arr->kind = ModelKind::Array;
                arr->bound = *it;
                arr->element_type = std::move(current);
                current = std::move(arr);
            }
            return Result<std::shared_ptr<const TypeModel>>::success(std::move(current));
        }
        case xt::TI_PLAIN_ARRAY_LARGE: {
            const auto* elem_id = id.array_ldefn().element_identifier();
            const auto& dims = id.array_ldefn().array_bound_seq();
            if (!elem_id || dims.empty()) {
                return Result<std::shared_ptr<const TypeModel>>::failure(
                    Error(ErrorCode::ProtocolFault, "Array TypeIdentifier missing element/bounds"));
            }
            auto inner = parse_type_identifier(
                *elem_id, resolver, depth + dims.size(), max_depth, max_id_bytes, max_deps,
                visiting, dep_count);
            if (!inner) return inner;
            std::shared_ptr<const TypeModel> current = std::move(inner.value());
            for (auto it = dims.rbegin(); it != dims.rend(); ++it) {
                if (*it == 0) {
                    return Result<std::shared_ptr<const TypeModel>>::failure(
                        Error(ErrorCode::ProtocolFault, "Array dimension must be positive"));
                }
                auto arr = std::make_shared<TypeModel>();
                arr->kind = ModelKind::Array;
                arr->bound = *it;
                arr->element_type = std::move(current);
                current = std::move(arr);
            }
            return Result<std::shared_ptr<const TypeModel>>::success(std::move(current));
        }

        case xt::EK_COMPLETE: {
            auto encoded = encode_canonical_type_identifier(id, max_id_bytes);
            if (!encoded) {
                return Result<std::shared_ptr<const TypeModel>>::failure(encoded.error());
            }
            const std::string key = bytes_key(encoded.value());
            if (visiting.count(key) > 0) {
                return Result<std::shared_ptr<const TypeModel>>::failure(
                    Error(ErrorCode::ProtocolFault, "Cyclic TypeObject dependency rejected"));
            }
            if (++dep_count > max_deps) {
                return Result<std::shared_ptr<const TypeModel>>::failure(Error(
                    ErrorCode::ResourceExhausted,
                    "Type dependencies exceed max_type_dependencies_per_root"));
            }
            const xt::TypeObject* dep = resolver ? resolver(id) : nullptr;
            if (!dep) {
                dep = xt::TypeObjectFactory::get_instance()->get_type_object(&id);
            }
            if (!dep || dep->_d() != xt::EK_COMPLETE) {
                return Result<std::shared_ptr<const TypeModel>>::failure(Error(
                    ErrorCode::ProtocolFault, "Missing required Complete TypeObject dependency"));
            }
            visiting.insert(key);
            auto parsed = parse_complete_object(
                dep->complete(), "", resolver, depth + 1, max_depth, max_id_bytes, max_deps,
                visiting, dep_count);
            visiting.erase(key);
            return parsed;
        }

        default:
            return Result<std::shared_ptr<const TypeModel>>::failure(
                Error(ErrorCode::Unsupported, "Unsupported member TypeIdentifier kind"));
    }
}

std::string idl_type_ref(const TypeModel& m) {
    switch (m.kind) {
        case ModelKind::Bool:
            return "boolean";
        case ModelKind::Int8:
            return "int8";
        case ModelKind::Int16:
            return "int16";
        case ModelKind::Int32:
            return "int32";
        case ModelKind::Int64:
            return "int64";
        case ModelKind::Uint8:
            return "uint8";
        case ModelKind::Uint16:
            return "uint16";
        case ModelKind::Uint32:
            return "uint32";
        case ModelKind::Uint64:
            return "uint64";
        case ModelKind::Float32:
            return "float";
        case ModelKind::Float64:
            return "double";
        case ModelKind::Char8:
            return "char";
        case ModelKind::String:
            return m.bound > 0 ? ("string<" + std::to_string(m.bound) + ">") : "string";
        case ModelKind::Enum:
        case ModelKind::Struct:
            return m.name.empty() ? "AnonymousType" : m.name;
        case ModelKind::Sequence: {
            const std::string elem = m.element_type ? idl_type_ref(*m.element_type) : "octet";
            return m.bound > 0 ? ("sequence<" + elem + ", " + std::to_string(m.bound) + ">")
                               : ("sequence<" + elem + ">");
        }
        case ModelKind::Array: {
            const std::string elem = m.element_type ? idl_type_ref(*m.element_type) : "octet";
            return elem;
        }
    }
    return "octet";
}

void collect_array_dims(const TypeModel& m, const TypeModel*& base, std::vector<std::uint32_t>& dims) {
    const TypeModel* cur = &m;
    while (cur && cur->kind == ModelKind::Array) {
        dims.push_back(cur->bound);
        cur = cur->element_type.get();
    }
    base = cur;
}

void emit_idl_definitions(
    const TypeModel& m, std::set<std::string>& emitted, std::ostringstream& out) {
    if (m.kind == ModelKind::Array || m.kind == ModelKind::Sequence) {
        if (m.element_type) emit_idl_definitions(*m.element_type, emitted, out);
        return;
    }
    if (m.kind == ModelKind::Enum) {
        const std::string key = "enum:" + m.name;
        if (!emitted.insert(key).second) return;
        out << "enum " << m.name << " {\n";
        for (std::size_t i = 0; i < m.enum_literals.size(); ++i) {
            out << "  " << m.enum_literals[i].name;
            if (i + 1 < m.enum_literals.size()) out << ",";
            out << "\n";
        }
        out << "};\n\n";
        return;
    }
    if (m.kind == ModelKind::Struct) {
        const std::string key = "struct:" + m.name;
        if (emitted.count(key) > 0) return;
        for (const auto& f : m.fields) {
            if (f.type) emit_idl_definitions(*f.type, emitted, out);
        }
        if (!emitted.insert(key).second) return;
        out << "struct " << m.name << " {\n";
        for (const auto& f : m.fields) {
            if (f.key) out << "  @key\n";
            if (f.type && f.type->kind == ModelKind::Array) {
                const TypeModel* base = nullptr;
                std::vector<std::uint32_t> dims;
                collect_array_dims(*f.type, base, dims);
                out << "  " << (base ? idl_type_ref(*base) : "octet") << " " << f.name;
                for (std::uint32_t d : dims) out << "[" << d << "]";
                out << ";\n";
            } else {
                out << "  " << (f.type ? idl_type_ref(*f.type) : "octet") << " " << f.name
                    << ";\n";
            }
        }
        out << "};\n";
    }
}

}  // namespace

DynamicKind TypeModel::dynamic_kind() const noexcept {
    switch (kind) {
        case ModelKind::Bool:
            return DynamicKind::Boolean;
        case ModelKind::Int8:
        case ModelKind::Int16:
        case ModelKind::Int32:
        case ModelKind::Int64:
            return DynamicKind::SignedInteger;
        case ModelKind::Uint8:
        case ModelKind::Uint16:
        case ModelKind::Uint32:
        case ModelKind::Uint64:
        case ModelKind::Char8:
            return DynamicKind::UnsignedInteger;
        case ModelKind::Float32:
        case ModelKind::Float64:
            return DynamicKind::FloatingPoint;
        case ModelKind::String:
            return DynamicKind::String;
        case ModelKind::Enum:
            return DynamicKind::Enum;
        case ModelKind::Struct:
            return DynamicKind::Struct;
        case ModelKind::Array:
            return DynamicKind::Array;
        case ModelKind::Sequence:
            return DynamicKind::Sequence;
    }
    return DynamicKind::Struct;
}

bool TypeModel::has_key_members() const noexcept {
    for (const auto& f : fields) {
        if (f.key) return true;
    }
    return false;
}

const TypeModel::Field* TypeModel::find_field(MemberId id) const noexcept {
    for (const auto& f : fields) {
        if (f.id == id) return &f;
    }
    return nullptr;
}

const TypeModel::Field* TypeModel::find_field(std::string_view field_name) const noexcept {
    for (const auto& f : fields) {
        if (f.name == field_name) return &f;
    }
    return nullptr;
}

Result<std::vector<std::uint8_t>> encode_canonical_type_identifier(
    const xt::TypeIdentifier& id, std::size_t max_bytes) {
    if (id._d() == xt::TK_NONE) {
        return Result<std::vector<std::uint8_t>>::success({});
    }
    if (id._d() == xt::EK_MINIMAL || id._d() == xt::EK_COMPLETE) {
        if (15 > max_bytes) {
            return Result<std::vector<std::uint8_t>>::failure(Error(
                ErrorCode::ResourceExhausted,
                "TypeIdentifier exceeds max_type_identifier_bytes"));
        }
        std::vector<std::uint8_t> bytes;
        bytes.reserve(15);
        bytes.push_back(id._d());
        const auto& hash = id.equivalence_hash();
        bytes.insert(bytes.end(), hash, hash + sizeof(xt::EquivalenceHash));
        return Result<std::vector<std::uint8_t>>::success(std::move(bytes));
    }

    try {
        const std::size_t needed = xt::TypeIdentifier::getCdrSerializedSize(id);
        if (needed == 0 || needed > max_bytes) {
            return Result<std::vector<std::uint8_t>>::failure(Error(
                ErrorCode::ResourceExhausted,
                "TypeIdentifier exceeds max_type_identifier_bytes"));
        }
        std::vector<std::uint8_t> buf(needed);
        eprosima::fastcdr::FastBuffer fastbuffer(
            reinterpret_cast<char*>(buf.data()), buf.size());
        eprosima::fastcdr::Cdr cdr(
            fastbuffer, eprosima::fastcdr::Cdr::LITTLE_ENDIANNESS, kCdrVersion);
        id.serialize(cdr);
        buf.resize(cdr_pos(cdr));
        return Result<std::vector<std::uint8_t>>::success(std::move(buf));
    } catch (const std::bad_alloc&) {
        return Result<std::vector<std::uint8_t>>::failure(
            Error(ErrorCode::ResourceExhausted, "Out of memory encoding TypeIdentifier"));
    } catch (...) {
        return Result<std::vector<std::uint8_t>>::failure(
            Error(ErrorCode::ProtocolFault, "Failed to encode canonical TypeIdentifier"));
    }
}

Result<std::shared_ptr<const TypeModel>> build_type_model(
    const xt::TypeObject& root_object, const std::string& fallback_name,
    const TypeObjectResolver& resolver, std::size_t max_depth, std::size_t max_identifier_bytes,
    std::size_t max_dependencies) {
    if (root_object._d() != xt::EK_COMPLETE) {
        return Result<std::shared_ptr<const TypeModel>>::failure(
            Error(ErrorCode::Unsupported, "RuntimeType requires a Complete TypeObject"));
    }
    std::set<std::string> visiting;
    std::size_t dep_count = 0;
    auto parsed = parse_complete_object(
        root_object.complete(), fallback_name, resolver, 0, max_depth, max_identifier_bytes,
        max_dependencies, visiting, dep_count);
    if (!parsed) return parsed;
    if (parsed.value()->kind != ModelKind::Struct) {
        return Result<std::shared_ptr<const TypeModel>>::failure(
            Error(ErrorCode::Unsupported, "Root RuntimeType must be a struct"));
    }
    return parsed;
}

Result<std::string> render_omg_idl(const TypeModel& root, std::size_t max_schema_bytes) {
    std::set<std::string> emitted;
    std::ostringstream out;
    emit_idl_definitions(root, emitted, out);
    std::string text = out.str();
    if (text.empty()) {
        return Result<std::string>::failure(
            Error(ErrorCode::Unsupported, "Cannot render OMG IDL for empty type model"));
    }
    if (text.size() > max_schema_bytes) {
        return Result<std::string>::failure(
            Error(ErrorCode::ResourceExhausted, "Rendered OMG IDL exceeds max_schema_bytes"));
    }
    return Result<std::string>::success(std::move(text));
}

}  // namespace dmw::impl
