#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "fastcdr/Cdr.h"
#include "fastcdr/FastBuffer.h"
#include "fastcdr/config.h"
#include "fastdds/dds/topic/TopicDataType.hpp"
#include "rcl_interfaces/srv/detail/get_parameters__rosidl_typesupport_fastrtps_cpp.hpp"
#include "rcl_interfaces/srv/detail/list_parameters__rosidl_typesupport_fastrtps_cpp.hpp"
#include "rcl_interfaces/srv/detail/set_parameters_atomically__rosidl_typesupport_fastrtps_cpp.hpp"
#include "rcl_interfaces/srv/get_parameters.hpp"
#include "rcl_interfaces/srv/list_parameters.hpp"
#include "rcl_interfaces/srv/set_parameters_atomically.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rosgraph_msgs/msg/clock.hpp"
#include "rosgraph_msgs/msg/detail/clock__rosidl_typesupport_fastrtps_cpp.hpp"

#include "dmw/clock.hpp"
#include "dmw/context.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "dmw/node.hpp"
#include "dmw/server.hpp"
#include "dmw/subscriber.hpp"
#include "dmw/time_jump_event.hpp"
#include "dmw/timer.hpp"
#include "dmw/wait_set.hpp"

namespace {

using namespace std::chrono_literals;
using ClockMsg = rosgraph_msgs::msg::Clock;
using ListParameters = rcl_interfaces::srv::ListParameters;
using GetParameters = rcl_interfaces::srv::GetParameters;
using SetParametersAtomically = rcl_interfaces::srv::SetParametersAtomically;

#if FASTCDR_VERSION_MAJOR >= 2
constexpr auto kRosCdrVersion = eprosima::fastcdr::DDS_CDR;
#else
constexpr auto kRosCdrVersion = eprosima::fastcdr::Cdr::DDS_CDR;
#endif

std::uint32_t ros_domain_id() {
    const char* value = std::getenv("ROS_DOMAIN_ID");
    assert(value != nullptr);
    char* end = nullptr;
    const auto parsed = std::strtoul(value, &end, 10);
    assert(*value != '\0' && *end == '\0' && parsed <= 232U);
    return static_cast<std::uint32_t>(parsed);
}

template <typename Message>
struct RosCdrTraits;

template <>
struct RosCdrTraits<ClockMsg> {
    static bool serialize(eprosima::fastcdr::Cdr& cdr, const ClockMsg& m) {
        return rosgraph_msgs::msg::typesupport_fastrtps_cpp::cdr_serialize(m, cdr);
    }
    static bool deserialize(eprosima::fastcdr::Cdr& cdr, ClockMsg& m) {
        return rosgraph_msgs::msg::typesupport_fastrtps_cpp::cdr_deserialize(cdr, m);
    }
    static std::size_t size(const ClockMsg& m) {
        return rosgraph_msgs::msg::typesupport_fastrtps_cpp::get_serialized_size(m, 0U);
    }
};

#define DEFINE_RCL_SRV_TRAITS(Type)                                                     \
    template <>                                                                         \
    struct RosCdrTraits<Type> {                                                         \
        static bool serialize(eprosima::fastcdr::Cdr& cdr, const Type& m) {             \
            return rcl_interfaces::srv::typesupport_fastrtps_cpp::cdr_serialize(m, cdr); \
        }                                                                               \
        static bool deserialize(eprosima::fastcdr::Cdr& cdr, Type& m) {                 \
            return rcl_interfaces::srv::typesupport_fastrtps_cpp::cdr_deserialize(cdr, m); \
        }                                                                               \
        static std::size_t size(const Type& m) {                                        \
            return rcl_interfaces::srv::typesupport_fastrtps_cpp::get_serialized_size(m, 0U); \
        }                                                                               \
    }

DEFINE_RCL_SRV_TRAITS(ListParameters::Request);
DEFINE_RCL_SRV_TRAITS(ListParameters::Response);
DEFINE_RCL_SRV_TRAITS(GetParameters::Request);
DEFINE_RCL_SRV_TRAITS(GetParameters::Response);
DEFINE_RCL_SRV_TRAITS(SetParametersAtomically::Request);
DEFINE_RCL_SRV_TRAITS(SetParametersAtomically::Response);

#undef DEFINE_RCL_SRV_TRAITS

template <typename Message, const char* TypeName>
class RosTypeSupport final : public eprosima::fastdds::dds::TopicDataType {
public:
    RosTypeSupport() {
        m_typeSize = 256;
        m_isGetKeyDefined = false;
        setName(TypeName);
    }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        eprosima::fastcdr::FastBuffer buffer(
            reinterpret_cast<char*>(payload->data), payload->max_size);
        eprosima::fastcdr::Cdr cdr(buffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.serialize_encapsulation();
        if (!RosCdrTraits<Message>::serialize(cdr, *static_cast<Message*>(data))) return false;
#if FASTCDR_VERSION_MAJOR >= 2
        payload->length = static_cast<std::uint32_t>(cdr.get_serialized_data_length());
#else
        payload->length = static_cast<std::uint32_t>(cdr.getSerializedDataLength());
#endif
        return true;
    }

    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        eprosima::fastcdr::FastBuffer buffer(
            reinterpret_cast<char*>(payload->data), static_cast<std::size_t>(payload->length));
        eprosima::fastcdr::Cdr cdr(buffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, kRosCdrVersion);
        cdr.read_encapsulation();
        return RosCdrTraits<Message>::deserialize(cdr, *static_cast<Message*>(data));
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        const auto sz = RosCdrTraits<Message>::size(*static_cast<Message*>(data));
        return [sz] { return static_cast<std::uint32_t>(sz + 4U); };
    }

