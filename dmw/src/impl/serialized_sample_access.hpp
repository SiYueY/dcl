#ifndef DMW_IMPL__SERIALIZED_SAMPLE_ACCESS_HPP_
#define DMW_IMPL__SERIALIZED_SAMPLE_ACCESS_HPP_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dmw/message_info.hpp"
#include "dmw/owned_payload.hpp"
#include "dmw/result.hpp"
#include "dmw/serialized_sample.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/type_identity.hpp"
#include "impl/serialized_payload_budget.hpp"

namespace dmw::detail {

class OwnedPayloadAccess {
public:
    static Result<void> validate_header(ByteView bytes);

    static Result<OwnedPayload>
    create(ByteView bytes, const std::shared_ptr<dmw::impl::SerializedPayloadBudget> &pool);

    // The caller reserves before allocating the buffer. Ownership transfers
    // together with the reservation, including failure cleanup.
    static Result<OwnedPayload>
    create_from_reserved(std::vector<std::uint8_t> bytes,
                         dmw::impl::SerializedPayloadBudget::Lease lease);
};

class SerializedSampleAccess {
public:
    static SerializedSample
    create(TypeIdentity type, TopicIdentity topic, OwnedPayload payload, MessageInfo info,
           std::optional<std::string> provider_schema_digest = std::nullopt);
};

} // namespace dmw::detail

#endif // DMW_IMPL__SERIALIZED_SAMPLE_ACCESS_HPP_
