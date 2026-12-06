#include <cassert>
#include <cstdlib>
#include <cstring>
#include <new>

#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"

namespace {
thread_local std::size_t fail_after = 0;

class Codec final : public eprosima::fastdds::dds::TopicDataType {
public:
    Codec() {
        setName("DclOwnedFault");
        m_typeSize = 8;
        m_isGetKeyDefined = false;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
    }
    bool serialize(void* source, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        std::memcpy(payload->data, source, 8);
        payload->length = 8;
        return true;
    }
    bool deserialize(
        eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* output) override {
        if (payload->length != 8) return false;
        std::memcpy(output, payload->data, 8);
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return [] { return 8U; };
    }
    void* createData() override { return new std::uint8_t[8]; }
    void deleteData(void* data) override { delete[] static_cast<std::uint8_t*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};
}  // namespace

void* operator new(std::size_t size) {
    if (fail_after && --fail_after == 0) throw std::bad_alloc();
    if (auto* memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return ::operator new(size);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](std::size_t size, const std::nothrow_t& tag) noexcept {
    return ::operator new(size, tag);
}
void operator delete(void* pointer, const std::nothrow_t&) noexcept { std::free(pointer); }
void operator delete[](void* pointer, const std::nothrow_t&) noexcept { std::free(pointer); }

int main() {
    dmw::ContextOptions options;
    options.domain_id = 211;
    options.runtime_mode = dmw::RuntimeMode::DDS;
    options.native_limits.max_serialized_bytes = 8;
    options.native_limits.max_live_serialized_payload_bytes = 8;
    auto created = dmw::Context::create(options);
    assert(created);
    auto context = std::move(created.value());
    const std::uint8_t bytes[] = {0, 1, 0, 0, 1, 2, 3, 4};
    const dmw::ByteView input(bytes, sizeof(bytes));
    // Copy allocation and immutable backing/control-block allocation must
    // propagate bad_alloc, independently of a known quota refusal.
    for (std::size_t stage : {1U, 2U}) {
        bool threw = false;
        fail_after = stage;
        try {
            (void)context->make_owned_payload(input);
        } catch (const std::bad_alloc&) {
            threw = true;
        }
        fail_after = 0;
        assert(threw);
        auto recovered = context->make_owned_payload(input);
        assert(recovered && recovered.value().size() == sizeof(bytes));
        auto full = context->make_owned_payload(input);
        assert(!full && full.error().code() == dmw::ErrorCode::ResourceExhausted);
    }
    auto type = dmw::fastdds::create_message_type<Codec>(std::string(64, 'a'));
    assert(type);
    const dmw::TopicIdentity topic{"/allocation", "DclOwnedFault"};
    // Buffer, OwnedPayload backing, schema string and SerializedSample backing
    // fail independently; each must return the entire reserved byte capacity.
    for (std::size_t stage : {1U, 2U, 3U, 4U}) {
        bool threw = false;
        fail_after = stage;
        try {
            (void)context->serialize_message(type.value(), topic, bytes);
        } catch (const std::bad_alloc&) {
            threw = true;
        }
        fail_after = 0;
        assert(threw);
        auto recovered = context->make_owned_payload(input);
        assert(recovered);
    }
    auto final = context->make_owned_payload(input);
    assert(final);
    assert(context->shutdown());
    assert(context->finalize());
    context.reset();
    assert(final.value().bytes().data()[4] == 1);
}
