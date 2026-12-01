#ifndef DMW_BYTE_VIEW_HPP_
#define DMW_BYTE_VIEW_HPP_

#include <cstddef>
#include <cstdint>

namespace dmw {

/// Borrowed bytes; an owning value must outlive every use of the view.
class ByteView {
public:
    constexpr ByteView() noexcept = default;
    constexpr ByteView(const std::uint8_t* data, std::size_t size) noexcept
    : data_(data), size_(size) {}

    constexpr const std::uint8_t* data() const noexcept { return data_; }

    constexpr std::size_t size() const noexcept { return size_; }

    constexpr bool empty() const noexcept { return size_ == 0; }

    constexpr bool valid() const noexcept { return size_ == 0 || data_ != nullptr; }

private:
    const std::uint8_t* data_{nullptr};
    std::size_t size_{0};
};

}  // namespace dmw

#endif  // DMW_BYTE_VIEW_HPP_
