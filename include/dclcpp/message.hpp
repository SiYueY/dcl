#pragma once

namespace dclcpp {

struct MessageTypeDescriptor {
    void* (*create_topic_data_type)();
    void (*destroy_topic_data_type)(void*) noexcept;
};

}  // namespace dclcpp

namespace dds {

using ::dclcpp::MessageTypeDescriptor;

template <class MessageType>
inline const MessageTypeDescriptor& message_type_descriptor() noexcept {
    static const MessageTypeDescriptor type{
        []() -> void* { return new MessageType(); },
        [](void* pointer) noexcept { delete static_cast<MessageType*>(pointer); }};
    return type;
}

}  // namespace dds
