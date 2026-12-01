#include <cassert>
#include <cstring>
#include <limits>
#include <cstdlib>
#include <new>
#include <chrono>
#include <thread>
#include <fstream>
#include <vector>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <fastdds/rtps/transport/UDPv4TransportDescriptor.h>
#include <fastrtps/xmlparser/XMLProfileManager.h>
#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>

#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "dmw/publisher.hpp"
#include "dmw/subscriber.hpp"
#include "impl/bounded_payload_pool.hpp"
#include "impl/native_profile.hpp"

namespace {
thread_local std::size_t rejected_size = 0;

class Codec final : public eprosima::fastdds::dds::TopicDataType {
public:
    Codec() {
        setName("DclNativeProfileInt");
        m_typeSize = 8;
    }
    bool serialize(void* source, eprosima::fastrtps::rtps::SerializedPayload_t* target) override {
        assert(target->max_size >= payload_size);
        std::memset(target->data, 0, payload_size);
        const unsigned char header[4]{0, 1, 0, 0};
        std::memcpy(target->data, header, 4);
        std::memcpy(target->data + 4, source, 4);
        target->length = payload_size;
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* source, void* target) override {
        if (source->length != 8) return false;
        std::memcpy(target, source->data + 4, 4);
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return [] { return payload_size; };
    }
    void* createData() override { return new int(0); }
    void deleteData(void* data) override { delete static_cast<int*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
    static inline std::uint32_t payload_size = 8;
};

void send_wire_sample(
    int socket, const eprosima::fastrtps::rtps::GUID_t& writer,
    const eprosima::fastrtps::rtps::GUID_t& reader, std::uint32_t sequence, int value,
    bool timestamp, std::uint32_t seconds, std::size_t payload_size) {
    std::vector<unsigned char> bytes{'R', 'T', 'P', 'S', 2, 3, 1, 15};
    auto append = [&](const unsigned char* data, std::size_t size) {
        bytes.insert(bytes.end(), data, data + size);
    };
    auto u16 = [&](std::uint16_t value) {
        bytes.push_back(value & 255);
        bytes.push_back(value >> 8);
    };
    auto u32 = [&](std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) bytes.push_back((value >> shift) & 255);
    };
    append(writer.guidPrefix.value, 12);
    bytes.push_back(0x0e);
    bytes.push_back(1);
    u16(12);
    append(reader.guidPrefix.value, 12);
    if (timestamp) {
        bytes.push_back(9);
        bytes.push_back(1);
        u16(8);
        u32(seconds);
        u32(0);
    }
    bytes.push_back(0x15);
    bytes.push_back(5);
    u16(20 + payload_size);
    u16(0);
    u16(16);
    append(reader.entityId.value, 4);
    append(writer.entityId.value, 4);
    u32(0);
    u32(sequence);
    bytes.insert(bytes.end(), {0, 1, 0, 0});
    u32(static_cast<std::uint32_t>(value));
    bytes.resize(bytes.size() + payload_size - 8, 0);
    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port = htons(50010);
    target.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(
        sendto(
            socket, bytes.data(), bytes.size(), 0, reinterpret_cast<sockaddr*>(&target),
            sizeof(target)) == static_cast<ssize_t>(bytes.size()));
}

void receive_metadata_and_bounds() {
    namespace native = eprosima::fastdds::dds;
    using Code = eprosima::fastrtps::types::ReturnCode_t;
    eprosima::fastrtps::LibrarySettingsAttributes settings;
    settings.intraprocess_delivery = eprosima::fastrtps::INTRAPROCESS_OFF;
    eprosima::fastrtps::xmlparser::XMLProfileManager::library_settings(settings);
    char path[] = "/tmp/dmw-profile-receive-XXXXXX";
    const int file = mkstemp(path);
    assert(file >= 0);
    assert(close(file) == 0);
    {
        std::ofstream xml(path);
        xml << R"(<dds><profiles><participant profile_name="receive"><rtps>
<defaultUnicastLocatorList><locator><udpv4><address>127.0.0.1</address><port>50010</port></udpv4></locator></defaultUnicastLocatorList>
</rtps></participant></profiles></dds>)";
        assert(xml.good());
    }
    dmw::ContextOptions options;
    options.domain_id = 159;
    options.native_limits.max_serialized_bytes = 8;
    options.deployment.profile = dmw::FastDdsProfileRef{path, "receive"};
    options.deployment.transport = dmw::TransportPolicy::UDPv4;
    options.deployment.interface_allowlist = std::vector<std::string>{"127.0.0.1"};
    auto context = dmw::Context::create(options);
    assert(context);
    assert(unlink(path) == 0);
    dmw::NodeOptions node_options;
    node_options.node_name = "receive_bounds";
    auto node = context.value()->create_node(node_options);
    assert(node);
    auto type = dmw::fastdds::create_message_type<Codec, int>();
    assert(type);
    auto qos = dmw::Qos::ros2_default();
    assert(qos.set_reliability(dmw::ReliabilityKind::BestEffort));
    auto subscriber = node.value()->create_subscriber(type.value(), "/receive_bounds", qos);
    assert(subscriber);
    auto* factory = native::DomainParticipantFactory::get_instance();
    native::DomainParticipantQos participant_qos;
    participant_qos.transport().use_builtin_transports = false;
    auto udp = std::make_shared<eprosima::fastdds::rtps::UDPv4TransportDescriptor>();
    udp->interfaceWhiteList.push_back("127.0.0.1");
    participant_qos.transport().user_transports.push_back(udp);
    auto* participant = factory->create_participant(159, participant_qos);
    assert(participant);
    native::TypeSupport peer_type(new Codec);
    assert(peer_type.register_type(participant) == Code::RETCODE_OK);
    auto* topic = participant->create_topic(
        "receive_bounds", peer_type->getName(), native::TOPIC_QOS_DEFAULT);
    auto* publisher = participant->create_publisher(native::PUBLISHER_QOS_DEFAULT);
    native::DataWriterQos writer_qos;
    writer_qos.data_sharing().off();
    writer_qos.reliability().kind = native::BEST_EFFORT_RELIABILITY_QOS;
    auto* writer = publisher->create_datawriter(topic, writer_qos);
    assert(writer);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    native::PublicationMatchedStatus status;
    for (;;) {
        assert(writer->get_publication_matched_status(status) == Code::RETCODE_OK);
        if (status.current_count && subscriber.value()->matched_publisher_count().value()) break;
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto reader_guid =
        eprosima::fastrtps::rtps::iHandle2GUID(status.last_subscription_handle);
    const int socket = ::socket(AF_INET, SOCK_DGRAM, 0);
    assert(socket >= 0);
    int output = 0;
    dmw::MessageInfo info;
    auto take = [&] {
        for (;;) {
            auto result = subscriber.value()->read(&output, info);
            if (!result || result.value()) return result;
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    send_wire_sample(socket, writer->guid(), reader_guid, 1, 43, true, 0, 8);
    assert(take().value());
    assert(output == 43);
    assert(info.writer_timestamp_valid && info.writer_timestamp == 0);
    assert(info.reader_timestamp_valid && info.writer_sequence_valid);
    send_wire_sample(socket, writer->guid(), reader_guid, 2, 43, true, 12, 8);
    assert(take().value());
    assert(info.writer_timestamp_valid && info.writer_timestamp == 12000000000LL);
    output = 71;
    info.writer_timestamp = 77;
    send_wire_sample(socket, writer->guid(), reader_guid, 3, 43, true, 12, 12);
    auto refused = take();
    assert(!refused && refused.error().code() == dmw::ErrorCode::ResourceExhausted);
    assert(output == 71 && info.writer_timestamp == 77 && info.writer_timestamp_valid);
    send_wire_sample(socket, writer->guid(), reader_guid, 4, 99, true, 0, 8);
    assert(take().value());
    assert(output == 99 && info.writer_sequence_valid);
    send_wire_sample(socket, writer->guid(), reader_guid, 5, 99, false, 0, 8);
    assert(take().value());
    assert(!info.writer_timestamp_valid && info.writer_timestamp == 0);
    assert(close(socket) == 0);
    subscriber.value().reset();
    node.value().reset();
    assert(context.value()->shutdown());
    assert(context.value()->finalize());
    assert(participant->delete_contained_entities() == Code::RETCODE_OK);
    assert(factory->delete_participant(participant) == Code::RETCODE_OK);
}

}  // namespace

void* operator new(std::size_t size) {
    if (rejected_size && size == rejected_size) throw std::bad_alloc();
    if (auto* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
void operator delete(void* value) noexcept { std::free(value); }
void operator delete(void* value, std::size_t) noexcept { std::free(value); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return ::operator new(size);
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}
void operator delete(void* value, const std::nothrow_t&) noexcept { ::operator delete(value); }

int main(int argc, char**) {
    assert(dmw::impl::native_profile_enabled());
    if (argc > 1) {
        assert(!dmw::impl::native_profile_available());
        auto context = dmw::Context::create({});
        assert(!context && context.error().code() == dmw::ErrorCode::Unsupported);
        return 0;
    }
    assert(dmw::impl::native_profile_available());
    receive_metadata_and_bounds();
    dmw::ContextOptions invalid;
    invalid.native_limits.max_serialized_bytes = std::numeric_limits<std::uint32_t>::max();
    auto rejected = dmw::Context::create(invalid);
    assert(!rejected && rejected.error().code() == dmw::ErrorCode::InvalidArgument);

    const auto block = dmw::impl::BoundedPayloadPool::allocation_size(8);
    dmw::ContextOptions options;
    options.domain_id = 158;
    options.native_limits.max_serialized_bytes = 64;
    options.native_limits.max_history_payload_bytes = 3 * block;
    options.native_limits.max_context_history_payload_bytes = 4 * block;
    auto context = dmw::Context::create(options);
    assert(context);
    dmw::NodeOptions node_options;
    node_options.node_name = "native_profile";
    auto node = context.value()->create_node(node_options);
    assert(node);
    auto type = dmw::fastdds::create_message_type<Codec, int>();
    assert(type);
    auto qos = dmw::Qos::ros2_default();
    assert(qos.set_history({dmw::HistoryKind::KeepAll, 0}));
    assert(qos.set_durability(dmw::DurabilityKind::TransientLocal));
    auto first = node.value()->create_publisher(type.value(), "/budget_one", qos);
    auto second = node.value()->create_publisher(type.value(), "/budget_two", qos);
    assert(first && second);
    int value = 41;
    for (int i = 0; i < 3; ++i) assert(first.value()->write(&value));
    auto endpoint_full = first.value()->write(&value);
    assert(!endpoint_full && endpoint_full.error().code() == dmw::ErrorCode::ResourceExhausted);
    assert(second.value()->write(&value));
    auto context_full = second.value()->write(&value);
    assert(!context_full && context_full.error().code() == dmw::ErrorCode::ResourceExhausted);
    first.value().reset();
    assert(second.value()->write(&value));
    assert(second.value()->write(&value));
    auto still_endpoint_full = second.value()->write(&value);
    assert(
        !still_endpoint_full &&
        still_endpoint_full.error().code() == dmw::ErrorCode::ResourceExhausted);
    second.value().reset();
    auto replacement = node.value()->create_publisher(type.value(), "/budget_one", qos);
    assert(replacement);
    rejected_size = block;
    bool allocation_failed = false;
    try {
        (void)replacement.value()->write(&value);
    } catch (const std::bad_alloc&) {
        allocation_failed = true;
    }
    rejected_size = 0;
    assert(allocation_failed);
    for (int i = 0; i < 3; ++i) assert(replacement.value()->write(&value));
    replacement.value().reset();
    node.value().reset();
    assert(context.value()->shutdown());
    assert(context.value()->finalize());
}
