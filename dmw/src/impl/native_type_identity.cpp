#include "impl/native_type_identity.hpp"

#include <algorithm>
#include <vector>

#include <fastrtps/types/TypeIdentifier.h>
#include <fastrtps/types/TypeObject.h>

#include "impl/type_identity.hpp"

namespace dmw::impl {
namespace {

namespace xt = eprosima::fastrtps::types;
using Bytes = std::vector<std::uint8_t>;

Result<Bytes> hash_identifier(const xt::TypeIdentifier& id, std::uint8_t expected_kind = 0) {
    if (id._d() == xt::TK_NONE) return Result<Bytes>::success({});
    if (id._d() != xt::EK_MINIMAL && id._d() != xt::EK_COMPLETE)
        return Result<Bytes>::failure(Error(
            ErrorCode::Unsupported,
            "Provider TypeIdentifier kind requires additional codec qualification"));
    if (expected_kind != 0 && id._d() != expected_kind)
        return Result<Bytes>::failure(
            Error(ErrorCode::TypeMismatch, "TypeInformation identity facet mismatch"));
    // DDS CDR LE's hash-identifier arm is one discriminator octet followed by
    // the 14-octet equivalence hash; no encapsulation, alignment or native object.
    Bytes bytes;
    bytes.reserve(15);
    bytes.push_back(id._d());
    const auto& hash = id.equivalence_hash();
    bytes.insert(bytes.end(), hash, hash + sizeof(xt::EquivalenceHash));
    return Result<Bytes>::success(std::move(bytes));
}

}  // namespace

Result<TypeIdentity> capture_type_identity(
    const eprosima::fastdds::dds::TopicDataType& codec, std::string name) {
    Bytes minimal, complete;
    if (const auto info = codec.type_information()) {
        auto a = hash_identifier(
            info->type_information.minimal().typeid_with_size().type_id(), xt::EK_MINIMAL);
        if (!a) return Result<TypeIdentity>::failure(std::move(a.error()));
        auto b = hash_identifier(
            info->type_information.complete().typeid_with_size().type_id(), xt::EK_COMPLETE);
        if (!b) return Result<TypeIdentity>::failure(std::move(b.error()));
        minimal = std::move(a.value());
        complete = std::move(b.value());
    }
    const bool has_information_facts = !minimal.empty() || !complete.empty();
    if (const auto v1 = codec.type_identifier()) {
        auto encoded = hash_identifier(v1->m_type_identifier);
        if (!encoded) return Result<TypeIdentity>::failure(std::move(encoded.error()));
        if (!encoded.value().empty()) {
            auto& facet = encoded.value().front() == xt::EK_MINIMAL ? minimal : complete;
            if (!facet.empty() && facet != encoded.value())
                return Result<TypeIdentity>::failure(
                    Error(ErrorCode::TypeMismatch, "TypeIdentifier and TypeInformation disagree"));
            // Do not manufacture a pair relation from independent V1 and
            // TypeInformation fields when the matching facet is absent.
            if (!has_information_facts || !facet.empty()) facet = std::move(encoded.value());
        }
    }
    return Result<TypeIdentity>::success(
        TypeIdentityAccess::create(std::move(name), std::move(minimal), std::move(complete)));
}

TypeIdentity capture_discovered_type_identity(
    const eprosima::fastrtps::types::TypeInformation& info, std::string name) noexcept {
    try {
        Bytes minimal, complete;
        if (auto a = hash_identifier(info.minimal().typeid_with_size().type_id(), xt::EK_MINIMAL);
            a) {
            minimal = std::move(a.value());
        }
        if (auto b = hash_identifier(info.complete().typeid_with_size().type_id(), xt::EK_COMPLETE);
            b) {
            complete = std::move(b.value());
        }
        return TypeIdentityAccess::create(std::move(name), std::move(minimal), std::move(complete));
    } catch (...) {
        return TypeIdentity{};
    }
}

}  // namespace dmw::impl
