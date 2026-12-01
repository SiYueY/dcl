#include "impl/message_type_impl.hpp"

namespace dmw {

std::string_view MessageType::type_name() const noexcept { return impl_->wire_type_name(); }

const TypeIdentity& MessageType::identity() const noexcept { return impl_->identity(); }

std::optional<std::string_view> MessageType::schema_digest() const noexcept {
    return impl_->schema_digest();
}

}  // namespace dmw
