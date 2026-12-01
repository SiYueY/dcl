#ifndef DMW_IMPL__MESSAGE_TYPE_IMPL_HPP_
#define DMW_IMPL__MESSAGE_TYPE_IMPL_HPP_

#include <string>
#include <typeindex>
#include <utility>

#include "dmw/fastdds/message_type.hpp"

namespace dmw {

class MessageType::Impl {
public:
    Impl(
        eprosima::fastdds::dds::TypeSupport type_support, TypeIdentity identity,
        std::type_index pubsub_type, fastdds::MessageTypeAdapter::ReceiveCommit receive_commit,
        std::string schema_digest)
    : type_support_(std::move(type_support)),
      identity_(std::move(identity)),
      pubsub_type_(pubsub_type),
      receive_commit_(receive_commit),
      schema_digest_(std::move(schema_digest)) {}

    static Result<MessageType> create(
        eprosima::fastdds::dds::TypeSupport type_support, std::type_index pubsub_type,
        fastdds::MessageTypeAdapter::ReceiveCommit receive_commit, std::string_view schema_digest);
    std::string_view wire_type_name() const noexcept { return identity_.wire_type_name(); }
    const TypeIdentity& identity() const noexcept { return identity_; }
    std::optional<std::string_view> schema_digest() const noexcept {
        return schema_digest_.empty() ? std::nullopt
                                      : std::optional<std::string_view>(schema_digest_);
    }
    const eprosima::fastdds::dds::TypeSupport& type_support() const noexcept {
        return type_support_;
    }
    std::type_index pubsub_type() const noexcept { return pubsub_type_; }
    fastdds::MessageTypeAdapter::ReceiveCommit receive_commit() const noexcept {
        return receive_commit_;
    }

private:
    friend class MessageType;
    friend class fastdds::MessageTypeAdapter;

    eprosima::fastdds::dds::TypeSupport type_support_;
    const TypeIdentity identity_;
    const std::type_index pubsub_type_;
    const fastdds::MessageTypeAdapter::ReceiveCommit receive_commit_;
    const std::string schema_digest_;
};

}  // namespace dmw

#endif  // DMW_IMPL__MESSAGE_TYPE_IMPL_HPP_
