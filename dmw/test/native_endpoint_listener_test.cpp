#include <atomic>
#include <cassert>
#include <cstring>
#include <future>
#include <string>
#include <thread>

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/publisher/DataWriterListener.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/DataReaderListener.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/topic/TopicDataType.hpp>
#include <fastdds/dds/topic/TypeSupport.hpp>

namespace {
class IntType final : public eprosima::fastdds::dds::TopicDataType {
public:
    IntType() {
        setName("dcl.native.EndpointListenerInt");
        m_typeSize = sizeof(int);
    }
    bool serialize(void* value, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        std::memcpy(payload->data, value, sizeof(int));
        payload->length = sizeof(int);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* value) override {
        if (payload->length != sizeof(int)) return false;
        std::memcpy(value, payload->data, sizeof(int));
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return [] { return static_cast<std::uint32_t>(sizeof(int)); };
    }
    void* createData() override { return new int(0); }
    void deleteData(void* value) override { delete static_cast<int*>(value); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};
}  // namespace

int main(int argc, char** argv) {
    using namespace eprosima::fastdds::dds;
    using eprosima::fastrtps::types::ReturnCode_t;
    assert(argc == 2);
    const bool exercise_reader = std::string(argv[1]) == "reader";
    assert(exercise_reader || std::string(argv[1]) == "writer");
    auto* factory = DomainParticipantFactory::get_instance();
    auto* participant = factory->create_participant(187, PARTICIPANT_QOS_DEFAULT);
    assert(participant);
    TypeSupport type(new IntType);
    assert(type.register_type(participant) == ReturnCode_t::RETCODE_OK);
    auto* topic = participant->create_topic(
        "dcl_native_endpoint_listener", type.get_type_name(), TOPIC_QOS_DEFAULT);
    auto* publisher = participant->create_publisher(PUBLISHER_QOS_DEFAULT);
    auto* subscriber = participant->create_subscriber(SUBSCRIBER_QOS_DEFAULT);
    assert(topic && publisher && subscriber);
    DataReaderListener first_reader, second_reader;
    DataWriterListener first_writer, second_writer;
    auto* reader = subscriber->create_datareader(topic, DATAREADER_QOS_DEFAULT, &first_reader);
    auto* writer = publisher->create_datawriter(topic, DATAWRITER_QOS_DEFAULT, &first_writer);
    assert(reader && writer);
    std::promise<void> start;
    auto released = start.get_future().share();
    std::thread observer([&] {
        released.wait();
        for (unsigned attempt = 0; attempt < 50000; ++attempt) {
            if (exercise_reader) {
                const auto* value = reader->get_listener();
                assert(value == &first_reader || value == &second_reader);
            } else {
                const auto* value = writer->get_listener();
                assert(value == &first_writer || value == &second_writer);
            }
        }
    });
    start.set_value();
    for (unsigned attempt = 0; attempt < 50000; ++attempt) {
        const auto mask = attempt % 2 ? StatusMask::all() : StatusMask::none();
        const auto result =
            exercise_reader
                ? reader->set_listener(attempt % 2 ? &first_reader : &second_reader, mask)
                : writer->set_listener(attempt % 2 ? &first_writer : &second_writer, mask);
        assert(result == ReturnCode_t::RETCODE_OK);
        if (attempt % 64 == 0) {
            int value = static_cast<int>(attempt);
            assert(writer->write(&value));
        }
    }
    observer.join();
    // Listener backing outlives both setter/getter activity and native endpoint
    // deletion. The test isolates pointer/mask synchronization, not facade UAF.
    assert(participant->delete_contained_entities() == ReturnCode_t::RETCODE_OK);
    assert(factory->delete_participant(participant) == ReturnCode_t::RETCODE_OK);
}
