#include "impl/payload_admission.hpp"
#include "impl/message_type_access.hpp"
#include "impl/context.hpp"

namespace dmw::impl {

Result<std::uint32_t> preflight_payload(
    const Context& context, const MessageType& type, const void* data) {
    const auto& codec = dmw::impl::MessageTypeAccess::codec(type);
    const auto size = codec->getSerializedSizeProvider(const_cast<void*>(data))();
    if (size < 4)
        return Result<std::uint32_t>::failure(
            Error(ErrorCode::ProtocolFault, "Provider returned an invalid CDR size"));
    if (size > context.effective_deployment().native_limits.max_serialized_bytes)
        return Result<std::uint32_t>::failure(
            Error(ErrorCode::ResourceExhausted, "Serialized sample exceeds the payload limit"));
    return Result<std::uint32_t>::success(size);
}

}  // namespace dmw::impl
