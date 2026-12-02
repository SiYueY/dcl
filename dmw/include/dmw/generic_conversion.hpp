#ifndef DMW_GENERIC_CONVERSION_HPP_
#define DMW_GENERIC_CONVERSION_HPP_

#include "dmw/dynamic_value.hpp"
#include "dmw/generic_instance_key.hpp"
#include "dmw/result.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/serialized_sample.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {

DMW_PUBLIC Result<DynamicValue> decode(
    const RuntimeType& type, const SerializedSample& sample);

DMW_PUBLIC Result<SerializedSample> encode(
    const TopicIdentity& topic, const RuntimeType& type, const DynamicValue& value);

DMW_PUBLIC Result<SerializedSample> make_data_sample(
    const RuntimeType& type, const TopicIdentity& topic, const OwnedPayload& payload);

DMW_PUBLIC Result<GenericInstanceKey> extract_instance_key(
    const RuntimeType& type, const SerializedSample& sample);

DMW_PUBLIC Result<GenericInstanceKey> extract_instance_key(
    const RuntimeType& type, const DynamicValue& value);

}  // namespace dmw

#endif  // DMW_GENERIC_CONVERSION_HPP_
