// Standalone installed dclcpp consumer: links dclcpp::dclcpp + installed official C++ providers
// (ZERO Fast DDS / Fast CDR / rclcpp headers in consumer!).

#include <cassert>
#include <chrono>
#include <string>

#include <dclcpp/dclcpp.hpp>
#include <example_interfaces_dcl/action/fibonacci.hpp>
#include <example_interfaces_dcl/srv/add_two_ints.hpp>
#include <rcl_interfaces_dcl/srv/get_parameters.hpp>
#include <std_msgs_dcl/msg/string.hpp>

int main() {
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = 195;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::ROS2;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node("installed_cpp_consumer"));
    assert(node->fully_qualified_name() == "/installed_cpp_consumer");

    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec->add_node(node));

    const auto provider = dclcpp::value_or_throw(dclcpp::describe_interface("std_msgs/msg/String"));
    assert(provider.wire_type_name && *provider.wire_type_name == "std_msgs::msg::dds_::String_");
    assert(provider.schema_digest && provider.schema_digest->size() == 64);
    assert(provider.schema_name && *provider.schema_name == "std_msgs/msg/String");
    assert(provider.schema_encoding && *provider.schema_encoding == "ros2idl");
    assert(provider.schema_text && provider.schema_text->find("IDL: std_msgs/msg/String\n") != std::string::npos);

    // Provider measure is logical owned storage, independently of CDR layout.
    std_msgs::msg::String measured_string;
    assert(dclcpp::value_or_throw(dclcpp::MessageTypeSupport<std_msgs::msg::String>::measure(
               measured_string)) == sizeof(measured_string) + 1);
    measured_string.data = std::string(1000, 'x');
    assert(dclcpp::value_or_throw(dclcpp::MessageTypeSupport<std_msgs::msg::String>::measure(
               measured_string)) == sizeof(measured_string) + 1001);
    example_interfaces::srv::AddTwoInts::Request measured_request;
    assert(dclcpp::value_or_throw(dclcpp::MessageTypeSupport<decltype(measured_request)>::measure(
               measured_request)) == sizeof(measured_request));

    // 1. Official installed std_msgs_dcl provider (Publisher + Subscription)
    std::string received;
    auto sub = dclcpp::value_or_throw(node->create_subscription<std_msgs::msg::String>(
        "/consumer_chatter", 10,
        [&](std::shared_ptr<const std_msgs::msg::String> msg) { received = msg->data; }));
    auto pub = dclcpp::value_or_throw(
        node->create_publisher<std_msgs::msg::String>("/consumer_chatter", 10));

    // 2. Official installed example_interfaces_dcl Service + Action provider
    auto srv = dclcpp::value_or_throw(node->create_service<example_interfaces::srv::AddTwoInts>(
        "/consumer_add",
        [](const example_interfaces::srv::AddTwoInts::Request& req) {
            example_interfaces::srv::AddTwoInts::Response resp{};
            resp.sum = req.a + req.b;
            return resp;
        }));
    auto cli = dclcpp::value_or_throw(
        node->create_client<example_interfaces::srv::AddTwoInts>("/consumer_add"));
    auto act_cli = dclcpp::value_or_throw(
        node->create_action_client<example_interfaces::action::Fibonacci>("/consumer_fib"));
    assert(act_cli != nullptr);

    // 3. Real AsyncParametersClient against Node's auto-enabled ROS 2 parameter services
    dclcpp::value_or_throw(node->declare_parameter("gain", 7));
    auto pcli = dclcpp::value_or_throw(
        dclcpp::AsyncParametersClient::create(node, "/installed_cpp_consumer"));
    const auto wait_to = dclcpp::WaitTimeout::finite(std::chrono::seconds(5)).value();
    assert(dclcpp::value_or_throw(pcli->wait_for_service(wait_to)));
    assert(dclcpp::value_or_throw(cli->wait_for_service(wait_to)));

    // Wait for pub/sub match, then publish
    for (int i = 0; i < 100; ++i) {
        auto mc = pub->matched_subscriber_count();
        if (mc && mc.value() > 0) break;
        (void)exec->spin_once(dclcpp::WaitTimeout::finite(std::chrono::milliseconds(20)).value());
    }
    std_msgs::msg::String s_msg;
    s_msg.data = "hello_official_provider";
    dclcpp::value_or_throw(pub->publish(s_msg));

    // Call AddTwoInts service
    example_interfaces::srv::AddTwoInts::Request add_req;
    add_req.a = 19;
    add_req.b = 23;
    auto add_fut = dclcpp::value_or_throw(cli->call_async(add_req, wait_to));

    // Call remote GetParameters
    auto param_fut = dclcpp::value_or_throw(pcli->get_parameters({"gain"}, wait_to));

    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(add_fut, wait_to)));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(param_fut, wait_to)));
    assert(dclcpp::value_or_throw(add_fut.get())->sum == 42);
    auto p_resp = dclcpp::value_or_throw(param_fut.get());
    assert(p_resp->values.size() == 1U && p_resp->values[0].integer_value == 7);

    for (int i = 0; i < 50 && received.empty(); ++i) {
        (void)exec->spin_once(dclcpp::WaitTimeout::finite(std::chrono::milliseconds(20)).value());
    }
    assert(received == "hello_official_provider");

    // Verify interface provider registry populated automatically
    auto info = dclcpp::describe_interface("std_msgs/msg/String");
    assert(info.has_value() && info.value().provider_id == "std_msgs_dcl" &&
           info.value().schema_digest.has_value());

    dclcpp::value_or_throw(pcli->close());
    dclcpp::value_or_throw(act_cli->close());
    dclcpp::value_or_throw(cli->close());
    dclcpp::value_or_throw(srv->close());
    dclcpp::value_or_throw(pub->close());
    dclcpp::value_or_throw(sub->close());
    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());
    return 0;
}
