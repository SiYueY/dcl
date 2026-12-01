#ifndef DMW_IMPL_NATIVE_TYPE_IDENTITY_HPP_
#define DMW_IMPL_NATIVE_TYPE_IDENTITY_HPP_

#include <string>

#include <fastdds/dds/topic/TopicDataType.hpp>

#include "dmw/result.hpp"
#include "dmw/type_identity.hpp"

namespace dmw::impl {

Result<TypeIdentity> capture_type_identity(
    const eprosima::fastdds::dds::TopicDataType& codec, std::string wire_name);

}  // namespace dmw::impl

#endif  // DMW_IMPL_NATIVE_TYPE_IDENTITY_HPP_
