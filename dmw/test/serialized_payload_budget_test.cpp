#include <cassert>
#include <cstring>
#include <future>
#include <stdexcept>
#include <vector>

#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "dmw/owned_payload.hpp"
#include "dmw/serialized_sample.hpp"

namespace {

class Codec final : public eprosima::fastdds::dds::TopicDataType {
public:
    Codec() {
        setName("DclPayloadBudget");
        m_typeSize = 32;
        m_isGetKeyDefined = false;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
    }

    bool serialize(void* source, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        if (fail) return false;
        if (throw_allocation) throw std::bad_alloc();
        const auto& bytes = *static_cast<const std::vector<std::uint8_t>*>(source);
        if (bytes.size() > payload->max_size) return false;
        std::memcpy(payload->data, bytes.data(), bytes.size());
        payload->length = static_cast<std::uint32_t>(bytes.size());
        return true;
    }

    bool deserialize(
        eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* output) override {
        auto& bytes = *static_cast<std::vector<std::uint8_t>*>(output);
        bytes.assign(payload->data, payload->data + payload->length);
        return true;
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void* source) override {
        return [source] {
            return static_cast<std::uint32_t>(
                static_cast<std::vector<std::uint8_t>*>(source)->size());
        };
    }

    void* createData() override { return new std::vector<std::uint8_t>(); }
    void deleteData(void* data) override { delete static_cast<std::vector<std::uint8_t>*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }

    static inline bool fail{false};
    static inline bool throw_allocation{false};
};

}  // namespace

int main() {
    dmw::ContextOptions options;
    options.domain_id = 147;
    options.runtime_mode = dmw::RuntimeMode::DDS;
    options.native_limits.max_serialized_bytes = 16;
    options.native_limits.max_live_serialized_payload_bytes = 15;
    auto invalid = dmw::Context::create(options);
    assert(!invalid && invalid.error().code() == dmw::ErrorCode::InvalidArgument);
    options.native_limits.max_live_serialized_payload_bytes = 16;
    auto created = dmw::Context::create(options);
    assert(created);
    auto context = std::move(created.value());
    const auto effective = context->effective_deployment();
    assert(effective && effective.value().native_limits.max_live_serialized_payload_bytes == 16);

    std::vector<std::uint8_t> bytes(8, 0);
    bytes[1] = 1;
    const dmw::ByteView view(bytes.data(), bytes.size());
    auto first = context->make_owned_payload(view);
    assert(first);
    auto shared = first.value();
    auto second = context->make_owned_payload(view);
    assert(second);
    auto full = context->make_owned_payload(view);
    assert(!full && full.error().code() == dmw::ErrorCode::ResourceExhausted);
    first.value() = {};
    assert(!context->make_owned_payload(view));
    shared = {};
    auto released = context->make_owned_payload(view);
    assert(released);
    second.value() = {};
    released.value() = {};

    std::vector<std::uint8_t> oversized(17, 0);
    oversized[1] = 1;
    auto too_large = context->make_owned_payload({oversized.data(), oversized.size()});
    assert(!too_large && too_large.error().code() == dmw::ErrorCode::ResourceExhausted);
    const std::uint8_t bad_header[4] = {0xff, 0xff, 0, 0};
    assert(!context->make_owned_payload({bad_header, 4}));

    auto type =
        dmw::fastdds::create_message_type<Codec, std::vector<std::uint8_t>>(std::string(64, 'a'));
    assert(type);
    const dmw::TopicIdentity topic{"/payload", "DclPayloadBudget"};
    Codec::fail = true;
    assert(!context->serialize_message(type.value(), topic, &bytes));
    Codec::fail = false;
    Codec::throw_allocation = true;
    bool allocation_thrown = false;
    try {
        (void)context->serialize_message(type.value(), topic, &bytes);
    } catch (const std::bad_alloc&) {
        allocation_thrown = true;
    }
    assert(allocation_thrown);
    Codec::throw_allocation = false;
    auto sample = context->serialize_message(type.value(), topic, &bytes);
    assert(sample && sample.value().payload().size() == 8);
    auto payload_copy = sample.value().payload();
    auto other = context->make_owned_payload(view);
    assert(other);
    auto saturated = context->serialize_message(type.value(), topic, &bytes);
    assert(!saturated && saturated.error().code() == dmw::ErrorCode::ResourceExhausted);
    sample.value() = {};
    assert(!context->make_owned_payload(view));
    payload_copy = {};
    other.value() = {};

    auto left = std::async(std::launch::async, [&] { return context->make_owned_payload(view); });
    auto right = std::async(std::launch::async, [&] { return context->make_owned_payload(view); });
    auto a = left.get();
    auto b = right.get();
    assert(a && b && !context->make_owned_payload(view));
    assert(context->shutdown());
    assert(context->finalize());
    context.reset();
    // Immutable backing keeps only the lease alive, never the Participant.
    assert(a.value().bytes().data()[1] == 1 && b.value().size() == 8);
    a.value() = {};
    b.value() = {};
}
