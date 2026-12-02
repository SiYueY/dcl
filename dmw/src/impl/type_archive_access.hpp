#ifndef DMW_IMPL__TYPE_ARCHIVE_ACCESS_HPP_
#define DMW_IMPL__TYPE_ARCHIVE_ACCESS_HPP_

#include <cstdint>
#include <vector>

#include "dmw/type_archive.hpp"
#include "impl/extension_runtime.hpp"

namespace dmw::detail {

class TypeArchiveAccess {
public:
    static TypeArchive create(
        std::uint16_t major,
        std::uint16_t minor,
        TypeArchiveCodec codec,
        TypeIdentity root_identity,
        std::vector<TypeArchiveEntry> entries,
        dmw::impl::BudgetPool::Lease lease = {});
};

}  // namespace dmw::detail

#endif  // DMW_IMPL__TYPE_ARCHIVE_ACCESS_HPP_
