// Test-only ELF interposition. This library is never installed or linked into DMW.
#include <atomic>
#include <cstdlib>
#include <dlfcn.h>

#include <fastrtps/config.h>
#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/domain/DomainParticipantListener.hpp>
#include <fastdds/dds/publisher/DataWriterListener.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>

namespace {
std::atomic<unsigned> contained_calls{0};
std::atomic<unsigned> participant_calls{0};
std::atomic<unsigned> detach_calls{0};
std::atomic<unsigned> fault_mode{0};
std::atomic<unsigned> child_fault_calls{0};
std::atomic<eprosima::fastdds::dds::DomainParticipant*> created_participant{nullptr};
std::atomic<eprosima::fastdds::dds::DataWriter*> created_writer{nullptr};
std::atomic<eprosima::fastdds::dds::DataReader*> created_reader{nullptr};

template <class Function>
Function original(const char* name) {
    auto* symbol = dlsym(RTLD_NEXT, name);
    if (symbol == nullptr) std::abort();
    return reinterpret_cast<Function>(symbol);
}
}  // namespace

namespace eprosima::fastdds::dds {

DomainParticipant* DomainParticipantFactory::create_participant(
    DomainId_t domain, const DomainParticipantQos& qos, DomainParticipantListener* listener,
    const StatusMask& mask) {
    using Function =
        DomainParticipant* (*)(DomainParticipantFactory*, DomainId_t, const DomainParticipantQos&, DomainParticipantListener*, const StatusMask&);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds24DomainParticipantFactory18create_participantEjRKNS1_"
        "20DomainParticipantQosEPNS1_25DomainParticipantListenerERKNS1_10StatusMaskE");
    auto* result = real(this, domain, qos, listener, mask);
    created_participant.store(result);
    if (fault_mode.load() == 25) throw 25;
    return result;
}

#if FASTRTPS_VERSION_MINOR >= 14 || DMW_USE_CONTROLLED_NATIVE_PROFILE
DataWriter* Publisher::create_datawriter(
    Topic* topic, const DataWriterQos& qos, DataWriterListener* listener, const StatusMask& mask,
    std::shared_ptr<eprosima::fastrtps::rtps::IPayloadPool> pool) {
    using Function =
        DataWriter* (*)(Publisher*, Topic*, const DataWriterQos&, DataWriterListener*, const StatusMask&, std::shared_ptr<eprosima::fastrtps::rtps::IPayloadPool>);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds9Publisher17create_datawriterEPNS1_5TopicERKNS1_"
        "13DataWriterQosEPNS1_18DataWriterListenerERKNS1_10StatusMaskE"
        "St10shared_ptrINS_8fastrtps4rtps12IPayloadPoolEE");
    auto* result = real(this, topic, qos, listener, mask, std::move(pool));
#else
DataWriter* Publisher::create_datawriter(
    Topic* topic, const DataWriterQos& qos, DataWriterListener* listener, const StatusMask& mask) {
    using Function =
        DataWriter* (*)(Publisher*, Topic*, const DataWriterQos&, DataWriterListener*, const StatusMask&);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds9Publisher17create_datawriterEPNS1_5TopicERKNS1_"
        "13DataWriterQosEPNS1_18DataWriterListenerERKNS1_10StatusMaskE");
    auto* result = real(this, topic, qos, listener, mask);
#endif
    created_writer.store(result);
    if (fault_mode.load() == 26) throw 26;
    return result;
}

#if FASTRTPS_VERSION_MINOR >= 14 || DMW_USE_CONTROLLED_NATIVE_PROFILE
DataReader* Subscriber::create_datareader(
    TopicDescription* topic, const DataReaderQos& qos, DataReaderListener* listener,
    const StatusMask& mask, std::shared_ptr<eprosima::fastrtps::rtps::IPayloadPool> pool) {
    using Function =
        DataReader* (*)(Subscriber*, TopicDescription*, const DataReaderQos&, DataReaderListener*, const StatusMask&, std::shared_ptr<eprosima::fastrtps::rtps::IPayloadPool>);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds10Subscriber17create_datareaderEPNS1_16TopicDescriptionERKNS1_"
        "13DataReaderQosEPNS1_18DataReaderListenerERKNS1_10StatusMaskE"
        "St10shared_ptrINS_8fastrtps4rtps12IPayloadPoolEE");
    auto* result = real(this, topic, qos, listener, mask, std::move(pool));
