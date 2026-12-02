#include "dmw/generic_conversion.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <vector>

#include <openssl/evp.h>

#include "dmw/error.hpp"
#include "impl/dynamic_value_access.hpp"
#include "impl/generic_sample_access.hpp"
#include "impl/runtime_type_access.hpp"
#include "impl/type_identity.hpp"

namespace dmw {

namespace {

bool identities_match(const RuntimeType& rt, const TypeIdentity& other) noexcept {
    const auto& rels = detail::RuntimeTypeAccess::relations(rt);
    const auto& facts = detail::RuntimeTypeAccess::facts(rt);
    if (rels && facts) {
        return rels->compare(*facts, other) == TypeIdentityMatch::Same;
    }
    return impl::compare_type_identities(rt.identity(), other) == TypeIdentityMatch::Same;
}

class CdrReader {
public:
    CdrReader(const std::uint8_t* data, std::size_t size, DataRepresentation rep, CdrEndianness endian) noexcept
    : data_(data),
      size_(size),
      max_align_(rep == DataRepresentation::Xcdr2 ? 4U : 8U),
      little_endian_(endian == CdrEndianness::Little) {}

    bool align(std::size_t a) noexcept {
        if (a <= 1) return true;
        const std::size_t eff = std::min(a, max_align_);
        const std::size_t rem = pos_ % eff;
        if (rem == 0) return true;
        const std::size_t pad = eff - rem;
        if (pad > size_ - pos_) return false;
        pos_ += pad;
        return true;
    }

    bool read_bytes(void* dst, std::size_t n) noexcept {
        if (n > size_ - pos_) return false;
        if (n > 0) std::memcpy(dst, data_ + pos_, n);
        pos_ += n;
        return true;
    }

    template <typename T>
    bool read_scalar(T& out) noexcept {
        if (!align(sizeof(T))) return false;
        std::uint8_t raw[sizeof(T)];
        if (!read_bytes(raw, sizeof(T))) return false;
        if (!little_endian_ && sizeof(T) > 1) {
            std::reverse(raw, raw + sizeof(T));
        }
        std::memcpy(&out, raw, sizeof(T));
        return true;
    }

    bool read_string(std::string& out, std::uint32_t bound, std::size_t max_bytes) {
        std::uint32_t len = 0;
        if (!read_scalar(len)) return false;
        if (len == 0) {
            out.clear();
            return true;
        }
        if (len > size_ - pos_) return false;
        const std::size_t text_len = len - 1;
        if (bound > 0 && text_len > bound) return false;
        if (text_len > max_bytes) return false;
        // Require NUL terminator per OMG CDR string encoding.
        if (data_[pos_ + text_len] != 0) return false;
        out.assign(reinterpret_cast<const char*>(data_ + pos_), text_len);
        pos_ += len;
        return true;
    }

private:
    const std::uint8_t* data_{nullptr};
    std::size_t size_{0};
    std::size_t pos_{0};
    std::size_t max_align_{8};
    bool little_endian_{true};
};

class CdrWriter {
public:
    CdrWriter(
        std::vector<std::uint8_t>& out, std::size_t origin, DataRepresentation rep,
        CdrEndianness endian, std::size_t max_bytes) noexcept
    : out_(out),
      origin_(origin),
      max_align_(rep == DataRepresentation::Xcdr2 ? 4U : 8U),
      little_endian_(endian == CdrEndianness::Little),
      max_bytes_(max_bytes) {}

    bool align(std::size_t a) {
        if (a <= 1) return true;
        const std::size_t eff = std::min(a, max_align_);
        const std::size_t rel = out_.size() - origin_;
        const std::size_t rem = rel % eff;
        if (rem == 0) return true;
        const std::size_t pad = eff - rem;
        if (pad > max_bytes_ - out_.size()) return false;
        out_.insert(out_.end(), pad, 0);
        return true;
    }

    bool write_bytes(const void* src, std::size_t n) {
        if (n > max_bytes_ - out_.size()) return false;
        const auto* p = static_cast<const std::uint8_t*>(src);
        out_.insert(out_.end(), p, p + n);
        return true;
    }

    template <typename T>
    bool write_scalar(T val) {
        if (!align(sizeof(T))) return false;
        std::uint8_t raw[sizeof(T)];
        std::memcpy(raw, &val, sizeof(T));
        if (!little_endian_ && sizeof(T) > 1) {
            std::reverse(raw, raw + sizeof(T));
        }
        return write_bytes(raw, sizeof(T));
    }

