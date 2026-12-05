#ifndef DMW_IMPL_PAYLOAD_ADMISSION_HPP_
#define DMW_IMPL_PAYLOAD_ADMISSION_HPP_

#include <cstdint>
#include "dmw/message_type.hpp"
#include "dmw/result.hpp"

namespace dmw::impl {
class Context;
Result<std::uint32_t> preflight_payload(
    const Context& context, const MessageType& type, const void* data);
}  // namespace dmw::impl

#endif