#else
DataReader* Subscriber::create_datareader(
    TopicDescription* topic, const DataReaderQos& qos, DataReaderListener* listener,
    const StatusMask& mask) {
    using Function =
        DataReader* (*)(Subscriber*, TopicDescription*, const DataReaderQos&, DataReaderListener*, const StatusMask&);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds10Subscriber17create_datareaderEPNS1_16TopicDescriptionERKNS1_"
        "13DataReaderQosEPNS1_18DataReaderListenerERKNS1_10StatusMaskE");
    auto* result = real(this, topic, qos, listener, mask);
#endif
    created_reader.store(result);
    if (fault_mode.load() == 27) throw 27;
    return result;
}

Subscriber* DomainParticipant::create_subscriber(
    const SubscriberQos& qos, SubscriberListener* listener, const StatusMask& mask) {
    if (fault_mode.load() >= 19 && fault_mode.load() <= 24) return nullptr;
    using Function =
        Subscriber* (*)(DomainParticipant*, const SubscriberQos&, SubscriberListener*, const StatusMask&);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds17DomainParticipant17create_subscriberERKNS1_13SubscriberQosEPNS1_"
        "18SubscriberListenerERKNS1_10StatusMaskE");
    return real(this, qos, listener, mask);
}

ReturnCode_t DomainParticipant::delete_contained_entities() {
    contained_calls.fetch_add(1, std::memory_order_relaxed);
    const auto armed = fault_mode.load();
    const auto mode = armed >= 19 && armed <= 24 ? armed - 18 : armed;
    if (mode == 1) return ReturnCode_t::RETCODE_ERROR;
    if (mode == 5) throw 1;
    using Function = ReturnCode_t (*)(DomainParticipant*);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds17DomainParticipant25delete_contained_entitiesEv");
    return real(this);
}

ReturnCode_t DomainParticipantFactory::delete_participant(DomainParticipant* participant) {
    participant_calls.fetch_add(1, std::memory_order_relaxed);
    const auto armed = fault_mode.load();
    const auto mode = armed >= 19 && armed <= 24 ? armed - 18 : armed;
    if (mode == 3) return ReturnCode_t::RETCODE_ERROR;
    if (mode == 6) throw 1;
    using Function = ReturnCode_t (*)(DomainParticipantFactory*, DomainParticipant*);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds24DomainParticipantFactory18delete_participantEPNS1_"
        "17DomainParticipantE");
    return real(this, participant);
}

ReturnCode_t DomainParticipant::set_listener(DomainParticipantListener* listener) {
    if (listener == nullptr) {
        detach_calls.fetch_add(1, std::memory_order_relaxed);
        const auto armed = fault_mode.load();
        const auto mode = armed >= 19 && armed <= 24 ? armed - 18 : armed;
        if (mode == 2) return ReturnCode_t::RETCODE_ERROR;
        if (mode == 4) throw 1;
    }
    using Function = ReturnCode_t (*)(DomainParticipant*, DomainParticipantListener*);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds17DomainParticipant12set_listenerEPNS1_"
        "25DomainParticipantListenerE");
    return real(this, listener);
}

ReturnCode_t Publisher::delete_datawriter(const DataWriter* writer) {
    const auto mode = fault_mode.load();
    if ((mode == 7 || mode == 13)) {
        child_fault_calls.fetch_add(1, std::memory_order_relaxed);
        if (mode == 13) throw 1;
        return ReturnCode_t::RETCODE_ERROR;
    }
    using Function = ReturnCode_t (*)(Publisher*, const DataWriter*);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds9Publisher17delete_datawriterEPKNS1_10DataWriterE");
    return real(this, writer);
}

ReturnCode_t Subscriber::delete_datareader(const DataReader* reader) {
    const auto mode = fault_mode.load();
    if ((mode == 8 || mode == 14)) {
        child_fault_calls.fetch_add(1, std::memory_order_relaxed);
        if (mode == 14) throw 1;
        return ReturnCode_t::RETCODE_ERROR;
    }
    using Function = ReturnCode_t (*)(Subscriber*, const DataReader*);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds10Subscriber17delete_datareaderEPKNS1_10DataReaderE");
    return real(this, reader);
}

