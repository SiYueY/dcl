#ifndef DMW_IMPL__GENERIC_SAMPLE_ACCESS_HPP_
#define DMW_IMPL__GENERIC_SAMPLE_ACCESS_HPP_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dmw/generic_instance_key.hpp"
#include "dmw/message_info.hpp"
#include "dmw/owned_payload.hpp"
#include "dmw/result.hpp"
#include "dmw/serialized_sample.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/type_identity.hpp"
#include "impl/extension_runtime.hpp"

namespace dmw::detail {

class OwnedPayloadAccess {
public:
    static Result<OwnedPayload> create(
        ByteView bytes, const std::shared_ptr<dmw::impl::BudgetPool>& pool);

    // The caller reserves before allocating the buffer. Ownership transfers
    // together with the reservation, including failure cleanup.
    static Result<OwnedPayload> create_from_reserved(
        std::vector<std::uint8_t> bytes, dmw::impl::BudgetPool::Lease lease);

    static Result<OwnedPayload> create_from_vector(
        std::vector<std::uint8_t> bytes, const std::shared_ptr<dmw::impl::BudgetPool>& pool);
};

class GenericInstanceKeyAccess {
public:
    static Result<GenericInstanceKey> create_key(
        TypeIdentity type, std::vector<std::uint8_t> canonical_bytes, KeyHash hash,
        const std::shared_ptr<dmw::impl::BudgetPool>& pool);

    static GenericInstanceIdentity create_empty_identity() noexcept;
    static GenericInstanceIdentity create_hash_identity(KeyHash hash);
    static GenericInstanceIdentity create_full_identity(GenericInstanceKey key);
};

class SerializedSampleAccess {
public:
    static SerializedSample create(
        SampleKind kind, TypeIdentity type, TopicIdentity topic, OwnedPayload payload,
        MessageInfo info, GenericInstanceIdentity instance,
        std::optional<std::string> provider_schema_digest = std::nullopt,
        bool from_static_bridge = false);

    static bool is_from_static_bridge(const SerializedSample& sample) noexcept;
};

}  // namespace dmw::detail

#endif  // DMW_IMPL__GENERIC_SAMPLE_ACCESS_HPP_
