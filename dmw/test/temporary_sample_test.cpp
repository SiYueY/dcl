#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <typeindex>

#include "dmw/error.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "impl/temporary_sample.hpp"

namespace {

const unsigned char* last_payload_data = nullptr;
std::size_t serialize_calls = 0;

dmw::fastdds::MessageTypeAdapter::ReceiveCommitStatus failing_commit(const void*, void*) noexcept {
    return dmw::fastdds::MessageTypeAdapter::ReceiveCommitStatus::Failed;
}

dmw::fastdds::MessageTypeAdapter::ReceiveCommitStatus allocation_failure(
    const void*, void*) noexcept {
    return dmw::fastdds::MessageTypeAdapter::ReceiveCommitStatus::AllocationFailure;
}

dmw::fastdds::MessageTypeAdapter::ReceiveCommitStatus quota_failure(const void*, void*) noexcept {
    return dmw::fastdds::MessageTypeAdapter::ReceiveCommitStatus::ResourceExhausted;
}

struct LegacyValue {
    int value;
    LegacyValue& operator=(const LegacyValue& other) {
        value = other.value;
        throw 1;
    }
    friend void swap(LegacyValue&, LegacyValue&) noexcept(false) {}
};

class IntTopicDataType : public eprosima::fastdds::dds::TopicDataType {
public:
    IntTopicDataType() { setName("dmw.test.IntTopicDataType"); }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        if (serialize_calls != 0) assert(payload->data == last_payload_data);
        last_payload_data = payload->data;
        ++serialize_calls;
        payload->length = sizeof(int);
        std::memcpy(payload->data, data, sizeof(int));
        return true;
    }

    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        if (payload->length != sizeof(int)) {
            return false;
        }
        std::memcpy(data, payload->data, sizeof(int));
        return true;
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return [] { return static_cast<std::uint32_t>(sizeof(int)); };
    }

    void* createData() override { return new int(0); }
    void deleteData(void* data) override { delete static_cast<int*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

}  // namespace

int main() {
    auto type = dmw::fastdds::create_message_type<IntTopicDataType, int>();
    assert(type);
    auto sample = dmw::impl::TemporarySample::create(type.value());
    assert(sample);
    *static_cast<int*>(sample.value().data()) = 42;

    int output = 0;
    assert(sample.value().commit_to(&output));
    assert(output == 42);
    *static_cast<int*>(sample.value().data()) = 7;
    assert(sample.value().commit_to(&output));
    assert(output == 7);
    // The transactional adapter commits the typed scratch directly; it must
    // not serialize or deserialize merely to protect the user output.
    assert(serialize_calls == 0);

    auto fallback_type = dmw::fastdds::create_message_type<IntTopicDataType>();
    assert(fallback_type);
    auto fallback_sample = dmw::impl::TemporarySample::create(fallback_type.value());
    assert(!fallback_sample);
    assert(fallback_sample.error().code() == dmw::ErrorCode::Unsupported);
    assert(serialize_calls == 0);

    eprosima::fastdds::dds::TypeSupport support(new IntTopicDataType());
    auto failing_type = dmw::fastdds::MessageTypeAdapter::create(
        std::move(support), typeid(IntTopicDataType), &failing_commit);
    assert(failing_type);
    auto failing_sample = dmw::impl::TemporarySample::create(failing_type.value());
    assert(failing_sample);
    *static_cast<int*>(failing_sample.value().data()) = 99;
    output = 17;
    const auto failed = failing_sample.value().commit_to(&output);
    assert(!failed);
    assert(output == 17);

    for (auto callback : {&allocation_failure, &quota_failure}) {
        eprosima::fastdds::dds::TypeSupport codec(new IntTopicDataType());
        auto descriptor = dmw::fastdds::MessageTypeAdapter::create(
            std::move(codec), typeid(IntTopicDataType), callback);
        assert(descriptor);
        auto scratch = dmw::impl::TemporarySample::create(descriptor.value());
        assert(scratch);
        bool allocation_exception = false;
        try {
            auto result = scratch.value().commit_to(&output);
            assert(
                callback == &quota_failure && !result &&
                result.error().code() == dmw::ErrorCode::ResourceExhausted);
        } catch (const std::bad_alloc&) {
            allocation_exception = true;
        }
        assert(allocation_exception == (callback == &allocation_failure));
        assert(output == 17);
    }
    LegacyValue input{23}, destination{17};
    const auto legacy_status =
        dmw::fastdds::detail::transactional_receive_commit<LegacyValue>(&input, &destination);
    assert(legacy_status == dmw::fastdds::MessageTypeAdapter::ReceiveCommitStatus::Failed);
    assert(
        destination.value == 23);  // Consumed-sample legacy failure permits unspecified contents.
    return 0;
}
