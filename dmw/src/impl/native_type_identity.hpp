#ifndef DMW_IMPL_NATIVE_TYPE_IDENTITY_HPP_
#define DMW_IMPL_NATIVE_TYPE_IDENTITY_HPP_

#include <string>

#include <fastdds/dds/topic/TopicDataType.hpp>
#include <fastrtps/types/TypeObject.h>

#include "dmw/result.hpp"
#include "dmw/type_identity.hpp"

namespace dmw::impl {

Result<TypeIdentity> capture_type_identity(
    const eprosima::fastdds::dds::TopicDataType& codec, std::string wire_name);

TypeIdentity capture_discovered_type_identity(
    const eprosima::fastrtps::types::TypeInformation& info, std::string wire_name) noexcept;

}  // namespace dmw::impl

#endif  // DMW_IMPL_NATIVE_TYPE_IDENTITY_HPP_