    void* createData() override { return new Message(); }
    void deleteData(void* data) override { delete static_cast<Message*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
};

rcl_interfaces::msg::ParameterValue to_ros_value(const dmw::ParameterValue& v) {
    rcl_interfaces::msg::ParameterValue out{};
    switch (v.type()) {
        case dmw::ParameterType::NotSet:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_NOT_SET;
            break;
        case dmw::ParameterType::Bool:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_BOOL;
            out.bool_value = v.as_bool();
            break;
        case dmw::ParameterType::Integer:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_INTEGER;
            out.integer_value = v.as_integer();
            break;
        case dmw::ParameterType::Double:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_DOUBLE;
            out.double_value = v.as_double();
            break;
        case dmw::ParameterType::String:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_STRING;
            out.string_value = v.as_string();
            break;
        default:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_NOT_SET;
            break;
    }
    return out;
}

dmw::Parameter from_ros_param(const rcl_interfaces::msg::Parameter& p) {
    dmw::Parameter out{};
    out.name = p.name;
    switch (p.value.type) {
        case rcl_interfaces::msg::ParameterType::PARAMETER_BOOL:
            out.value = dmw::ParameterValue(p.value.bool_value);
            break;
        case rcl_interfaces::msg::ParameterType::PARAMETER_INTEGER:
            out.value = dmw::ParameterValue(static_cast<std::int64_t>(p.value.integer_value));
            break;
        case rcl_interfaces::msg::ParameterType::PARAMETER_DOUBLE:
            out.value = dmw::ParameterValue(p.value.double_value);
            break;
        case rcl_interfaces::msg::ParameterType::PARAMETER_STRING:
            out.value = dmw::ParameterValue(p.value.string_value);
            break;
        default:
            out.value = dmw::ParameterValue{};
            break;
    }
    return out;
}

constexpr char kListReqType[] = "rcl_interfaces::srv::dds_::ListParameters_Request_";
constexpr char kListRespType[] = "rcl_interfaces::srv::dds_::ListParameters_Response_";
constexpr char kGetReqType[] = "rcl_interfaces::srv::dds_::GetParameters_Request_";
constexpr char kGetRespType[] = "rcl_interfaces::srv::dds_::GetParameters_Response_";
constexpr char kSetReqType[] = "rcl_interfaces::srv::dds_::SetParametersAtomically_Request_";
constexpr char kSetRespType[] = "rcl_interfaces::srv::dds_::SetParametersAtomically_Response_";
constexpr char kClockType[] = "rosgraph_msgs::msg::dds_::Clock_";

}  // namespace

