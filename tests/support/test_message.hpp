#pragma once

#include <fastdds/dds/topic/TopicDataType.hpp>

#include <cstdint>
#include <functional>

namespace testtypes {

struct TestMessage {
    int32_t value = 0;
};

class TestMessagePubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    using type = TestMessage;

    TestMessagePubSubType();
    ~TestMessagePubSubType() override;

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override;
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override;
    std::function<uint32_t()> getSerializedSizeProvider(void* data) override;
    bool getKey(
        void* data, eprosima::fastrtps::rtps::InstanceHandle_t* ihandle,
        bool force_md5 = false) override;
    void* createData() override;
    void deleteData(void* data) override;
};

}  // namespace testtypes
