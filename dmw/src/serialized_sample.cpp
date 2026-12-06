#include "dmw/serialized_sample.hpp"

#include "impl/serialized_sample_access.hpp"

namespace dmw {

class SerializedSample::Impl {
public:
    Impl(TypeIdentity type, TopicIdentity topic, OwnedPayload payload, MessageInfo info,
         std::optional<std::string> provider_schema_digest) noexcept
        : type_(std::move(type)), topic_(std::move(topic)), payload_(std::move(payload)),
          info_(info), provider_schema_digest_(std::move(provider_schema_digest)) {}

    TypeIdentity type_;
    TopicIdentity topic_;
    OwnedPayload payload_;
    MessageInfo info_{};
    std::optional<std::string> provider_schema_digest_;
};

bool SerializedSample::valid() const noexcept {
    if (!impl_)
        return false;
    if (!impl_->payload_.valid())
        return false;
    return impl_->type_.valid() && !impl_->topic_.topic_name.empty();
}

const TypeIdentity &SerializedSample::type() const noexcept {
    static const TypeIdentity empty;
    return impl_ ? impl_->type_ : empty;
}

const TopicIdentity &SerializedSample::topic() const noexcept {
    static const TopicIdentity empty;
    return impl_ ? impl_->topic_ : empty;
}

const OwnedPayload &SerializedSample::payload() const noexcept {
    static const OwnedPayload empty;
    return impl_ ? impl_->payload_ : empty;
}

const MessageInfo &SerializedSample::info() const noexcept {
    static const MessageInfo empty{};
    return impl_ ? impl_->info_ : empty;
}

std::optional<std::string_view> SerializedSample::provider_schema_digest() const noexcept {
    if (!impl_ || !impl_->provider_schema_digest_.has_value())
        return std::nullopt;
    return std::string_view(*impl_->provider_schema_digest_);
}

namespace detail {

SerializedSample SerializedSampleAccess::create(TypeIdentity type, TopicIdentity topic,
                                                OwnedPayload payload, MessageInfo info,
                                                std::optional<std::string> provider_schema_digest) {
    return SerializedSample(std::make_shared<const SerializedSample::Impl>(
        std::move(type), std::move(topic), std::move(payload), info,
        std::move(provider_schema_digest)));
}

} // namespace detail

} // namespace dmw
