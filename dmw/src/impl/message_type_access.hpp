#ifndef DMW_IMPL_MESSAGE_TYPE_ACCESS_HPP_
#define DMW_IMPL_MESSAGE_TYPE_ACCESS_HPP_

#include "dmw/fastdds/message_type.hpp"

namespace dmw::impl {

// A const TypeSupport handle still exposes a mutable native TopicDataType.
// Keep this capability inside the runtime so provider metadata snapshots cannot
// be mutated through the public descriptor after construction.
class MessageTypeAccess {
public:
    static const eprosima::fastdds::dds::TypeSupport& codec(const MessageType& type) noexcept {
        return fastdds::MessageTypeAdapter::type_support(type);
    }
};

}  // namespace dmw::impl

#endif  // DMW_IMPL_MESSAGE_TYPE_ACCESS_HPP_