ReturnCode_t DataWriter::set_listener(DataWriterListener* listener) {
    const auto mode = fault_mode.load();
    if ((mode == 9 || mode == 15) && listener == nullptr) {
        child_fault_calls.fetch_add(1, std::memory_order_relaxed);
        if (mode == 15) throw 1;
        return ReturnCode_t::RETCODE_ERROR;
    }
    using Function = ReturnCode_t (*)(DataWriter*, DataWriterListener*);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds10DataWriter12set_listenerEPNS1_18DataWriterListenerE");
    return real(this, listener);
}

ReturnCode_t DataReader::set_listener(DataReaderListener* listener) {
    const auto mode = fault_mode.load();
    if ((mode == 10 || mode == 16) && listener == nullptr) {
        child_fault_calls.fetch_add(1, std::memory_order_relaxed);
        if (mode == 16) throw 1;
        return ReturnCode_t::RETCODE_ERROR;
    }
    using Function = ReturnCode_t (*)(DataReader*, DataReaderListener*);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds10DataReader12set_listenerEPNS1_18DataReaderListenerE");
    return real(this, listener);
}

ReturnCode_t DomainParticipant::delete_topic(const Topic* topic) {
    const auto mode = fault_mode.load();
    if ((mode == 11 || mode == 17)) {
        child_fault_calls.fetch_add(1, std::memory_order_relaxed);
        if (mode == 17) throw 1;
        return ReturnCode_t::RETCODE_ERROR;
    }
    using Function = ReturnCode_t (*)(DomainParticipant*, const Topic*);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds17DomainParticipant12delete_topicEPKNS1_5TopicE");
    return real(this, topic);
}

ReturnCode_t DomainParticipant::unregister_type(const std::string& name) {
    const auto mode = fault_mode.load();
    if ((mode == 12 || mode == 18)) {
        child_fault_calls.fetch_add(1, std::memory_order_relaxed);
        if (mode == 18) throw 1;
        return ReturnCode_t::RETCODE_ERROR;
    }
    using Function = ReturnCode_t (*)(DomainParticipant*, const std::string&);
    static auto real = original<Function>(
        "_ZN8eprosima7fastdds3dds17DomainParticipant15unregister_typeERKNSt7__cxx1112basic_"
        "stringIcSt11char_traitsIcESaIcEEE");
    return real(this, name);
}

}  // namespace eprosima::fastdds::dds

extern "C" unsigned dmw_test_contained_calls() noexcept { return contained_calls.load(); }
extern "C" unsigned dmw_test_participant_calls() noexcept { return participant_calls.load(); }
extern "C" unsigned dmw_test_detach_calls() noexcept { return detach_calls.load(); }
extern "C" unsigned dmw_test_child_fault_calls() noexcept { return child_fault_calls.load(); }
extern "C" void dmw_test_fault_mode(unsigned mode) noexcept {
    contained_calls.store(0);
    participant_calls.store(0);
    detach_calls.store(0);
    child_fault_calls.store(0);
    created_participant.store(nullptr);
    created_writer.store(nullptr);
    created_reader.store(nullptr);
    fault_mode.store(mode);
}

// Inspect the actual native bindings after the failed factory stack has
// unwound. These are test-only callback probes, not network-concurrency proof.
extern "C" unsigned dmw_test_probe_creation_listeners() {
    unsigned found = 0;
    if (auto* participant = created_participant.load()) {
        if (auto* listener = participant->get_listener()) {
            const_cast<eprosima::fastdds::dds::DomainParticipantListener*>(listener)
                ->on_data_available(nullptr);
            found |= 4;
        }
    }
    if (auto* writer = created_writer.load()) {
        if (auto* listener = writer->get_listener()) {
            eprosima::fastdds::dds::PublicationMatchedStatus status;
            const_cast<eprosima::fastdds::dds::DataWriterListener*>(listener)
                ->on_publication_matched(writer, status);
            found |= 1;
        }
    }
    if (auto* reader = created_reader.load()) {
        if (auto* listener = reader->get_listener()) {
            const_cast<eprosima::fastdds::dds::DataReaderListener*>(listener)->on_data_available(
                reader);
            found |= 2;
        }
    }
    return found;
}
