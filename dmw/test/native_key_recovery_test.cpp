#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/domain/qos/DomainParticipantQos.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/DataReaderListener.hpp>
#include <fastdds/dds/subscriber/SampleInfo.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/subscriber/qos/DataReaderQos.hpp>
#include <fastdds/dds/topic/Topic.hpp>
#include <fastdds/rtps/RTPSDomain.h>
#include <fastdds/rtps/attributes/HistoryAttributes.h>
#include <fastdds/rtps/attributes/RTPSParticipantAttributes.h>
#include <fastdds/rtps/attributes/WriterAttributes.h>
#include <fastdds/rtps/common/InstanceHandle.h>
#include <fastdds/rtps/history/WriterHistory.h>
#include <fastdds/rtps/participant/RTPSParticipant.h>
#include <fastdds/rtps/transport/ChainingTransport.h>
#include <fastdds/rtps/transport/ChainingTransportDescriptor.h>
#include <fastdds/rtps/transport/UDPv4TransportDescriptor.h>
#include <fastdds/rtps/writer/RTPSWriter.h>
#include <fastdds/rtps/writer/WriterListener.h>
#include <fastrtps/attributes/LibrarySettingsAttributes.h>
#include <fastrtps/attributes/TopicAttributes.h>
#include <fastrtps/qos/WriterQos.h>
#include <fastrtps/xmlparser/XMLProfileManager.h>

#include "dmw/fastdds/message_type.hpp"
#include "impl/native_profile.hpp"
#include "impl/native_sample.hpp"

namespace {

constexpr std::uint32_t kModeValid = 0;
constexpr std::uint32_t kModePermanentDeserializeFail = 1;
constexpr std::uint32_t kModeTemporaryAllocFailOnce = 2;
constexpr std::uint32_t kModePermanentGetKeyFail = 3;

// Chaining UDPv4 transport on the peer writer that omits optional inline
// PID_KEY_HASH from ALIVE user DATA/DATA_FRAG submessages (RTPS v2.3 §9.4.5.3),
// emulating a standard non-FastDDS RTPS peer without any test hooks in libfastrtps.
class StripKeyHashTransport final : public eprosima::fastdds::rtps::ChainingTransport {
public:
    explicit StripKeyHashTransport(const eprosima::fastdds::rtps::ChainingTransportDescriptor& desc)
    : ChainingTransport(desc) {}

    eprosima::fastdds::rtps::TransportDescriptorInterface* get_configuration() override {
        return low_level_transport_->get_configuration();
    }

