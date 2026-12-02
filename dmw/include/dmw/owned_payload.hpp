#ifndef DMW_OWNED_PAYLOAD_HPP_
#define DMW_OWNED_PAYLOAD_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>

#include "dmw/byte_view.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {

class Context;
namespace detail {
class OwnedPayloadAccess;
}  // namespace detail

enum class DataRepresentation {
    Xcdr1,
    Xcdr2
};

enum class CdrEndianness {
    Big,
    Little
};

class DMW_PUBLIC OwnedPayload {
public:
    OwnedPayload() noexcept = default;

    OwnedPayload(const OwnedPayload&) noexcept = default;
    OwnedPayload& operator=(const OwnedPayload&) noexcept = default;
    OwnedPayload(OwnedPayload&&) noexcept = default;
    OwnedPayload& operator=(OwnedPayload&&) noexcept = default;

    bool valid() const noexcept;

    ByteView bytes() const noexcept;

    std::size_t size() const noexcept;

    std::uint16_t encapsulation_identifier() const noexcept;

    std::uint16_t encapsulation_options() const noexcept;

    DataRepresentation representation() const noexcept;

    CdrEndianness endianness() const noexcept;

private:
    friend class Context;
    friend class detail::OwnedPayloadAccess;

    class Impl;

    explicit OwnedPayload(std::shared_ptr<const Impl> impl) noexcept
    : impl_(std::move(impl)) {}

    std::shared_ptr<const Impl> impl_;
};

}  // namespace dmw

#endif  // DMW_OWNED_PAYLOAD_HPP_
