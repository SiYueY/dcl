#include "dmw/serialized_sample.hpp"

#include "impl/generic_sample_access.hpp"

namespace dmw {

class SerializedSample::Impl {
public:
    Impl(
        SampleKind kind, TypeIdentity type, TopicIdentity topic, OwnedPayload payload,
        MessageInfo info, GenericInstanceIdentity instance,
        std::optional<std::string> provider_schema_digest, bool from_static_bridge) noexcept
    : kind_(kind),
      type_(std::move(type)),
      topic_(std::move(topic)),
      payload_(std::move(payload)),
      info_(info),
      instance_(std::move(instance)),
      provider_schema_digest_(std::move(provider_schema_digest)),
      from_static_bridge_(from_static_bridge) {}

    SampleKind kind_{SampleKind::Data};
    TypeIdentity type_;
    TopicIdentity topic_;
    OwnedPayload payload_;
    MessageInfo info_{};
    GenericInstanceIdentity instance_;
    std::optional<std::string> provider_schema_digest_;
    bool from_static_bridge_{false};
};

bool SerializedSample::valid() const noexcept {
    if (!impl_) return false;
    if (impl_->kind_ == SampleKind::Data && !impl_->payload_.valid()) return false;
    return impl_->type_.valid() && !impl_->topic_.topic_name.empty();
}

SampleKind SerializedSample::kind() const noexcept {
    return impl_ ? impl_->kind_ : SampleKind::Data;
}

const TypeIdentity& SerializedSample::type() const noexcept {
    static const TypeIdentity empty;
    return impl_ ? impl_->type_ : empty;
}

const TopicIdentity& SerializedSample::topic() const noexcept {
    static const TopicIdentity empty;
    return impl_ ? impl_->topic_ : empty;
}

const OwnedPayload& SerializedSample::payload() const noexcept {
    static const OwnedPayload empty;
    return impl_ ? impl_->payload_ : empty;
}

const MessageInfo& SerializedSample::info() const noexcept {
    static const MessageInfo empty{};
    return impl_ ? impl_->info_ : empty;
}

const GenericInstanceIdentity& SerializedSample::instance() const noexcept {
    static const GenericInstanceIdentity empty;
    return impl_ ? impl_->instance_ : empty;
}

std::optional<std::string_view> SerializedSample::provider_schema_digest() const noexcept {
    if (!impl_ || !impl_->provider_schema_digest_.has_value()) return std::nullopt;
    return std::string_view(*impl_->provider_schema_digest_);
}

namespace detail {

SerializedSample SerializedSampleAccess::create(
    SampleKind kind, TypeIdentity type, TopicIdentity topic, OwnedPayload payload,
    MessageInfo info, GenericInstanceIdentity instance,
    std::optional<std::string> provider_schema_digest, bool from_static_bridge) {
    return SerializedSample(std::make_shared<const SerializedSample::Impl>(
        kind, std::move(type), std::move(topic), std::move(payload), info, std::move(instance),
        std::move(provider_schema_digest), from_static_bridge));
}

bool SerializedSampleAccess::is_from_static_bridge(const SerializedSample& sample) noexcept {
    return sample.impl_ != nullptr && sample.impl_->from_static_bridge_;
}

}  // namespace detail

}  // namespace dmw