    bool send(
        eprosima::fastrtps::rtps::SenderResource* low_sender_resource,
        const eprosima::fastrtps::rtps::octet* send_buffer, std::uint32_t send_buffer_size,
        eprosima::fastrtps::rtps::LocatorsIterator* destination_locators_begin,
        eprosima::fastrtps::rtps::LocatorsIterator* destination_locators_end,
        const std::chrono::steady_clock::time_point& timeout) override {
        if (send_buffer_size < 20 || std::memcmp(send_buffer, "RTPS", 4) != 0) {
            return low_sender_resource->send(
                send_buffer, send_buffer_size, destination_locators_begin,
                destination_locators_end, timeout);
        }

        std::vector<eprosima::fastrtps::rtps::octet> out;
        out.reserve(send_buffer_size);
        out.insert(out.end(), send_buffer, send_buffer + 20);
        bool modified = false;

        std::uint32_t pos = 20;
        while (pos + 4 <= send_buffer_size) {
            const std::uint8_t sub_id = send_buffer[pos];
            const std::uint8_t flags = send_buffer[pos + 1];
            const bool little_endian = (flags & 0x01U) != 0;
            const std::uint16_t raw_len = little_endian
                ? static_cast<std::uint16_t>(send_buffer[pos + 2] | (send_buffer[pos + 3] << 8U))
                : static_cast<std::uint16_t>((send_buffer[pos + 2] << 8U) | send_buffer[pos + 3]);
            const std::uint32_t body_start = pos + 4;
            const std::uint32_t body_len =
                (raw_len == 0) ? (send_buffer_size - body_start) : raw_len;
            if (body_start + body_len > send_buffer_size) {
                return low_sender_resource->send(
                    send_buffer, send_buffer_size, destination_locators_begin,
                    destination_locators_end, timeout);
            }

            bool stripped = false;
            if ((sub_id == 0x15U || sub_id == 0x16U) && (flags & 0x02U) != 0 && body_len >= 12) {
                // Only strip user writer submessages (entityKind high bits 0x00, not builtin 0xC0).
                const std::uint8_t writer_kind = send_buffer[body_start + 11];
                if ((writer_kind & 0xC0U) == 0x00U) {
                    const std::uint16_t octets_to_iqos = little_endian
                        ? static_cast<std::uint16_t>(
                              send_buffer[body_start + 2] | (send_buffer[body_start + 3] << 8U))
                        : static_cast<std::uint16_t>(
                              (send_buffer[body_start + 2] << 8U) | send_buffer[body_start + 3]);
                    const std::uint32_t iqos_rel = 4U + octets_to_iqos;
                    if (iqos_rel + 24U <= body_len) {
                        const auto* q = send_buffer + body_start + iqos_rel;
                        const std::uint16_t pid1 = little_endian
                            ? static_cast<std::uint16_t>(q[0] | (q[1] << 8U))
                            : static_cast<std::uint16_t>((q[0] << 8U) | q[1]);
                        const std::uint16_t len1 = little_endian
                            ? static_cast<std::uint16_t>(q[2] | (q[3] << 8U))
                            : static_cast<std::uint16_t>((q[2] << 8U) | q[3]);
                        const std::uint16_t pid2 = little_endian
                            ? static_cast<std::uint16_t>(q[20] | (q[21] << 8U))
                            : static_cast<std::uint16_t>((q[20] << 8U) | q[21]);
                        if (pid1 == 0x0070U && len1 == 16U && pid2 == 0x0001U) {
                            const std::uint8_t new_flags = static_cast<std::uint8_t>(flags & ~0x02U);
                            const std::uint16_t new_raw_len =
                                (raw_len == 0) ? 0U : static_cast<std::uint16_t>(raw_len - 24U);
                            out.push_back(sub_id);
                            out.push_back(new_flags);
                            if (little_endian) {
                                out.push_back(static_cast<std::uint8_t>(new_raw_len & 0xFFU));
                                out.push_back(static_cast<std::uint8_t>((new_raw_len >> 8U) & 0xFFU));
                            } else {
                                out.push_back(static_cast<std::uint8_t>((new_raw_len >> 8U) & 0xFFU));
                                out.push_back(static_cast<std::uint8_t>(new_raw_len & 0xFFU));
                            }
                            out.insert(
                                out.end(), send_buffer + body_start,
                                send_buffer + body_start + iqos_rel);
                            out.insert(
                                out.end(), send_buffer + body_start + iqos_rel + 24U,
                                send_buffer + body_start + body_len);
                            stripped = true;
                            modified = true;
                        }
                    }
                }
            }

            if (!stripped) {
                out.insert(out.end(), send_buffer + pos, send_buffer + body_start + body_len);
            }
            pos = body_start + body_len;
        }

        if (modified) {
            return low_sender_resource->send(
                out.data(), static_cast<std::uint32_t>(out.size()), destination_locators_begin,
                destination_locators_end, timeout);
        }
        return low_sender_resource->send(
            send_buffer, send_buffer_size, destination_locators_begin, destination_locators_end,
            timeout);
    }

    void receive(
        eprosima::fastdds::rtps::TransportReceiverInterface* next_receiver,
        const eprosima::fastrtps::rtps::octet* receive_buffer, std::uint32_t receive_buffer_size,
        const eprosima::fastrtps::rtps::Locator_t& local_locator,
        const eprosima::fastrtps::rtps::Locator_t& remote_locator) override {
        next_receiver->OnDataReceived(
            receive_buffer, receive_buffer_size, local_locator, remote_locator);
    }
};

struct StripKeyHashTransportDescriptor final
    : public eprosima::fastdds::rtps::ChainingTransportDescriptor {
    explicit StripKeyHashTransportDescriptor(
        std::shared_ptr<eprosima::fastdds::rtps::TransportDescriptorInterface> low_level)
    : ChainingTransportDescriptor(std::move(low_level)) {}

    eprosima::fastdds::rtps::TransportInterface* create_transport() const override {
        return new StripKeyHashTransport(*this);
    }
};

struct KeyedBlobSample {
    std::uint32_t key_id{0};
    std::uint32_t seq{0};
    std::uint32_t mode{kModeValid};
    std::vector<std::uint8_t> data;
};

struct CodecTelemetry {
    std::atomic<int> temp_fail_budget{0};
    std::atomic<int> perm_deserialize_failures{0};
    std::atomic<int> perm_getkey_failures{0};
    std::atomic<int> temp_alloc_failures{0};
};

// Pure TopicDataType codec with zero test-wire hooks or LabKeyFailureClassifier.
// Failure classification flows solely through NativeTypeSupport ->
// report_native_key_failure(permanent).
class KeyedBlobCodec final : public eprosima::fastdds::dds::TopicDataType {
public:
    explicit KeyedBlobCodec(std::shared_ptr<CodecTelemetry> telemetry)
    : telemetry_(std::move(telemetry)) {
        setName("DclNativeKeyRecoveryBlob");
        m_typeSize = 131072;
        m_isGetKeyDefined = true;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
    }