int main() {
    assert(setenv("RMW_IMPLEMENTATION", "rmw_fastrtps_cpp", 1) == 0);
    rclcpp::init(0, nullptr);
    auto ros_node = std::make_shared<rclcpp::Node>("ros2_param_clock_peer");

    dmw::ContextOptions ctx_opts;
    ctx_opts.runtime_mode = dmw::RuntimeMode::ROS2;
    ctx_opts.domain_id = ros_domain_id();
    ctx_opts.participant_name = "dmw-param-clock-interop";
    auto context = dmw::Context::create(ctx_opts);
    assert(context);

    dmw::NodeOptions node_opts;
    node_opts.node_name = "dmw_param_node";
    auto dmw_node = context.value()->create_node(node_opts);
    assert(dmw_node);

    dmw::ParameterChangeSet init_cs;
    assert(dmw_node.value()->declare_parameter(
        dmw::Parameter{"gain", dmw::ParameterValue(2.5)}, {}, false, init_cs));
    assert(init_cs.revision == 1);

    // Create DMW ROS 2 service servers + /clock subscriber backed by dmw::Node.
    const auto list_req_t =
        dmw::fastdds::create_message_type<RosTypeSupport<ListParameters::Request, kListReqType>,
                                          ListParameters::Request>();
    const auto list_resp_t =
        dmw::fastdds::create_message_type<RosTypeSupport<ListParameters::Response, kListRespType>,
                                          ListParameters::Response>();
    const auto get_req_t =
        dmw::fastdds::create_message_type<RosTypeSupport<GetParameters::Request, kGetReqType>,
                                          GetParameters::Request>();
    const auto get_resp_t =
        dmw::fastdds::create_message_type<RosTypeSupport<GetParameters::Response, kGetRespType>,
                                          GetParameters::Response>();
    const auto set_req_t = dmw::fastdds::create_message_type<
        RosTypeSupport<SetParametersAtomically::Request, kSetReqType>,
        SetParametersAtomically::Request>();
    const auto set_resp_t = dmw::fastdds::create_message_type<
        RosTypeSupport<SetParametersAtomically::Response, kSetRespType>,
        SetParametersAtomically::Response>();
    const auto clock_msg_t =
        dmw::fastdds::create_message_type<RosTypeSupport<ClockMsg, kClockType>, ClockMsg>();
    assert(list_req_t && list_resp_t && get_req_t && get_resp_t && set_req_t && set_resp_t &&
           clock_msg_t);

    const dmw::ServiceType list_srv_type(list_req_t.value(), list_resp_t.value());
    const dmw::ServiceType get_srv_type(get_req_t.value(), get_resp_t.value());
    const dmw::ServiceType set_srv_type(set_req_t.value(), set_resp_t.value());

    auto list_srv = dmw_node.value()->create_server(
        list_srv_type, "/dmw_param_node/list_parameters", dmw::Qos::ros2_services_default());
    auto get_srv = dmw_node.value()->create_server(
        get_srv_type, "/dmw_param_node/get_parameters", dmw::Qos::ros2_services_default());
    auto set_srv = dmw_node.value()->create_server(
        set_srv_type, "/dmw_param_node/set_parameters_atomically",
        dmw::Qos::ros2_services_default());
    auto clock_qos = dmw::Qos::keep_last(1);
    assert(clock_qos);
    assert(clock_qos.value().set_reliability(dmw::ReliabilityKind::BestEffort));
    assert(clock_qos.value().set_durability(dmw::DurabilityKind::Volatile));
    auto clock_sub =
        dmw_node.value()->create_subscriber(clock_msg_t.value(), "/clock", clock_qos.value());
    assert(list_srv && get_srv && set_srv && clock_sub);

    auto ros_clock = dmw_node.value()->ros_clock();
    auto jump_event = dmw_node.value()->create_time_jump_event();
    assert(ros_clock && jump_event);
    dmw::TimerOptions timer_opts;
    timer_opts.period = 500ms;
    auto sim_timer = context.value()->create_timer(*ros_clock.value(), timer_opts);
    assert(sim_timer);

    // Background DMW server/clock loop.
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> last_revision{0};
    auto ws = context.value()->create_wait_set();
    assert(ws);
    auto list_reg = ws.value()->add(*list_srv.value());
    auto get_reg = ws.value()->add(*get_srv.value());
    auto set_reg = ws.value()->add(*set_srv.value());
    auto clk_reg = ws.value()->add(*clock_sub.value());
    assert(list_reg && get_reg && set_reg && clk_reg);

    std::thread dmw_loop([&] {
        while (!stop.load(std::memory_order_acquire)) {
            const auto waited = ws.value()->wait(dmw::WaitTimeout::finite(20ms).value());
            if (!waited || waited.value().status() != dmw::WaitStatus::Ready) continue;

            ListParameters::Request list_req{};
            dmw::RequestId req_id;
            while (auto rd = list_srv.value()->read_request(&list_req, req_id)) {
                if (!rd.value()) break;
                ListParameters::Response resp{};
                const auto listed =
                    dmw_node.value()->list_parameters(list_req.prefixes, list_req.depth);
                assert(listed);
                resp.result.names = listed.value().names;
                resp.result.prefixes = listed.value().prefixes;
                assert(list_srv.value()->write_response(req_id, &resp));
            }

            GetParameters::Request get_req{};
            while (auto rd = get_srv.value()->read_request(&get_req, req_id)) {
                if (!rd.value()) break;
                GetParameters::Response resp{};
                const auto queried = dmw_node.value()->query_parameters(get_req.names);
                assert(queried);
                bool all_declared = true;
                for (const auto& item : queried.value()) {
                    if (!item.declared) all_declared = false;
                }
                if (all_declared) {
                    for (const auto& item : queried.value()) {
                        resp.values.push_back(to_ros_value(item.value));
                    }
                }
                assert(get_srv.value()->write_response(req_id, &resp));
            }

            SetParametersAtomically::Request set_req{};
            while (auto rd = set_srv.value()->read_request(&set_req, req_id)) {
                if (!rd.value()) break;
                std::vector<dmw::Parameter> params;
                params.reserve(set_req.parameters.size());
                for (const auto& p : set_req.parameters) params.push_back(from_ros_param(p));
                SetParametersAtomically::Response resp{};
                const auto committed = dmw_node.value()->set_parameters_atomically(params);
                if (committed) {
                    resp.result.successful = true;
                    if (!committed.value().empty()) {
                        last_revision.store(committed.value().revision, std::memory_order_release);
                    }
                } else {
                    resp.result.successful = false;
                    resp.result.reason = committed.error().message();
                }
                assert(set_srv.value()->write_response(req_id, &resp));
            }

            ClockMsg clk_msg{};
            dmw::MessageInfo info{};
            while (auto rd = clock_sub.value()->read(&clk_msg, info)) {
                if (!rd.value()) break;
                const auto token = dmw_node.value()->prepare_ros_time_update();
                if (!token) continue;
                const std::int64_t ns =
                    static_cast<std::int64_t>(clk_msg.clock.sec) * 1'000'000'000LL +
                    static_cast<std::int64_t>(clk_msg.clock.nanosec);
                (void)dmw_node.value()->update_ros_time(
                    token.value(), dmw::TimePoint{ns, dmw::ClockType::Ros});
            }
        }
    });

    // ROS 2 peer clients + /clock publisher.
    auto ros_list = ros_node->create_client<ListParameters>("/dmw_param_node/list_parameters");
    auto ros_get = ros_node->create_client<GetParameters>("/dmw_param_node/get_parameters");
    auto ros_set =
        ros_node->create_client<SetParametersAtomically>("/dmw_param_node/set_parameters_atomically");
    auto ros_clock_pub = ros_node->create_publisher<ClockMsg>(
        "/clock", rclcpp::QoS(rclcpp::KeepLast(1)).best_effort().durability_volatile());

    assert(ros_list->wait_for_service(10s));
    assert(ros_get->wait_for_service(10s));
    assert(ros_set->wait_for_service(10s));
    // Wait until DMW's graph sees ros_node so bidirectional EDP is settled on Jazzy.
    {
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (std::chrono::steady_clock::now() < deadline) {
            rclcpp::spin_some(ros_node);
            const auto snap = context.value()->graph_snapshot();
            bool saw = false;
            if (snap) {
                for (const auto& n : snap.value().nodes) {
                    if (n.node_name == "ros2_param_clock_peer") saw = true;
                }
            }
            if (saw) break;
            std::this_thread::sleep_for(10ms);
        }
        std::this_thread::sleep_for(50ms);
    }

    auto call_sync = [&ros_node](auto& client, auto req) {
        auto fut = client->async_send_request(req);
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (std::chrono::steady_clock::now() < deadline) {
            rclcpp::spin_some(ros_node);
            if (fut.wait_for(5ms) == std::future_status::ready) return fut.get();
        }
        assert(false && "ROS 2 service call timed out");
        return fut.get();
    };

    // 1. ListParameters sees built-in use_sim_time + gain.
    {
        auto req = std::make_shared<ListParameters::Request>();
        auto resp = call_sync(ros_list, req);
        assert(std::find(resp->result.names.begin(), resp->result.names.end(), "use_sim_time") !=
               resp->result.names.end());
        assert(std::find(resp->result.names.begin(), resp->result.names.end(), "gain") !=
               resp->result.names.end());
    }

    // 2. GetParameters returns initial values.
    {
        auto req = std::make_shared<GetParameters::Request>();
        req->names = {"use_sim_time", "gain"};
        auto resp = call_sync(ros_get, req);
        assert(resp->values.size() == 2);
        assert(resp->values[0].type == rcl_interfaces::msg::ParameterType::PARAMETER_BOOL &&
               !resp->values[0].bool_value);
        assert(resp->values[1].type == rcl_interfaces::msg::ParameterType::PARAMETER_DOUBLE &&
               resp->values[1].double_value == 2.5);
    }

    // 3. SetParametersAtomically toggles use_sim_time=true & gain=9.5 atomically.
    {
        auto req = std::make_shared<SetParametersAtomically::Request>();
        rcl_interfaces::msg::Parameter p1{};
        p1.name = "use_sim_time";
        p1.value.type = rcl_interfaces::msg::ParameterType::PARAMETER_BOOL;
        p1.value.bool_value = true;
        rcl_interfaces::msg::Parameter p2{};
        p2.name = "gain";
        p2.value.type = rcl_interfaces::msg::ParameterType::PARAMETER_DOUBLE;
        p2.value.double_value = 9.5;
        req->parameters = {p1, p2};
        auto resp = call_sync(ros_set, req);
        assert(resp->result.successful);
        assert(last_revision.load(std::memory_order_acquire) == 2);
        assert(ros_clock.value()->ros_time_override_enabled().value());
        dmw::TimeJumpInfo jump{};
        assert(jump_event.value()->take(jump).value());
        assert(jump.kind == dmw::TimeJumpKind::Activated);
    }

    // 4. Atomic rollback on bad batch leaves BOTH use_sim_time=true AND gain=9.5.
    {
        auto req = std::make_shared<SetParametersAtomically::Request>();
        rcl_interfaces::msg::Parameter p1{};
        p1.name = "use_sim_time";
        p1.value.type = rcl_interfaces::msg::ParameterType::PARAMETER_BOOL;
        p1.value.bool_value = false;
        rcl_interfaces::msg::Parameter p2{};
        p2.name = "gain";
        p2.value.type = rcl_interfaces::msg::ParameterType::PARAMETER_STRING;
        p2.value.string_value = "wrong_type";
        req->parameters = {p1, p2};
        auto resp = call_sync(ros_set, req);
        assert(!resp->result.successful);
        assert(dmw_node.value()->get_parameter("use_sim_time").value().value.as_bool());
        assert(dmw_node.value()->get_parameter("gain").value().value.as_double() == 9.5);
        assert(ros_clock.value()->ros_time_override_enabled().value());
    }

    // 5. Real ROS 2 /clock publisher drives DMW Node ROS clock and triggers Timer.
    {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        bool reached = false;
        while (std::chrono::steady_clock::now() < deadline) {
            ClockMsg c1{};
            c1.clock.sec = 10;
            c1.clock.nanosec = 0;
            ros_clock_pub->publish(c1);
            std::this_thread::sleep_for(20ms);
            ClockMsg c2{};
            c2.clock.sec = 12;
            c2.clock.nanosec = 500000000;
            ros_clock_pub->publish(c2);
            std::this_thread::sleep_for(20ms);
            if (ros_clock.value()->now().value().nanoseconds >= 12'500'000'000LL &&
                sim_timer.value()->is_ready().value()) {
                reached = true;
                break;
            }
        }
        assert(reached);
    }

    stop.store(true, std::memory_order_release);
    dmw_loop.join();
    assert(context.value()->shutdown());
    rclcpp::shutdown();
    return 0;
}
