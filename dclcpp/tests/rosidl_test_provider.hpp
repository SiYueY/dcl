#pragma once

#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include <action_msgs/msg/goal_status.hpp>
#include <action_msgs/msg/goal_status_array.hpp>
#include <action_msgs/srv/cancel_goal.hpp>
#include <builtin_interfaces/msg/time.hpp>
#include <example_interfaces/action/fibonacci.hpp>
#include <example_interfaces/srv/add_two_ints.hpp>
#include <std_msgs/msg/string.hpp>
#include <unique_identifier_msgs/msg/uuid.hpp>

#include <fastcdr/Cdr.h>
#include <fastcdr/FastBuffer.h>
#include <fastcdr/config.h>
#include <fastdds/dds/topic/TopicDataType.hpp>

#include <dclcpp/type_support.hpp>
#include <dmw/action_type.hpp>
#include <dmw/fastdds/message_type.hpp>
#include <dmw/service_type.hpp>

namespace dclcpp_test {

#if FASTCDR_VERSION_MAJOR >= 2
inline constexpr auto kRosCdrVersion = eprosima::fastcdr::DDS_CDR;
inline std::uint32_t cdr_length(const eprosima::fastcdr::Cdr& cdr) {
    return static_cast<std::uint32_t>(cdr.get_serialized_data_length());
}
#else
inline constexpr auto kRosCdrVersion = eprosima::fastcdr::Cdr::DDS_CDR;
inline std::uint32_t cdr_length(const eprosima::fastcdr::Cdr& cdr) {
    return static_cast<std::uint32_t>(cdr.getSerializedDataLength());
}
#endif

template <class T, class SerFn, class DeserFn, class SizeFn>
class GenericRosTopicDataType final : public eprosima::fastdds::dds::TopicDataType {
public:
    GenericRosTopicDataType(const char* wire_name, std::uint32_t max_size,
                            SerFn ser, DeserFn deser, SizeFn sz)
    : ser_(std::move(ser)), deser_(std::move(deser)), sz_(std::move(sz)) {
        m_typeSize = max_size;
        m_isGetKeyDefined = false;
        setName(wire_name);
    }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(payload->data), payload->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        ser_(cdr, *static_cast<const T*>(data));
        payload->length = cdr_length(cdr);
        return true;
    }

    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        eprosima::fastcdr::FastBuffer buf(
            reinterpret_cast<char*>(payload->data), static_cast<std::size_t>(payload->length));
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        deser_(cdr, *static_cast<T*>(data));
        return true;
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        const auto n = static_cast<std::uint32_t>(sz_(*static_cast<const T*>(data)));
        return [n]() { return n; };
    }

    void* createData() override { return new T(); }
    void deleteData(void* data) override { delete static_cast<T*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }

private:
    SerFn ser_;
    DeserFn deser_;
    SizeFn sz_;
};