    bool write_string(const std::string& s) {
        if (s.size() >= std::numeric_limits<std::uint32_t>::max()) return false;
        const std::uint32_t len = static_cast<std::uint32_t>(s.size() + 1);
        if (!write_scalar(len)) return false;
        if (!write_bytes(s.data(), s.size())) return false;
        const std::uint8_t nul = 0;
        return write_bytes(&nul, 1);
    }

private:
    std::vector<std::uint8_t>& out_;
    std::size_t origin_{0};
    std::size_t max_align_{8};
    bool little_endian_{true};
    std::size_t max_bytes_{0};
};

Result<impl::DynamicNode> decode_node(
    const std::shared_ptr<const impl::TypeModel>& model, CdrReader& reader,
    const ExtensionResourcePolicy& limits, std::size_t depth, std::size_t& running_bytes) {
    if (depth > limits.max_dynamic_value_depth) {
        return Result<impl::DynamicNode>::failure(
            Error(ErrorCode::ResourceExhausted, "Decoded DynamicValue exceeds max depth"));
    }
    if (sizeof(impl::DynamicNode) > limits.max_dynamic_value_bytes - running_bytes) {
        return Result<impl::DynamicNode>::failure(
            Error(ErrorCode::ResourceExhausted, "Decoded DynamicValue exceeds max bytes"));
    }
    running_bytes += sizeof(impl::DynamicNode);

    impl::DynamicNode node;
    node.model = model;

    switch (model->kind) {
        case impl::ModelKind::Bool: {
            std::uint8_t b = 0;
            if (!reader.read_scalar(b) || b > 1) {
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Invalid CDR boolean"));
            }
            node.bool_val = (b != 0);
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Int8: {
            std::int8_t v = 0;
            if (!reader.read_scalar(v))
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Truncated CDR int8"));
            node.int_val = v;
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Int16: {
            std::int16_t v = 0;
            if (!reader.read_scalar(v))
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Truncated CDR int16"));
            node.int_val = v;
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Int32: {
            std::int32_t v = 0;
            if (!reader.read_scalar(v))
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Truncated CDR int32"));
            node.int_val = v;
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Int64: {
            std::int64_t v = 0;
            if (!reader.read_scalar(v))
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Truncated CDR int64"));
            node.int_val = v;
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Uint8:
        case impl::ModelKind::Char8: {
            std::uint8_t v = 0;
            if (!reader.read_scalar(v))
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Truncated CDR uint8"));
            node.uint_val = v;
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Uint16: {
            std::uint16_t v = 0;
            if (!reader.read_scalar(v))
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Truncated CDR uint16"));
            node.uint_val = v;
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Uint32: {
            std::uint32_t v = 0;
            if (!reader.read_scalar(v))
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Truncated CDR uint32"));
            node.uint_val = v;
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Uint64: {
            std::uint64_t v = 0;
            if (!reader.read_scalar(v))
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Truncated CDR uint64"));
            node.uint_val = v;
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Float32: {
            float v = 0.0f;
            if (!reader.read_scalar(v))
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Truncated CDR float32"));
            node.double_val = static_cast<double>(v);
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Float64: {
            double v = 0.0;
            if (!reader.read_scalar(v))
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Truncated CDR float64"));
            node.double_val = v;
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::String: {
            const std::size_t rem = limits.max_dynamic_value_bytes - running_bytes;
            if (!reader.read_string(node.str_val, model->bound, rem)) {
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Invalid or over-limit CDR string"));
            }
            running_bytes += node.str_val.size();
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Enum: {
            std::int32_t v = 0;
            if (model->bound <= 8) {
                std::int8_t v8 = 0;
                if (!reader.read_scalar(v8))
                    return Result<impl::DynamicNode>::failure(
                        Error(ErrorCode::ProtocolFault, "Truncated CDR enum8"));
                v = v8;
            } else if (model->bound <= 16) {
                std::int16_t v16 = 0;
                if (!reader.read_scalar(v16))
                    return Result<impl::DynamicNode>::failure(
                        Error(ErrorCode::ProtocolFault, "Truncated CDR enum16"));
                v = v16;
            } else {
                if (!reader.read_scalar(v))
                    return Result<impl::DynamicNode>::failure(
                        Error(ErrorCode::ProtocolFault, "Truncated CDR enum32"));
            }
            bool known = false;
            for (const auto& lit : model->enum_literals) {
                if (lit.value == v) {
                    known = true;
                    break;
                }
            }
            if (!known) {
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Unknown enum literal in CDR payload"));
            }
            node.int_val = v;
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Struct: {
            node.children.reserve(model->fields.size());
            for (const auto& f : model->fields) {
                auto child = decode_node(f.type, reader, limits, depth + 1, running_bytes);
                if (!child) return child;
                node.children.push_back(std::move(child.value()));
            }
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Array: {
            if (model->bound > limits.max_dynamic_sequence_elements) {
                return Result<impl::DynamicNode>::failure(Error(
                    ErrorCode::ResourceExhausted,
                    "Array length exceeds max_dynamic_sequence_elements"));
            }
            node.children.reserve(model->bound);
            for (std::uint32_t i = 0; i < model->bound; ++i) {
                auto child = decode_node(model->element_type, reader, limits, depth + 1, running_bytes);
                if (!child) return child;
                node.children.push_back(std::move(child.value()));
            }
            return Result<impl::DynamicNode>::success(std::move(node));
        }
        case impl::ModelKind::Sequence: {
            std::uint32_t len = 0;
            if (!reader.read_scalar(len)) {
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "Truncated CDR sequence length"));
            }
            if (model->bound > 0 && len > model->bound) {
                return Result<impl::DynamicNode>::failure(
                    Error(ErrorCode::ProtocolFault, "CDR sequence length exceeds schema bound"));
            }
            if (len > limits.max_dynamic_sequence_elements) {
                return Result<impl::DynamicNode>::failure(Error(
                    ErrorCode::ResourceExhausted,
                    "CDR sequence exceeds max_dynamic_sequence_elements"));
            }
            node.children.reserve(len);
            for (std::uint32_t i = 0; i < len; ++i) {
                auto child = decode_node(model->element_type, reader, limits, depth + 1, running_bytes);
                if (!child) return child;
                node.children.push_back(std::move(child.value()));
            }
            return Result<impl::DynamicNode>::success(std::move(node));
        }
    }
    return Result<impl::DynamicNode>::failure(Error(ErrorCode::ProtocolFault, "Unknown ModelKind"));
}

Result<void> encode_node(const impl::DynamicNode& node, CdrWriter& writer) {
    if (!node.model) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Null TypeModel"));
    }
    switch (node.model->kind) {
        case impl::ModelKind::Bool:
            if (!writer.write_scalar<std::uint8_t>(node.bool_val ? 1 : 0))
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded payload exceeds limit"));
            return Result<void>::success();
        case impl::ModelKind::Int8:
            if (!writer.write_scalar<std::int8_t>(static_cast<std::int8_t>(node.int_val)))
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded payload exceeds limit"));
            return Result<void>::success();
        case impl::ModelKind::Int16:
            if (!writer.write_scalar<std::int16_t>(static_cast<std::int16_t>(node.int_val)))
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded payload exceeds limit"));
            return Result<void>::success();
        case impl::ModelKind::Int32:
            if (!writer.write_scalar<std::int32_t>(static_cast<std::int32_t>(node.int_val)))
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded payload exceeds limit"));
            return Result<void>::success();
        case impl::ModelKind::Int64:
            if (!writer.write_scalar<std::int64_t>(node.int_val))
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded payload exceeds limit"));
            return Result<void>::success();
        case impl::ModelKind::Uint8:
        case impl::ModelKind::Char8:
            if (!writer.write_scalar<std::uint8_t>(static_cast<std::uint8_t>(node.uint_val)))
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded payload exceeds limit"));
            return Result<void>::success();
        case impl::ModelKind::Uint16:
            if (!writer.write_scalar<std::uint16_t>(static_cast<std::uint16_t>(node.uint_val)))
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded payload exceeds limit"));
            return Result<void>::success();
        case impl::ModelKind::Uint32:
            if (!writer.write_scalar<std::uint32_t>(static_cast<std::uint32_t>(node.uint_val)))
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded payload exceeds limit"));
            return Result<void>::success();
        case impl::ModelKind::Uint64:
            if (!writer.write_scalar<std::uint64_t>(node.uint_val))
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded payload exceeds limit"));
            return Result<void>::success();
        case impl::ModelKind::Float32:
            if (!writer.write_scalar<float>(static_cast<float>(node.double_val)))
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded payload exceeds limit"));
            return Result<void>::success();
        case impl::ModelKind::Float64:
            if (!writer.write_scalar<double>(node.double_val))
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded payload exceeds limit"));
            return Result<void>::success();
        case impl::ModelKind::String:
            if (!writer.write_string(node.str_val))
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded string exceeds limit"));
            return Result<void>::success();
        case impl::ModelKind::Enum: {
            bool ok = false;
            if (node.model->bound <= 8) {
                ok = writer.write_scalar<std::int8_t>(static_cast<std::int8_t>(node.int_val));
            } else if (node.model->bound <= 16) {
                ok = writer.write_scalar<std::int16_t>(static_cast<std::int16_t>(node.int_val));
            } else {
                ok = writer.write_scalar<std::int32_t>(static_cast<std::int32_t>(node.int_val));
            }
            if (!ok)
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded enum exceeds limit"));
            return Result<void>::success();
        }
        case impl::ModelKind::Struct: {
            for (const auto& child : node.children) {
                auto r = encode_node(child, writer);
                if (!r) return r;
            }
            return Result<void>::success();
        }
        case impl::ModelKind::Array: {
            for (const auto& child : node.children) {
                auto r = encode_node(child, writer);
                if (!r) return r;
            }
            return Result<void>::success();
        }
        case impl::ModelKind::Sequence: {
            if (!writer.write_scalar<std::uint32_t>(
                    static_cast<std::uint32_t>(node.children.size()))) {
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Encoded sequence exceeds limit"));
            }
            for (const auto& child : node.children) {
                auto r = encode_node(child, writer);
                if (!r) return r;
            }
            return Result<void>::success();
        }
    }
    return Result<void>::failure(Error(ErrorCode::ProtocolFault, "Unknown ModelKind"));
}

Result<void> project_key_node(const impl::DynamicNode& node, CdrWriter& writer, bool root_level) {
    if (!node.model) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Null TypeModel"));
    }
    if (node.model->kind == impl::ModelKind::Struct) {
        const bool filter_keys = root_level || node.model->has_key_members();
        for (std::size_t i = 0; i < node.model->fields.size(); ++i) {
            if (filter_keys && !node.model->fields[i].key) continue;
            if (i >= node.children.size()) {
                return Result<void>::failure(
                    Error(ErrorCode::ProtocolFault, "Struct node missing child for key field"));
            }
            auto r = project_key_node(node.children[i], writer, false);
            if (!r) return r;
        }
        return Result<void>::success();
    }
    return encode_node(node, writer);
}

KeyHash compute_key_hash(const std::vector<std::uint8_t>& canonical_key_bytes) noexcept {
    KeyHash hash{};
    if (canonical_key_bytes.size() <= KeyHash::Size) {
        std::memcpy(hash.bytes.data(), canonical_key_bytes.data(), canonical_key_bytes.size());
        return hash;
    }
    unsigned int out_len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (ctx) {
        if (EVP_DigestInit_ex(ctx, EVP_md5(), nullptr) == 1 &&
            EVP_DigestUpdate(ctx, canonical_key_bytes.data(), canonical_key_bytes.size()) == 1) {
            EVP_DigestFinal_ex(ctx, hash.bytes.data(), &out_len);
        }
        EVP_MD_CTX_free(ctx);
    }
    return hash;
}

Result<GenericInstanceKey> build_key_from_node(
    const RuntimeType& type, const impl::DynamicNode& root_node) {
    const auto& model = detail::RuntimeTypeAccess::model(type);
    if (!model || !model->has_key_members()) {
        return Result<GenericInstanceKey>::failure(
            Error(ErrorCode::Unsupported, "RuntimeType has no @key members"));
    }
    const auto& rt = detail::RuntimeTypeAccess::runtime(type);
    const std::size_t max_key_bytes =
        rt ? rt->policy().max_generic_key_bytes : ExtensionResourcePolicy{}.max_generic_key_bytes;

    std::vector<std::uint8_t> canonical;
    CdrWriter writer(
        canonical, 0, DataRepresentation::Xcdr1, CdrEndianness::Big, max_key_bytes);
    auto projected = project_key_node(root_node, writer, true);
    if (!projected) return Result<GenericInstanceKey>::failure(projected.error());

    const KeyHash hash = compute_key_hash(canonical);
    return detail::GenericInstanceKeyAccess::create_key(
        type.identity(), std::move(canonical), hash, rt ? rt->key_pool() : nullptr);
}

}  // namespace

Result<DynamicValue> decode(const RuntimeType& type, const SerializedSample& sample) {
    if (!detail::RuntimeTypeAccess::valid(type)) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::InvalidArgument, "RuntimeType is invalid"));
    }
    if (!sample.valid() || sample.kind() != SampleKind::Data) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::InvalidArgument, "decode() requires a valid Data SerializedSample"));
    }
    if (detail::SerializedSampleAccess::is_from_static_bridge(sample)) {
        return Result<DynamicValue>::failure(Error(
            ErrorCode::TypeMismatch,
            "Static typed bridge sample cannot be decoded without structural RuntimeType proof"));
    }
    if (!identities_match(type, sample.type())) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::TypeMismatch, "SerializedSample type does not match RuntimeType"));
    }

    const auto& payload = sample.payload();
    const auto view = payload.bytes();
    if (!view.valid() || view.size() < 4) {
        return Result<DynamicValue>::failure(
            Error(ErrorCode::ProtocolFault, "SerializedSample payload is missing CDR header"));
    }

    const auto& rt = detail::RuntimeTypeAccess::runtime(type);
    const ExtensionResourcePolicy limits = rt ? rt->policy() : ExtensionResourcePolicy{};

    CdrReader reader(view.data() + 4, view.size() - 4, payload.representation(), payload.endianness());
    std::size_t running_bytes = 0;
    auto node = decode_node(detail::RuntimeTypeAccess::model(type), reader, limits, 0, running_bytes);
    if (!node) return Result<DynamicValue>::failure(node.error());
    return detail::DynamicValueAccess::create(type.identity(), std::move(node.value()), rt);
}

Result<SerializedSample> encode(
    const TopicIdentity& topic, const RuntimeType& type, const DynamicValue& value) {
    if (!detail::RuntimeTypeAccess::valid(type)) {
        return Result<SerializedSample>::failure(
            Error(ErrorCode::InvalidArgument, "RuntimeType is invalid"));
    }
    if (topic.topic_name.empty() || topic.wire_type_name.empty()) {
        return Result<SerializedSample>::failure(
            Error(ErrorCode::InvalidArgument, "TopicIdentity requires non-empty topic and wire type"));
    }
    if (topic.wire_type_name != type.identity().wire_type_name()) {
        return Result<SerializedSample>::failure(Error(
            ErrorCode::TypeMismatch, "TopicIdentity wire_type_name does not match RuntimeType"));
    }
    const auto* node = detail::DynamicValueAccess::root_node(value);
    if (!node || !node->model || !identities_match(type, value.root_type_identity())) {
        return Result<SerializedSample>::failure(
            Error(ErrorCode::TypeMismatch, "DynamicValue root identity does not match RuntimeType"));
    }

    const auto& rt = detail::RuntimeTypeAccess::runtime(type);
    const std::size_t max_payload =
        rt ? rt->policy().max_generic_payload_bytes
           : ExtensionResourcePolicy{}.max_generic_payload_bytes;

    std::vector<std::uint8_t> bytes;
    // Standard XCDR1 little-endian encapsulation header (0x0001, options 0x0000).
    bytes.push_back(0x00);
    bytes.push_back(0x01);
    bytes.push_back(0x00);
    bytes.push_back(0x00);

    CdrWriter writer(
        bytes, 4, DataRepresentation::Xcdr1, CdrEndianness::Little, max_payload);
    auto encoded = encode_node(*node, writer);
    if (!encoded) return Result<SerializedSample>::failure(encoded.error());

    auto payload =
        detail::OwnedPayloadAccess::create_from_vector(std::move(bytes), rt ? rt->payload_pool() : nullptr);
    if (!payload) return Result<SerializedSample>::failure(payload.error());

    GenericInstanceIdentity inst = detail::GenericInstanceKeyAccess::create_empty_identity();
    if (detail::RuntimeTypeAccess::model(type)->has_key_members()) {
        auto key = build_key_from_node(type, *node);
        if (!key) return Result<SerializedSample>::failure(key.error());
        inst = detail::GenericInstanceKeyAccess::create_full_identity(std::move(key.value()));
    }

    return Result<SerializedSample>::success(detail::SerializedSampleAccess::create(
        SampleKind::Data, type.identity(), topic, std::move(payload.value()), MessageInfo{},
        std::move(inst)));
}

Result<SerializedSample> make_data_sample(
    const RuntimeType& type, const TopicIdentity& topic, const OwnedPayload& payload) {
    if (!detail::RuntimeTypeAccess::valid(type)) {
        return Result<SerializedSample>::failure(
            Error(ErrorCode::InvalidArgument, "RuntimeType is invalid"));
    }
    if (topic.topic_name.empty() || topic.wire_type_name.empty()) {
        return Result<SerializedSample>::failure(
            Error(ErrorCode::InvalidArgument, "TopicIdentity requires non-empty topic and wire type"));
    }
    if (topic.wire_type_name != type.identity().wire_type_name()) {
        return Result<SerializedSample>::failure(Error(
            ErrorCode::TypeMismatch, "TopicIdentity wire_type_name does not match RuntimeType"));
    }
    if (!payload.valid()) {
        return Result<SerializedSample>::failure(
            Error(ErrorCode::InvalidArgument, "OwnedPayload must be valid for Data sample"));
    }

    GenericInstanceIdentity inst = detail::GenericInstanceKeyAccess::create_empty_identity();
    if (detail::RuntimeTypeAccess::model(type)->has_key_members()) {
        const auto& rt = detail::RuntimeTypeAccess::runtime(type);
        const ExtensionResourcePolicy limits = rt ? rt->policy() : ExtensionResourcePolicy{};
        const auto view = payload.bytes();
        CdrReader reader(
            view.data() + 4, view.size() - 4, payload.representation(), payload.endianness());
        std::size_t running_bytes = 0;
        auto node =
            decode_node(detail::RuntimeTypeAccess::model(type), reader, limits, 0, running_bytes);
        if (!node) return Result<SerializedSample>::failure(node.error());
        auto key = build_key_from_node(type, node.value());
        if (!key) return Result<SerializedSample>::failure(key.error());
        inst = detail::GenericInstanceKeyAccess::create_full_identity(std::move(key.value()));
    }

    return Result<SerializedSample>::success(detail::SerializedSampleAccess::create(
        SampleKind::Data, type.identity(), topic, payload, MessageInfo{}, std::move(inst)));
}

Result<GenericInstanceKey> extract_instance_key(
    const RuntimeType& type, const SerializedSample& sample) {
    if (!detail::RuntimeTypeAccess::valid(type)) {
        return Result<GenericInstanceKey>::failure(
            Error(ErrorCode::InvalidArgument, "RuntimeType is invalid"));
    }
    if (!sample.valid()) {
        return Result<GenericInstanceKey>::failure(
            Error(ErrorCode::InvalidArgument, "SerializedSample is invalid"));
    }
    if (detail::SerializedSampleAccess::is_from_static_bridge(sample)) {
        return Result<GenericInstanceKey>::failure(Error(
            ErrorCode::TypeMismatch,
            "Static typed bridge sample cannot be used for structural key extraction"));
    }
    if (!identities_match(type, sample.type())) {
        return Result<GenericInstanceKey>::failure(
            Error(ErrorCode::TypeMismatch, "SerializedSample type does not match RuntimeType"));
    }
    if (!detail::RuntimeTypeAccess::model(type)->has_key_members()) {
        return Result<GenericInstanceKey>::failure(
            Error(ErrorCode::Unsupported, "RuntimeType is not keyed"));
    }
    if (sample.instance().has_key()) {
        return Result<GenericInstanceKey>::success(sample.instance().key());
    }
    if (sample.kind() != SampleKind::Data) {
        return Result<GenericInstanceKey>::failure(Error(
            ErrorCode::Unsupported,
            "Lifecycle sample has only a KeyHash and no reversible GenericInstanceKey"));
    }

    const auto& payload = sample.payload();
    const auto view = payload.bytes();
    const auto& rt = detail::RuntimeTypeAccess::runtime(type);
    const ExtensionResourcePolicy limits = rt ? rt->policy() : ExtensionResourcePolicy{};
    CdrReader reader(
        view.data() + 4, view.size() - 4, payload.representation(), payload.endianness());
    std::size_t running_bytes = 0;
    auto node =
        decode_node(detail::RuntimeTypeAccess::model(type), reader, limits, 0, running_bytes);
    if (!node) return Result<GenericInstanceKey>::failure(node.error());
    return build_key_from_node(type, node.value());
}

Result<GenericInstanceKey> extract_instance_key(
    const RuntimeType& type, const DynamicValue& value) {
    if (!detail::RuntimeTypeAccess::valid(type)) {
        return Result<GenericInstanceKey>::failure(
            Error(ErrorCode::InvalidArgument, "RuntimeType is invalid"));
    }
    const auto* node = detail::DynamicValueAccess::root_node(value);
    if (!node || !node->model || !identities_match(type, value.root_type_identity())) {
        return Result<GenericInstanceKey>::failure(
            Error(ErrorCode::TypeMismatch, "DynamicValue identity does not match RuntimeType"));
    }
    return build_key_from_node(type, *node);
}

}  // namespace dmw
