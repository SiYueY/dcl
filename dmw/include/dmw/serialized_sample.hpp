#ifndef DMW_SERIALIZED_SAMPLE_HPP_
#define DMW_SERIALIZED_SAMPLE_HPP_

#include <memory>
#include <optional>
#include <string_view>

#include "dmw/generic_instance_key.hpp"
#include "dmw/message_info.hpp"
#include "dmw/owned_payload.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/type_identity.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {

namespace detail {
class SerializedSampleAccess;
}  // namespace detail

enum class SampleKind {
    Data,
    Dispose,
    Unregister
};

class DMW_PUBLIC SerializedSample {
public:
    SerializedSample() noexcept = default;

    SerializedSample(const SerializedSample&) noexcept = default;
    SerializedSample& operator=(const SerializedSample&) noexcept = default;
    SerializedSample(SerializedSample&&) noexcept = default;
    SerializedSample& operator=(SerializedSample&&) noexcept = default;

    bool valid() const noexcept;

    SampleKind kind() const noexcept;

    const TypeIdentity& type() const noexcept;

    const TopicIdentity& topic() const noexcept;

    const OwnedPayload& payload() const noexcept;

    const MessageInfo& info() const noexcept;

    const GenericInstanceIdentity& instance() const noexcept;

    // Present only for the static typed CDR bridge; not XTypes identity proof.
    std::optional<std::string_view> provider_schema_digest() const noexcept;

private:
    friend class detail::SerializedSampleAccess;

    class Impl;

    explicit SerializedSample(std::shared_ptr<const Impl> impl) noexcept
    : impl_(std::move(impl)) {}

    std::shared_ptr<const Impl> impl_;
};

}  // namespace dmw

#endif  // DMW_SERIALIZED_SAMPLE_HPP_
