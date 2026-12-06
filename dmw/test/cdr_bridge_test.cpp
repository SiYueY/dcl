#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

#include <fastcdr/Cdr.h>
#include <fastcdr/FastBuffer.h>
#include <fastcdr/config.h>

#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"

namespace {
struct Sample {
    std::int32_t value{0};
    std::string text;
};
#if FASTCDR_VERSION_MAJOR >= 2
constexpr auto kCdrVersion = eprosima::fastcdr::DDS_CDR;
#else
constexpr auto kCdrVersion = eprosima::fastcdr::Cdr::DDS_CDR;
#endif

class Codec final : public eprosima::fastdds::dds::TopicDataType {
public:
    Codec() {
        setName("DclCdrBridge");
        m_typeSize = 64;
        m_isGetKeyDefined = false;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
    }
    bool serialize(void* source, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        eprosima::fastcdr::FastBuffer buffer(
            reinterpret_cast<char*>(payload->data), payload->max_size);
        eprosima::fastcdr::Cdr cdr(buffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kCdrVersion);
        cdr.serialize_encapsulation();
        const auto& sample = *static_cast<Sample*>(source);
        cdr << sample.value << sample.text;
#if FASTCDR_VERSION_MAJOR >= 2
        payload->length = static_cast<std::uint32_t>(cdr.get_serialized_data_length());
#else
        payload->length = static_cast<std::uint32_t>(cdr.getSerializedDataLength());
#endif
        return true;
    }
    bool deserialize(
        eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* output) override {
        eprosima::fastcdr::FastBuffer buffer(
            reinterpret_cast<char*>(payload->data), payload->length);
        eprosima::fastcdr::Cdr cdr(buffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kCdrVersion);
        cdr.read_encapsulation();
        auto& sample = *static_cast<Sample*>(output);
        cdr >> sample.value;
        if (throw_allocation) throw std::bad_alloc();
        if (fail_decode) return false;
        cdr >> sample.text;
#if FASTCDR_VERSION_MAJOR >= 2
        return cdr.get_serialized_data_length() == payload->length;
#else
        return cdr.getSerializedDataLength() == payload->length;
#endif
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void* source) override {
        return [source] {
            return static_cast<std::uint32_t>(13 + static_cast<Sample*>(source)->text.size());
        };
    }
    void* createData() override {
        auto* sample = new Sample;
        ++live_samples;
        return sample;
    }
    void deleteData(void* sample) override {
        --live_samples;
        delete static_cast<Sample*>(sample);
    }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
    static inline bool fail_decode{false}, throw_allocation{false};
    static inline int live_samples{0};
};
using Adapter = dmw::fastdds::MessageTypeAdapter;
Adapter::ReceiveCommitStatus commit_status = Adapter::ReceiveCommitStatus::Success;
Adapter::ReceiveCommitStatus commit(const void* scratch, void* destination) noexcept {
    if (commit_status != Adapter::ReceiveCommitStatus::Success) return commit_status;
    return dmw::fastdds::detail::transactional_receive_commit<Sample>(scratch, destination);
}
}  // namespace

int main() {
    dmw::ContextOptions options;
    options.domain_id = 209;
    options.runtime_mode = dmw::RuntimeMode::DDS;
    options.native_limits.max_serialized_bytes = 128;
    auto created = dmw::Context::create(options);
    assert(created);
    auto context = std::move(created.value());
    auto descriptor = Adapter::create(
        eprosima::fastdds::dds::TypeSupport(new Codec), typeid(Codec), commit,
        std::string(64, 'a'));
    assert(descriptor);
    const auto& type = descriptor.value();
    const dmw::TopicIdentity topic{"/cdr_bridge", "DclCdrBridge"};
    Sample source{42, "a variable string"};
    auto serialized = context->serialize_message(type, topic, &source);
    assert(serialized);
    auto payload = serialized.value().payload().bytes();
    std::vector<std::uint8_t> bytes(payload.data(), payload.data() + payload.size());
    Sample destination{7, "unchanged"};
    auto unchanged = [&] {
        assert(destination.value == 7 && destination.text == "unchanged");
        assert(Codec::live_samples == 0);
    };
    auto decode = [&](const std::vector<std::uint8_t>& input,
                      std::string_view digest = std::string(64, 'a')) {
        return context->deserialize_message(
            type, topic, {input.data(), input.size()}, digest, &destination);
    };
    for (std::size_t size = bytes.size(); size-- > 0;) {
        auto truncated = bytes;
        truncated.resize(size);
        const auto failed = decode(truncated);
        assert(!failed && failed.error().code() == dmw::ErrorCode::ProtocolFault);
        unchanged();
    }
    auto trailing = bytes;
    trailing.push_back(0);
    assert(!decode(trailing));
    unchanged();
    Codec::fail_decode = true;
    assert(!decode(bytes));
    unchanged();
    Codec::fail_decode = false;
    Codec::throw_allocation = true;
    bool allocation_thrown = false;
    try {
        (void)decode(bytes);
    } catch (const std::bad_alloc&) {
        allocation_thrown = true;
    }
    assert(allocation_thrown);
    unchanged();
    Codec::throw_allocation = false;
    for (auto status :
         {Adapter::ReceiveCommitStatus::ResourceExhausted, Adapter::ReceiveCommitStatus::Failed}) {
        commit_status = status;
        assert(!decode(bytes));
        unchanged();
    }
    commit_status = Adapter::ReceiveCommitStatus::AllocationFailure;
    allocation_thrown = false;
    try {
        (void)decode(bytes);
    } catch (const std::bad_alloc&) {
        allocation_thrown = true;
    }
    assert(allocation_thrown);
    unchanged();
    commit_status = Adapter::ReceiveCommitStatus::Success;
    auto unknown = bytes;
    unknown[0] = unknown[1] = 0xff;
    const auto unsupported = decode(unknown);
    assert(!unsupported && unsupported.error().code() == dmw::ErrorCode::Unsupported);
    const auto no_digest = decode(bytes, "");
    assert(!no_digest && no_digest.error().code() == dmw::ErrorCode::Unsupported);
    const auto conflict = decode(bytes, "different");
    assert(!conflict && conflict.error().code() == dmw::ErrorCode::TypeMismatch);
    unchanged();
    assert(decode(bytes));
    assert(destination.value == source.value && destination.text == source.text);
    destination = {7, "unchanged"};
    Codec::fail_decode = true;
    assert(!context->deserialize_message(type, serialized.value(), &destination));
    unchanged();
    Codec::fail_decode = false;
    assert(context->deserialize_message(type, serialized.value(), &destination));
    assert(destination.value == source.value && destination.text == source.text);
    assert(Codec::live_samples == 0);
    assert(context->shutdown());
    assert(context->finalize());
}