    bool serialize(void* source, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        const auto* s = static_cast<const KeyedBlobSample*>(source);
        const std::uint32_t data_len = static_cast<std::uint32_t>(s->data.size());
        const std::uint32_t total = 4U + 16U + data_len;
        if (payload->max_size < total) return false;
        const unsigned char cdr_header[4]{0, 1, 0, 0};
        std::memcpy(payload->data, cdr_header, 4);
        std::memcpy(payload->data + 4, &s->key_id, 4);
        std::memcpy(payload->data + 8, &s->seq, 4);
        std::memcpy(payload->data + 12, &s->mode, 4);
        std::memcpy(payload->data + 16, &data_len, 4);
        if (data_len > 0) {
            std::memcpy(payload->data + 20, s->data.data(), data_len);
        }
        payload->length = total;
        return true;
    }

    bool deserialize(
        eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* target) override {
        if (!payload || payload->length < 20) return false;
        std::uint32_t key_id = 0;
        std::uint32_t seq = 0;
        std::uint32_t mode = 0;
        std::uint32_t data_len = 0;
        std::memcpy(&key_id, payload->data + 4, 4);
        std::memcpy(&seq, payload->data + 8, 4);
        std::memcpy(&mode, payload->data + 12, 4);
        std::memcpy(&data_len, payload->data + 16, 4);
        if (payload->length != 20U + data_len) return false;

        if (mode == kModePermanentDeserializeFail) {
            if (telemetry_) {
                telemetry_->perm_deserialize_failures.fetch_add(1, std::memory_order_acq_rel);
            }
            return false;
        }
        if (mode == kModeTemporaryAllocFailOnce && telemetry_) {
            int budget = telemetry_->temp_fail_budget.load(std::memory_order_acquire);
            while (budget > 0) {
                if (telemetry_->temp_fail_budget.compare_exchange_weak(
                        budget, budget - 1, std::memory_order_acq_rel)) {
                    telemetry_->temp_alloc_failures.fetch_add(1, std::memory_order_acq_rel);
                    throw std::bad_alloc();
                }
            }
        }

        auto* out = static_cast<KeyedBlobSample*>(target);
        out->key_id = key_id;
        out->seq = seq;
        out->mode = mode;
        out->data.resize(data_len);
        if (data_len > 0) {
            std::memcpy(out->data.data(), payload->data + 20, data_len);
        }
        return true;
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        return [data]() -> std::uint32_t {
            const auto* s = static_cast<const KeyedBlobSample*>(data);
            return 20U + static_cast<std::uint32_t>(s->data.size());
        };
    }

    void* createData() override { return new KeyedBlobSample(); }
    void deleteData(void* data) override { delete static_cast<KeyedBlobSample*>(data); }

    bool getKey(
        void* data, eprosima::fastrtps::rtps::InstanceHandle_t* handle,
        bool /*force_md5*/) override {
        if (!data || !handle) return false;
        const auto* s = static_cast<const KeyedBlobSample*>(data);
        if (s->mode == kModePermanentGetKeyFail) {
            if (telemetry_) {
                telemetry_->perm_getkey_failures.fetch_add(1, std::memory_order_acq_rel);
            }
            return false;
        }
        *handle = eprosima::fastrtps::rtps::InstanceHandle_t{};
        std::memcpy(handle->value, &s->key_id, sizeof(s->key_id));
        return true;
    }