// --- std_msgs/msg/String ---
class StringPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    StringPubSubType() {
        m_typeSize = 4096U;
        m_isGetKeyDefined = false;
        setName("std_msgs::msg::dds_::String_");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        const auto& m = *static_cast<const std_msgs::msg::String*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(payload->data), payload->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        cdr << m.data;
        payload->length = cdr_length(cdr);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        auto& m = *static_cast<std_msgs::msg::String*>(data);
        eprosima::fastcdr::FastBuffer buf(
            reinterpret_cast<char*>(payload->data), static_cast<std::size_t>(payload->length));
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        cdr >> m.data;
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        const auto& m = *static_cast<const std_msgs::msg::String*>(data);
        const auto sz = static_cast<std::uint32_t>(4U + 4U + m.data.size() + 1U);
        return [sz]() { return sz; };
    }
    void* createData() override { return new std_msgs::msg::String(); }
    void deleteData(void* data) override { delete static_cast<std_msgs::msg::String*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

// --- example_interfaces/srv/AddTwoInts ---
class AddTwoIntsReqPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    AddTwoIntsReqPubSubType() {
        m_typeSize = 64U;
        m_isGetKeyDefined = false;
        setName("example_interfaces::srv::dds_::AddTwoInts_Request_");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        const auto& m = *static_cast<const example_interfaces::srv::AddTwoInts::Request*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(payload->data), payload->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        cdr << m.a << m.b;
        payload->length = cdr_length(cdr);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        auto& m = *static_cast<example_interfaces::srv::AddTwoInts::Request*>(data);
        eprosima::fastcdr::FastBuffer buf(
            reinterpret_cast<char*>(payload->data), static_cast<std::size_t>(payload->length));
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        cdr >> m.a >> m.b;
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return []() { return 24U; };
    }
    void* createData() override { return new example_interfaces::srv::AddTwoInts::Request(); }
    void deleteData(void* d) override {
        delete static_cast<example_interfaces::srv::AddTwoInts::Request*>(d);
    }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

class AddTwoIntsRespPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    AddTwoIntsRespPubSubType() {
        m_typeSize = 64U;
        m_isGetKeyDefined = false;
        setName("example_interfaces::srv::dds_::AddTwoInts_Response_");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        const auto& m = *static_cast<const example_interfaces::srv::AddTwoInts::Response*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(payload->data), payload->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        cdr << m.sum;
        payload->length = cdr_length(cdr);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        auto& m = *static_cast<example_interfaces::srv::AddTwoInts::Response*>(data);
        eprosima::fastcdr::FastBuffer buf(
            reinterpret_cast<char*>(payload->data), static_cast<std::size_t>(payload->length));
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        cdr >> m.sum;
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override {
        return []() { return 16U; };
    }
    void* createData() override { return new example_interfaces::srv::AddTwoInts::Response(); }
    void deleteData(void* d) override {
        delete static_cast<example_interfaces::srv::AddTwoInts::Response*>(d);
    }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

// --- example_interfaces/action/Fibonacci ---
using FibAction = example_interfaces::action::Fibonacci;

inline void write_uuid(eprosima::fastcdr::Cdr& cdr, const unique_identifier_msgs::msg::UUID& u) {
    for (auto b : u.uuid) cdr << b;
}
inline void read_uuid(eprosima::fastcdr::Cdr& cdr, unique_identifier_msgs::msg::UUID& u) {
    for (auto& b : u.uuid) cdr >> b;
}
inline void write_time(eprosima::fastcdr::Cdr& cdr, const builtin_interfaces::msg::Time& t) {
    cdr << t.sec << t.nanosec;
}
inline void read_time(eprosima::fastcdr::Cdr& cdr, builtin_interfaces::msg::Time& t) {
    cdr >> t.sec >> t.nanosec;
}
inline void write_i32_vec(eprosima::fastcdr::Cdr& cdr, const std::vector<std::int32_t>& v) {
    cdr << static_cast<std::uint32_t>(v.size());
    for (auto x : v) cdr << x;
}
inline void read_i32_vec(eprosima::fastcdr::Cdr& cdr, std::vector<std::int32_t>& v) {
    std::uint32_t n = 0;
    cdr >> n;
    v.resize(n);
    for (auto& x : v) cdr >> x;
}

class FibSendGoalReqPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    using T = FibAction::Impl::SendGoalService::Request;
    FibSendGoalReqPubSubType() {
        m_typeSize = 128U;
        m_isGetKeyDefined = false;
        setName("example_interfaces::action::dds_::Fibonacci_SendGoal_Request_");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* p) override {
        const auto& m = *static_cast<const T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        write_uuid(cdr, m.goal_id);
        cdr << m.goal.order;
        p->length = cdr_length(cdr);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* p, void* data) override {
        auto& m = *static_cast<T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->length);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        read_uuid(cdr, m.goal_id);
        cdr >> m.goal.order;
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override { return []() { return 64U; }; }
    void* createData() override { return new T(); }
    void deleteData(void* d) override { delete static_cast<T*>(d); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

class FibSendGoalRespPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    using T = FibAction::Impl::SendGoalService::Response;
    FibSendGoalRespPubSubType() {
        m_typeSize = 64U;
        m_isGetKeyDefined = false;
        setName("example_interfaces::action::dds_::Fibonacci_SendGoal_Response_");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* p) override {
        const auto& m = *static_cast<const T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        cdr << m.accepted;
        write_time(cdr, m.stamp);
        p->length = cdr_length(cdr);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* p, void* data) override {
        auto& m = *static_cast<T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->length);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        cdr >> m.accepted;
        read_time(cdr, m.stamp);
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override { return []() { return 32U; }; }
    void* createData() override { return new T(); }
    void deleteData(void* d) override { delete static_cast<T*>(d); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

class CancelGoalReqPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    using T = action_msgs::srv::CancelGoal::Request;
    CancelGoalReqPubSubType() {
        m_typeSize = 64U;
        m_isGetKeyDefined = false;
        setName("action_msgs::srv::dds_::CancelGoal_Request_");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* p) override {
        const auto& m = *static_cast<const T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        write_uuid(cdr, m.goal_info.goal_id);
        write_time(cdr, m.goal_info.stamp);
        p->length = cdr_length(cdr);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* p, void* data) override {
        auto& m = *static_cast<T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->length);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        read_uuid(cdr, m.goal_info.goal_id);
        read_time(cdr, m.goal_info.stamp);
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override { return []() { return 48U; }; }
    void* createData() override { return new T(); }
    void deleteData(void* d) override { delete static_cast<T*>(d); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

class CancelGoalRespPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    using T = action_msgs::srv::CancelGoal::Response;
    CancelGoalRespPubSubType() {
        m_typeSize = 4096U;
        m_isGetKeyDefined = false;
        setName("action_msgs::srv::dds_::CancelGoal_Response_");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* p) override {
        const auto& m = *static_cast<const T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        cdr << m.return_code;
        cdr << static_cast<std::uint32_t>(m.goals_canceling.size());
        for (const auto& g : m.goals_canceling) {
            write_uuid(cdr, g.goal_id);
            write_time(cdr, g.stamp);
        }
        p->length = cdr_length(cdr);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* p, void* data) override {
        auto& m = *static_cast<T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->length);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        cdr >> m.return_code;
        std::uint32_t n = 0;
        cdr >> n;
        m.goals_canceling.resize(n);
        for (auto& g : m.goals_canceling) {
            read_uuid(cdr, g.goal_id);
            read_time(cdr, g.stamp);
        }
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        const auto& m = *static_cast<const T*>(data);
        const auto sz = static_cast<std::uint32_t>(32U + m.goals_canceling.size() * 32U);
        return [sz]() { return sz; };
    }
    void* createData() override { return new T(); }
    void deleteData(void* d) override { delete static_cast<T*>(d); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

class FibGetResultReqPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    using T = FibAction::Impl::GetResultService::Request;
    FibGetResultReqPubSubType() {
        m_typeSize = 64U;
        m_isGetKeyDefined = false;
        setName("example_interfaces::action::dds_::Fibonacci_GetResult_Request_");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* p) override {
        const auto& m = *static_cast<const T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        write_uuid(cdr, m.goal_id);
        p->length = cdr_length(cdr);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* p, void* data) override {
        auto& m = *static_cast<T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->length);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        read_uuid(cdr, m.goal_id);
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override { return []() { return 32U; }; }
    void* createData() override { return new T(); }
    void deleteData(void* d) override { delete static_cast<T*>(d); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

class FibGetResultRespPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    using T = FibAction::Impl::GetResultService::Response;
    FibGetResultRespPubSubType() {
        m_typeSize = 4096U;
        m_isGetKeyDefined = false;
        setName("example_interfaces::action::dds_::Fibonacci_GetResult_Response_");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* p) override {
        const auto& m = *static_cast<const T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        cdr << m.status;
        write_i32_vec(cdr, m.result.sequence);
        p->length = cdr_length(cdr);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* p, void* data) override {
        auto& m = *static_cast<T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->length);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        cdr >> m.status;
        read_i32_vec(cdr, m.result.sequence);
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        const auto& m = *static_cast<const T*>(data);
        const auto sz = static_cast<std::uint32_t>(32U + m.result.sequence.size() * 4U);
        return [sz]() { return sz; };
    }
    void* createData() override { return new T(); }
    void deleteData(void* d) override { delete static_cast<T*>(d); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

class FibFeedbackMsgPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    using T = FibAction::Impl::FeedbackMessage;
    FibFeedbackMsgPubSubType() {
        m_typeSize = 4096U;
        m_isGetKeyDefined = false;
        setName("example_interfaces::action::dds_::Fibonacci_FeedbackMessage_");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* p) override {
        const auto& m = *static_cast<const T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        write_uuid(cdr, m.goal_id);
        write_i32_vec(cdr, m.feedback.sequence);
        p->length = cdr_length(cdr);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* p, void* data) override {
        auto& m = *static_cast<T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->length);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        read_uuid(cdr, m.goal_id);
        read_i32_vec(cdr, m.feedback.sequence);
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        const auto& m = *static_cast<const T*>(data);
        const auto sz = static_cast<std::uint32_t>(32U + m.feedback.sequence.size() * 4U);
        return [sz]() { return sz; };
    }
    void* createData() override { return new T(); }
    void deleteData(void* d) override { delete static_cast<T*>(d); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

class GoalStatusArrayPubSubType final : public eprosima::fastdds::dds::TopicDataType {
public:
    using T = action_msgs::msg::GoalStatusArray;
    GoalStatusArrayPubSubType() {
        m_typeSize = 4096U;
        m_isGetKeyDefined = false;
        setName("action_msgs::msg::dds_::GoalStatusArray_");
    }
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* p) override {
        const auto& m = *static_cast<const T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->max_size);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        cdr << static_cast<std::uint32_t>(m.status_list.size());
        for (const auto& s : m.status_list) {
            write_uuid(cdr, s.goal_info.goal_id);
            write_time(cdr, s.goal_info.stamp);
            cdr << s.status;
        }
        p->length = cdr_length(cdr);
        return true;
    }
    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* p, void* data) override {
        auto& m = *static_cast<T*>(data);
        eprosima::fastcdr::FastBuffer buf(reinterpret_cast<char*>(p->data), p->length);
        eprosima::fastcdr::Cdr cdr(buf, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        std::uint32_t n = 0;
        cdr >> n;
        m.status_list.resize(n);
        for (auto& s : m.status_list) {
            read_uuid(cdr, s.goal_info.goal_id);
            read_time(cdr, s.goal_info.stamp);
            cdr >> s.status;
        }
        return true;
    }
    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        const auto& m = *static_cast<const T*>(data);
        const auto sz = static_cast<std::uint32_t>(32U + m.status_list.size() * 32U);
        return [sz]() { return sz; };
    }
    void* createData() override { return new T(); }
    void deleteData(void* d) override { delete static_cast<T*>(d); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

inline builtin_interfaces::msg::Time ns_to_ros_time(std::int64_t ns) {
    builtin_interfaces::msg::Time t{};
    t.sec = static_cast<std::int32_t>(ns / 1000000000LL);
    t.nanosec = static_cast<std::uint32_t>(ns % 1000000000LL);
    return t;
}

}  // namespace dclcpp_test

namespace dclcpp {

template <>
struct MessageTypeSupport<std_msgs::msg::String> {
    static Result<dmw::MessageType> type() {
        return dmw::fastdds::create_message_type<
            dclcpp_test::StringPubSubType, std_msgs::msg::String>(
            "sha256:std_msgs_msg_String_v1");
    }
    static Result<std::size_t> measure(const std_msgs::msg::String& m) {
        return Result<std::size_t>::success(8U + m.data.size() + 1U);
    }
};

template <>
struct MessageTypeSupport<example_interfaces::srv::AddTwoInts::Request> {
    static Result<dmw::MessageType> type() {
        return dmw::fastdds::create_message_type<
            dclcpp_test::AddTwoIntsReqPubSubType,
            example_interfaces::srv::AddTwoInts::Request>();
    }
    static Result<std::size_t> measure(const example_interfaces::srv::AddTwoInts::Request&) {
        return Result<std::size_t>::success(24U);
    }
};

template <>
struct MessageTypeSupport<example_interfaces::srv::AddTwoInts::Response> {
    static Result<dmw::MessageType> type() {
        return dmw::fastdds::create_message_type<
            dclcpp_test::AddTwoIntsRespPubSubType,
            example_interfaces::srv::AddTwoInts::Response>();
    }
    static Result<std::size_t> measure(const example_interfaces::srv::AddTwoInts::Response&) {
        return Result<std::size_t>::success(16U);
    }
};

template <>
struct ServiceTypeSupport<example_interfaces::srv::AddTwoInts> {
    static Result<dmw::ServiceType> type() {
        auto req = MessageTypeSupport<example_interfaces::srv::AddTwoInts::Request>::type();
        if (!req) return Result<dmw::ServiceType>::failure(std::move(req.error()));
        auto resp = MessageTypeSupport<example_interfaces::srv::AddTwoInts::Response>::type();
        if (!resp) return Result<dmw::ServiceType>::failure(std::move(resp.error()));
        return Result<dmw::ServiceType>::success(
            dmw::ServiceType(std::move(req.value()), std::move(resp.value())));
    }
};

template <>
struct MessageTypeSupport<example_interfaces::action::Fibonacci::Goal> {
    static Result<dmw::MessageType> type() {
        return Result<dmw::MessageType>::failure(
            dmw::Error{dmw::ErrorCode::Unsupported, "Fibonacci::Goal standalone MessageType not used in test"});
    }
    static Result<std::size_t> measure(const example_interfaces::action::Fibonacci::Goal& msg) {
        return Result<std::size_t>::success(sizeof(msg));
    }
};

template <>
struct MessageTypeSupport<example_interfaces::action::Fibonacci::Result> {
    static Result<dmw::MessageType> type() {
        return Result<dmw::MessageType>::failure(
            dmw::Error{dmw::ErrorCode::Unsupported, "Fibonacci::Result standalone MessageType not used in test"});
    }
    static Result<std::size_t> measure(const example_interfaces::action::Fibonacci::Result& msg) {
        return Result<std::size_t>::success(
            sizeof(msg) + msg.sequence.size() * sizeof(std::int32_t));
    }
};

template <>
struct MessageTypeSupport<example_interfaces::action::Fibonacci::Feedback> {
    static Result<dmw::MessageType> type() {
        return Result<dmw::MessageType>::failure(
            dmw::Error{dmw::ErrorCode::Unsupported, "Fibonacci::Feedback standalone MessageType not used in test"});
    }
    static Result<std::size_t> measure(const example_interfaces::action::Fibonacci::Feedback& msg) {
        return Result<std::size_t>::success(
            sizeof(msg) + msg.sequence.size() * sizeof(std::int32_t));
    }
};

template <>
struct ActionTypeSupport<example_interfaces::action::Fibonacci> {
    using Action = example_interfaces::action::Fibonacci;
    using SendGoalRequest = Action::Impl::SendGoalService::Request;
    using SendGoalResponse = Action::Impl::SendGoalService::Response;
    using CancelGoalRequest = action_msgs::srv::CancelGoal::Request;
    using CancelGoalResponse = action_msgs::srv::CancelGoal::Response;
    using GetResultRequest = Action::Impl::GetResultService::Request;
    using GetResultResponse = Action::Impl::GetResultService::Response;
    using FeedbackMessage = Action::Impl::FeedbackMessage;
    using StatusMessage = action_msgs::msg::GoalStatusArray;

    static Result<dmw::ActionType> type() {
        auto sgr = dmw::fastdds::create_message_type<dclcpp_test::FibSendGoalReqPubSubType, SendGoalRequest>();
        auto sgp = dmw::fastdds::create_message_type<dclcpp_test::FibSendGoalRespPubSubType, SendGoalResponse>();
        auto cgr = dmw::fastdds::create_message_type<dclcpp_test::CancelGoalReqPubSubType, CancelGoalRequest>();
        auto cgp = dmw::fastdds::create_message_type<dclcpp_test::CancelGoalRespPubSubType, CancelGoalResponse>();
        auto grr = dmw::fastdds::create_message_type<dclcpp_test::FibGetResultReqPubSubType, GetResultRequest>();
        auto grp = dmw::fastdds::create_message_type<dclcpp_test::FibGetResultRespPubSubType, GetResultResponse>();
        auto fbm = dmw::fastdds::create_message_type<dclcpp_test::FibFeedbackMsgPubSubType, FeedbackMessage>();
        auto stm = dmw::fastdds::create_message_type<dclcpp_test::GoalStatusArrayPubSubType, StatusMessage>();
        if (!sgr) return Result<dmw::ActionType>::failure(std::move(sgr.error()));
        if (!sgp) return Result<dmw::ActionType>::failure(std::move(sgp.error()));
        if (!cgr) return Result<dmw::ActionType>::failure(std::move(cgr.error()));
        if (!cgp) return Result<dmw::ActionType>::failure(std::move(cgp.error()));
        if (!grr) return Result<dmw::ActionType>::failure(std::move(grr.error()));
        if (!grp) return Result<dmw::ActionType>::failure(std::move(grp.error()));
        if (!fbm) return Result<dmw::ActionType>::failure(std::move(fbm.error()));
        if (!stm) return Result<dmw::ActionType>::failure(std::move(stm.error()));
        return Result<dmw::ActionType>::success(dmw::ActionType(
            dmw::ServiceType(std::move(sgr.value()), std::move(sgp.value())),
            dmw::ServiceType(std::move(cgr.value()), std::move(cgp.value())),
            dmw::ServiceType(std::move(grr.value()), std::move(grp.value())),
            std::move(fbm.value()), std::move(stm.value())));
    }

    static void fill_send_goal_request(
        const dmw::GoalId& gid, const Action::Goal& goal, SendGoalRequest& out) {
        out.goal_id.uuid = gid.data;
        out.goal = goal;
    }
    static dmw::GoalId send_goal_request_id(const SendGoalRequest& req) {
        dmw::GoalId g{};
        g.data = req.goal_id.uuid;
        return g;
    }
    static Action::Goal send_goal_request_payload(const SendGoalRequest& req) { return req.goal; }
    static void fill_send_goal_response(
        bool accepted, dmw::TimePoint stamp, SendGoalResponse& out) {
        out.accepted = accepted;
        out.stamp = dclcpp_test::ns_to_ros_time(stamp.nanoseconds);
    }
    static bool goal_response_accepted(const SendGoalResponse& resp) { return resp.accepted; }

    static void fill_get_result_request(const dmw::GoalId& gid, GetResultRequest& out) {
        out.goal_id.uuid = gid.data;
    }
    static dmw::GoalId get_result_request_id(const GetResultRequest& req) {
        dmw::GoalId g{};
        g.data = req.goal_id.uuid;
        return g;
    }
    static void fill_get_result_response(
        dmw::GoalState state, const Action::Result& res, GetResultResponse& out) {
        out.status = static_cast<std::int8_t>(state);
        out.result = res;
    }
    static dmw::GoalState result_response_state(const GetResultResponse& resp) {
        return static_cast<dmw::GoalState>(resp.status);
    }
    static Action::Result result_response_payload(const GetResultResponse& resp) {
        return resp.result;
    }

    static void fill_cancel_goal_request(const dmw::GoalId& gid, CancelGoalRequest& out) {
        out.goal_info.goal_id.uuid = gid.data;
        out.goal_info.stamp.sec = 0;
        out.goal_info.stamp.nanosec = 0;
    }
    static dmw::CancelGoalCriteria cancel_goal_criteria(const CancelGoalRequest& req) {
        dmw::CancelGoalCriteria c{};
        c.goal_id.data = req.goal_info.goal_id.uuid;
        c.stamp = std::chrono::seconds(req.goal_info.stamp.sec) +
                  std::chrono::nanoseconds(req.goal_info.stamp.nanosec);
        return c;
    }
    static void fill_cancel_goal_response(
        std::int8_t rc, const std::vector<dmw::GoalInfo>& canceling, CancelGoalResponse& out) {
        out.return_code = rc;
        out.goals_canceling.clear();
        for (const auto& g : canceling) {
            action_msgs::msg::GoalInfo gi{};
            gi.goal_id.uuid = g.goal_id.data;
            gi.stamp = dclcpp_test::ns_to_ros_time(g.accepted_stamp.count());
            out.goals_canceling.push_back(gi);
        }
    }

    static void fill_feedback_message(
        const dmw::GoalId& gid, const Action::Feedback& fb, FeedbackMessage& out) {
        out.goal_id.uuid = gid.data;
        out.feedback = fb;
    }
    static dmw::GoalId feedback_goal_id(const FeedbackMessage& msg) {
        dmw::GoalId g{};
        g.data = msg.goal_id.uuid;
        return g;
    }
    static Action::Feedback feedback_payload(const FeedbackMessage& msg) { return msg.feedback; }

    static void fill_status_message(
        const std::vector<dmw::GoalStatusInfo>& snap, StatusMessage& out) {
        out.status_list.clear();
        for (const auto& s : snap) {
            action_msgs::msg::GoalStatus gs{};
            gs.goal_info.goal_id.uuid = s.goal.goal_id.data;
            gs.goal_info.stamp = dclcpp_test::ns_to_ros_time(s.goal.accepted_stamp.count());
            gs.status = static_cast<std::int8_t>(s.state);
            out.status_list.push_back(gs);
        }
    }
    template <class Fn>
    static void for_each_status(const StatusMessage& msg, Fn&& fn) {
        for (const auto& s : msg.status_list) {
            dmw::GoalId gid{};
            gid.data = s.goal_info.goal_id.uuid;
            fn(gid, static_cast<dmw::GoalState>(s.status));
        }
    }
};

}  // namespace dclcpp
