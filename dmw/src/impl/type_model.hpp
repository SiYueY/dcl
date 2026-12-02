#ifndef DMW_IMPL__TYPE_MODEL_HPP_
#define DMW_IMPL__TYPE_MODEL_HPP_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <fastrtps/types/TypeIdentifier.h>
#include <fastrtps/types/TypeObject.h>

#include "dmw/dynamic_value.hpp"
#include "dmw/result.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/type_identity.hpp"

namespace dmw::impl {

enum class ModelKind {
    Bool,
    Int8,
    Int16,
    Int32,
    Int64,
    Uint8,
    Uint16,
    Uint32,
    Uint64,
    Float32,
    Float64,
    Char8,
    String,
    Enum,
    Struct,
    Array,
    Sequence
};

struct TypeModel {
    struct EnumLiteral {
        std::string name;
        std::int32_t value{0};
    };

    struct Field {
        MemberId id{0};
        std::string name;
        TypeIdentifierValue type_identifier;
        std::shared_ptr<const TypeModel> type;
        bool key{false};
    };

    ModelKind kind{ModelKind::Struct};
    std::string name;
    std::uint32_t bound{0};  // 0 = unbounded for String/Sequence; exact length for Array; bit_bound for Enum
    std::shared_ptr<const TypeModel> element_type;
    std::vector<EnumLiteral> enum_literals;
    std::vector<Field> fields;

    DynamicKind dynamic_kind() const noexcept;
    bool has_key_members() const noexcept;
    const Field* find_field(MemberId id) const noexcept;
    const Field* find_field(std::string_view field_name) const noexcept;
};

using TypeObjectResolver = std::function<const eprosima::fastrtps::types::TypeObject*(
    const eprosima::fastrtps::types::TypeIdentifier&)>;

/// Serialize a Fast DDS TypeIdentifier into canonical LE DDS CDR bytes.
Result<std::vector<std::uint8_t>> encode_canonical_type_identifier(
    const eprosima::fastrtps::types::TypeIdentifier& id, std::size_t max_bytes);

/// Build an immutable TypeModel from a Complete TypeObject and dependency resolver.
Result<std::shared_ptr<const TypeModel>> build_type_model(
    const eprosima::fastrtps::types::TypeObject& root_object,
    const std::string& fallback_name,
    const TypeObjectResolver& resolver,
    std::size_t max_depth,
    std::size_t max_identifier_bytes,
    std::size_t max_dependencies);

/// Render canonical OMG IDL text for a TypeModel.
Result<std::string> render_omg_idl(const TypeModel& root, std::size_t max_schema_bytes);

}  // namespace dmw::impl

#endif  // DMW_IMPL__TYPE_MODEL_HPP_
