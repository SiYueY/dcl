#include "alt_test_message.hpp"

#include <fastcdr/Cdr.h>
#include <fastcdr/FastBuffer.h>

#include <cstdint>
#include <functional>

namespace testtypes {

AltTestMessagePubSubType::AltTestMessagePubSubType() {
    setName("test::TestMessage");
    m_typeSize = 8;
    m_isGetKeyDefined = false;
}

AltTestMessagePubSubType::~AltTestMessagePubSubType() = default;

bool AltTestMessagePubSubType::serialize(
    void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) {
    auto* msg = static_cast<AltTestMessage*>(data);
    try {
        eprosima::fastcdr::FastBuffer buf(
            reinterpret_cast<char*>(payload->data), payload->max_size);
        eprosima::fastcdr::Cdr ser(
            buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, eprosima::fastcdr::Cdr::DDS_CDR);
        payload->encapsulation = CDR_LE;
        ser.serialize_encapsulation();
        ser << msg->value;
        payload->length = static_cast<uint32_t>(ser.getSerializedDataLength());
        return true;
    } catch (...) {
        return false;
    }
}

bool AltTestMessagePubSubType::deserialize(
    eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) {
    auto* msg = static_cast<AltTestMessage*>(data);
    try {
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(payload->data), payload->length);
        eprosima::fastcdr::Cdr deser(
            buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, eprosima::fastcdr::Cdr::DDS_CDR);
        deser.read_encapsulation();
        deser >> msg->value;
        return true;
    } catch (...) {
        return false;
    }
}

std::function<uint32_t()> AltTestMessagePubSubType::getSerializedSizeProvider(void*) {
    return [] { return 8u; };
}

bool AltTestMessagePubSubType::getKey(
    void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) {
    return false;
}

void* AltTestMessagePubSubType::createData() { return new AltTestMessage(); }

void AltTestMessagePubSubType::deleteData(void* data) {
    delete static_cast<AltTestMessage*>(data);
}

}  // namespace testtypes
