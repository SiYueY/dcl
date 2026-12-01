#ifndef DMW_IMPL_NATIVE_SAMPLE_HPP_
#define DMW_IMPL_NATIVE_SAMPLE_HPP_

#include <cstdint>
#include <new>
#include <limits>

#include "dmw/fastdds/message_type.hpp"
#include "impl/type_identity_relations.hpp"

namespace dmw::impl {

// Private sample ABI shared by every DMW native registration. Concrete sample
// storage always belongs to its own provider; the tag never changes that ABI.
struct NativeSample {
    enum class Kind { TypedInput, TypedOutput, Internal };
    enum class Failure { None, Codec, Allocation, Resource };
    static constexpr std::uint64_t Magic = 0x44434c53414d504cULL;

    NativeSample(
        const MessageType& descriptor, Kind mode, const void* sample,
        std::uint32_t admitted_size = 0) noexcept
    : type(descriptor), kind(mode), data(sample), serialized_size(admitted_size) {}

    void rethrow_allocation() const {
        if (failure == Failure::Allocation) throw std::bad_alloc();
    }

    const std::uint64_t magic{Magic};
    const MessageType type;
    const Kind kind;
    const void* const data;
    Failure failure{Failure::None};
    std::uint32_t serialized_size{0};
    bool valid{false};
};

eprosima::fastdds::dds::TypeSupport make_native_type_support(
    const MessageType& type,
    std::size_t max_serialized_bytes = std::numeric_limits<std::uint32_t>::max(),
    std::shared_ptr<TypeIdentityRelations> relations = {},
    std::shared_ptr<TypeIdentityRelations::Facts> facts = {});

}  // namespace dmw::impl

#endif  // DMW_IMPL_NATIVE_SAMPLE_HPP_
