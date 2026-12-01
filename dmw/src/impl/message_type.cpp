#include "dmw/error.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "impl/message_type_impl.hpp"
#include "impl/native_type_identity.hpp"

namespace dmw {

namespace {

// Snapshot the provider metadata. The private unified native support owns the
// callback exception boundary; this wrapper remains a concrete provider codec.
class SafeTopicDataType final : public eprosima::fastdds::dds::TopicDataType {
public:
    explicit SafeTopicDataType(eprosima::fastdds::dds::TypeSupport support)
    : TopicDataType(*support.get()), support_(std::move(support)) {
        if (const auto id = type_identifier()) type_identifier(*id);
        if (const auto info = type_information()) type_information(*info);
        if (const auto object = type_object()) type_object(*object);
    }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        return support_->serialize(data, payload);
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        return support_->deserialize(payload, data);
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        return support_->getSerializedSizeProvider(data);
    }
    void* createData() override { return support_->createData(); }
    void deleteData(void* data) override { support_->deleteData(data); }
    bool getKey(
        void* data, eprosima::fastrtps::rtps::InstanceHandle_t* handle,
        bool force_md5 = false) override {
        return support_->getKey(data, handle, force_md5);
    }
    bool is_bounded() const override { return support_->is_bounded(); }
    bool is_plain() const override { return support_->is_plain(); }
    bool construct_sample(void* memory) const override {
        return support_->construct_sample(memory);
    }

private:
    eprosima::fastdds::dds::TypeSupport support_;
};

}  // namespace

Result<MessageType> MessageType::Impl::create(
    eprosima::fastdds::dds::TypeSupport type_support, std::type_index pubsub_type,
    fastdds::MessageTypeAdapter::ReceiveCommit receive_commit, std::string_view schema_digest) {
    if (!type_support) {
        return Result<MessageType>::failure(
            Error(ErrorCode::InvalidArgument, "Fast DDS type support must not be null"));
    }

    std::string wire_type_name(type_support->getName());
    if (wire_type_name.empty()) {
        return Result<MessageType>::failure(
            Error(ErrorCode::InvalidArgument, "Fast DDS wire type name must not be empty"));
    }

    if (schema_digest.find('\0') != std::string_view::npos)
        return Result<MessageType>::failure(
            Error(ErrorCode::InvalidArgument, "Schema digest contains a null character"));
    auto identity = impl::capture_type_identity(*type_support, wire_type_name);
    if (!identity) return Result<MessageType>::failure(std::move(identity.error()));
    eprosima::fastdds::dds::TypeSupport safe_support(
        new SafeTopicDataType(std::move(type_support)));
    auto impl = std::make_shared<MessageType::Impl>(
        std::move(safe_support), std::move(identity.value()), pubsub_type, receive_commit,
        std::string(schema_digest));
    return Result<MessageType>::success(MessageType(std::move(impl)));
}

namespace fastdds {

Result<MessageType> MessageTypeAdapter::create(
    eprosima::fastdds::dds::TypeSupport support, std::type_index type, ReceiveCommit receive_commit,
    std::string_view schema_digest) {
    return MessageType::Impl::create(std::move(support), type, receive_commit, schema_digest);
}

const eprosima::fastdds::dds::TypeSupport& MessageTypeAdapter::type_support(
    const MessageType& type) noexcept {
    return type.impl_->type_support();
}

std::type_index MessageTypeAdapter::pubsub_type(const MessageType& type) noexcept {
    return type.impl_->pubsub_type();
}

MessageTypeAdapter::ReceiveCommit MessageTypeAdapter::receive_commit(
    const MessageType& type) noexcept {
    return type.impl_->receive_commit();
}

}  // namespace fastdds
}  // namespace dmw