    bool is_bounded() const override { return false; }

private:
    std::shared_ptr<CodecTelemetry> telemetry_;
};

class MatchReaderListener final : public eprosima::fastdds::dds::DataReaderListener {
public:
    void on_subscription_matched(
        eprosima::fastdds::dds::DataReader*,
        const eprosima::fastdds::dds::SubscriptionMatchedStatus& info) override {
        matched.store(info.current_count, std::memory_order_release);
    }
    std::atomic<int> matched{0};
};

class MatchWriterListener final : public eprosima::fastrtps::rtps::WriterListener {
public:
    void onWriterMatched(
        eprosima::fastrtps::rtps::RTPSWriter*,
        eprosima::fastrtps::rtps::MatchingInfo& info) override {
        if (info.status == eprosima::fastrtps::rtps::MATCHED_MATCHING) {
            matched.fetch_add(1, std::memory_order_acq_rel);
        } else {
            matched.fetch_sub(1, std::memory_order_acq_rel);
        }
    }
    std::atomic<int> matched{0};
};

void send_keyless_wire_sample(
    eprosima::fastrtps::rtps::RTPSWriter* writer, eprosima::fastrtps::rtps::WriterHistory* history,
    std::uint32_t key_id, std::uint32_t seq, std::uint32_t mode, std::size_t blob_bytes) {
    const std::uint32_t data_len = static_cast<std::uint32_t>(blob_bytes);
    const std::uint32_t total = 20U + data_len;
    auto* change = writer->new_change(
        [total]() { return total; }, eprosima::fastrtps::rtps::ALIVE,
        eprosima::fastrtps::rtps::c_InstanceHandle_Unknown);
    assert(change != nullptr);
    assert(change->serializedPayload.max_size >= total);
    const unsigned char cdr_header[4]{0, 1, 0, 0};
    std::memcpy(change->serializedPayload.data, cdr_header, 4);
    std::memcpy(change->serializedPayload.data + 4, &key_id, 4);
    std::memcpy(change->serializedPayload.data + 8, &seq, 4);
    std::memcpy(change->serializedPayload.data + 12, &mode, 4);
    std::memcpy(change->serializedPayload.data + 16, &data_len, 4);
    if (data_len > 0) {
        std::memset(
            change->serializedPayload.data + 20, static_cast<int>((seq & 0xFFU) ^ 0x5AU),
            data_len);
    }
    change->serializedPayload.length = total;
    assert(history->add_change(change));
}

bool wait_take_sample(
    eprosima::fastdds::dds::DataReader* reader, const dmw::MessageType& reader_msg_type,
    KeyedBlobSample& out, eprosima::fastdds::dds::SampleInfo& info,
    std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        dmw::impl::NativeSample native_out(
            reader_msg_type, dmw::impl::NativeSample::Kind::TypedOutput, &out);
        if (reader->take_next_sample(&native_out, &info) == ReturnCode_t::RETCODE_OK &&
            info.valid_data) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

void run_matrix_case(
    const std::string& label, std::uint32_t domain_id,
    eprosima::fastdds::dds::HistoryQosPolicyKind history_kind, std::size_t blob_bytes) {
    auto telemetry = std::make_shared<CodecTelemetry>();

    auto reader_msg_type = dmw::fastdds::MessageTypeAdapter::create(
        eprosima::fastdds::dds::TypeSupport(new KeyedBlobCodec(telemetry)),
        typeid(KeyedBlobCodec),
        &dmw::fastdds::detail::transactional_receive_commit<KeyedBlobSample>);
    assert(reader_msg_type);

    auto reader_ts = dmw::impl::make_native_type_support(reader_msg_type.value(), 256 * 1024);

    // DDS DataReader participant (under test).
    auto* dpf = eprosima::fastdds::dds::DomainParticipantFactory::get_instance();
    eprosima::fastdds::dds::DomainParticipantQos pqos;
    auto* sub_part = dpf->create_participant(domain_id, pqos);
    assert(sub_part != nullptr);
    assert(reader_ts.register_type(sub_part) == ReturnCode_t::RETCODE_OK);

    const std::string topic_name = "rt/dcl_key_recovery_" + label;
    auto* sub_topic = sub_part->create_topic(
        topic_name, reader_ts.get_type_name(), eprosima::fastdds::dds::TOPIC_QOS_DEFAULT);
    assert(sub_topic != nullptr);
    auto* subscriber = sub_part->create_subscriber(eprosima::fastdds::dds::SUBSCRIBER_QOS_DEFAULT);
    assert(subscriber != nullptr);

    eprosima::fastdds::dds::DataReaderQos rqos = eprosima::fastdds::dds::DATAREADER_QOS_DEFAULT;
    rqos.reliability().kind = eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS;
    rqos.durability().kind = eprosima::fastdds::dds::TRANSIENT_LOCAL_DURABILITY_QOS;
    rqos.history().kind = history_kind;
    if (history_kind == eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS) {
        rqos.history().depth = 8;
    }
    rqos.resource_limits().max_samples = 256;
    rqos.resource_limits().max_instances = 16;
    rqos.resource_limits().max_samples_per_instance = 16;
    rqos.reliable_reader_qos().times.heartbeatResponseDelay = {0, 10 * 1000 * 1000};

    MatchReaderListener rlistener;
    auto* reader = subscriber->create_datareader(sub_topic, rqos, &rlistener);
    assert(reader != nullptr);

    // Standards-compliant RTPS Reliable WITH_KEY writer over UDPv4 whose
    // chaining transport omits optional inline PID_KEY_HASH on ALIVE DATA/DATA_FRAG.
    eprosima::fastrtps::rtps::RTPSParticipantAttributes pattr;
    pattr.useBuiltinTransports = false;
    auto udp_desc = std::make_shared<eprosima::fastdds::rtps::UDPv4TransportDescriptor>();
    auto chain_desc = std::make_shared<StripKeyHashTransportDescriptor>(udp_desc);
    pattr.userTransports.push_back(chain_desc);

    auto* rtps_part = eprosima::fastrtps::rtps::RTPSDomain::createParticipant(domain_id, pattr);
    assert(rtps_part != nullptr);

    eprosima::fastrtps::rtps::HistoryAttributes hattr;
    hattr.payloadMaxSize = 131072;
    hattr.initialReservedCaches = 16;
    hattr.maximumReservedCaches = 64;
    auto* wh = new eprosima::fastrtps::rtps::WriterHistory(hattr);

    eprosima::fastrtps::rtps::WriterAttributes wattr;
    wattr.endpoint.endpointKind = eprosima::fastrtps::rtps::WRITER;
    wattr.endpoint.topicKind = eprosima::fastrtps::rtps::WITH_KEY;
    wattr.endpoint.reliabilityKind = eprosima::fastrtps::rtps::RELIABLE;
    wattr.endpoint.durabilityKind = eprosima::fastrtps::rtps::TRANSIENT_LOCAL;
    wattr.mode = eprosima::fastrtps::rtps::ASYNCHRONOUS_WRITER;
    wattr.times.heartbeatPeriod = {0, 50 * 1000 * 1000};
    wattr.times.nackResponseDelay = {0, 10 * 1000 * 1000};
    wattr.times.nackSupressionDuration = {0, 10 * 1000 * 1000};

    MatchWriterListener wlistener;
    auto* rtps_writer =
        eprosima::fastrtps::rtps::RTPSDomain::createRTPSWriter(rtps_part, wattr, wh, &wlistener);
    assert(rtps_writer != nullptr);

    eprosima::fastrtps::TopicAttributes tattr;
    tattr.topicKind = eprosima::fastrtps::rtps::WITH_KEY;
    tattr.topicDataType = reader_ts.get_type_name();
    tattr.topicName = topic_name;

    eprosima::fastrtps::WriterQos wqos;
    wqos.m_reliability.kind = eprosima::fastrtps::RELIABLE_RELIABILITY_QOS;
    wqos.m_durability.kind = eprosima::fastrtps::TRANSIENT_LOCAL_DURABILITY_QOS;
    assert(rtps_part->registerWriter(rtps_writer, tattr, wqos));

    // Wait for Reliable endpoint matching.
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        bool matched = false;
        while (std::chrono::steady_clock::now() < deadline) {
            if (wlistener.matched.load(std::memory_order_acquire) >= 1 &&
                rlistener.matched.load(std::memory_order_acquire) >= 1) {
                matched = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        assert(matched);
    }

    KeyedBlobSample rx;
    eprosima::fastdds::dds::SampleInfo info;

    // Step A: Valid keyed sample #1 (key computed from payload on reader).
    send_keyless_wire_sample(rtps_writer, wh, 101, 1, kModeValid, blob_bytes);
    assert(wait_take_sample(
        reader, reader_msg_type.value(), rx, info, std::chrono::milliseconds(5000)));
    assert(rx.key_id == 101 && rx.seq == 1 && rx.data.size() == blob_bytes);
    assert(info.instance_handle.isDefined());

    // Step B: Permanent deserialize failure -> rejected & marked irrelevant.
    send_keyless_wire_sample(rtps_writer, wh, 102, 2, kModePermanentDeserializeFail, blob_bytes);

    // Step C: Valid keyed sample #2 MUST deliver without Reliable RTPS stall!
    send_keyless_wire_sample(rtps_writer, wh, 103, 3, kModeValid, blob_bytes);
    assert(wait_take_sample(
        reader, reader_msg_type.value(), rx, info, std::chrono::milliseconds(5000)));
    assert(rx.key_id == 103 && rx.seq == 3 && rx.data.size() == blob_bytes);
    assert(info.instance_handle.isDefined());
    assert(telemetry->perm_deserialize_failures.load(std::memory_order_acquire) >= 1);

    // Step D: Permanent getKey failure -> rejected & marked irrelevant (never delivered!).
    send_keyless_wire_sample(rtps_writer, wh, 104, 4, kModePermanentGetKeyFail, blob_bytes);

    // Step E: Valid keyed sample #3 MUST deliver cleanly (skipping seq 4)!
    send_keyless_wire_sample(rtps_writer, wh, 105, 5, kModeValid, blob_bytes);
    assert(wait_take_sample(
        reader, reader_msg_type.value(), rx, info, std::chrono::milliseconds(5000)));
    assert(rx.key_id == 105 && rx.seq == 5 && rx.data.size() == blob_bytes);
    assert(info.instance_handle.isDefined());
    assert(telemetry->perm_getkey_failures.load(std::memory_order_acquire) >= 1);

    // Step F: Temporary std::bad_alloc failure -> NOT marked irrelevant -> Reliable RTPS retries
    // automatically over UDPv4 and delivers the exact same sample on retry!
    telemetry->temp_fail_budget.store(1, std::memory_order_release);
    send_keyless_wire_sample(rtps_writer, wh, 106, 6, kModeTemporaryAllocFailOnce, blob_bytes);
    assert(wait_take_sample(
        reader, reader_msg_type.value(), rx, info, std::chrono::milliseconds(5000)));
    assert(telemetry->temp_fail_budget.load(std::memory_order_acquire) == 0);
    assert(telemetry->temp_alloc_failures.load(std::memory_order_acquire) == 1);
    assert(rx.key_id == 106 && rx.seq == 6 && rx.data.size() == blob_bytes);
    assert(info.instance_handle.isDefined());

    // Step G: Trailing valid keyed sample #4 + clean teardown (no WriterProxy.cpp:393 assert).
    send_keyless_wire_sample(rtps_writer, wh, 107, 7, kModeValid, blob_bytes);
    assert(wait_take_sample(
        reader, reader_msg_type.value(), rx, info, std::chrono::milliseconds(5000)));
    assert(rx.key_id == 107 && rx.seq == 7 && rx.data.size() == blob_bytes);
    assert(info.instance_handle.isDefined());

    assert(eprosima::fastrtps::rtps::RTPSDomain::removeRTPSWriter(rtps_writer));
    delete wh;
    assert(eprosima::fastrtps::rtps::RTPSDomain::removeRTPSParticipant(rtps_part));

    assert(reader->set_listener(nullptr) == ReturnCode_t::RETCODE_OK);
    assert(subscriber->delete_datareader(reader) == ReturnCode_t::RETCODE_OK);
    assert(sub_part->delete_subscriber(subscriber) == ReturnCode_t::RETCODE_OK);
    assert(sub_part->delete_topic(sub_topic) == ReturnCode_t::RETCODE_OK);
    assert(dpf->delete_participant(sub_part) == ReturnCode_t::RETCODE_OK);

    std::cout << "[PASS] native_key_recovery matrix case: " << label << "\n";
}

}  // namespace

int main() {
    assert(dmw::impl::native_profile_available());
    assert(dmw::impl::native_key_recovery_available());

    // Force genuine UDPv4 RTPS wire delivery (real DATA/DATA_FRAG/HEARTBEAT/ACKNACK
    // rather than same-process intraprocess shortcut).
    eprosima::fastrtps::LibrarySettingsAttributes lib_settings;
    lib_settings.intraprocess_delivery = eprosima::fastrtps::INTRAPROCESS_OFF;
    eprosima::fastrtps::xmlparser::XMLProfileManager::library_settings(lib_settings);

    run_matrix_case(
        "keep_last_unfrag", 172, eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS, 16);
    run_matrix_case(
        "keep_last_frag", 173, eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS, 100000);
    run_matrix_case(
        "keep_all_unfrag", 174, eprosima::fastdds::dds::KEEP_ALL_HISTORY_QOS, 16);
    run_matrix_case(
        "keep_all_frag", 175, eprosima::fastdds::dds::KEEP_ALL_HISTORY_QOS, 100000);

    std::cout << "[PASS] all 4 native_key_recovery matrix cases passed\n";
    return 0;
}
