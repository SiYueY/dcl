#include <dclcpp/dclcpp.hpp>
#include "rosidl_test_provider.hpp"

#include <rclcpp/rclcpp.hpp>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

using namespace std::chrono_literals;

int main(int argc, char** argv) {
    const char* env_domain = std::getenv("ROS_DOMAIN_ID");
    assert(env_domain != nullptr);
    const std::uint32_t domain = static_cast<std::uint32_t>(std::strtoul(env_domain, nullptr, 10));

    rclcpp::init(argc, argv);

    // 1. Real ROS 2 rclcpp peer node: publishes /ros_to_dcl, subscribes /dcl_to_ros, serves /ros_add.
    auto ros_node = std::make_shared<rclcpp::Node>("ros2_smoke_peer");
    std::atomic<bool> ros_got_msg{false};
    std::string ros_received;
    auto ros_sub = ros_node->create_subscription<std_msgs::msg::String>(
        "/dcl_to_ros", rclcpp::QoS(10).reliable().transient_local(),
        [&](const std_msgs::msg::String::SharedPtr m) {
            ros_received = m->data;
            ros_got_msg.store(true);
        });
    auto ros_pub = ros_node->create_publisher<std_msgs::msg::String>(
        "/ros_to_dcl", rclcpp::QoS(10).reliable().transient_local());
    auto ros_srv = ros_node->create_service<example_interfaces::srv::AddTwoInts>(
        "/ros_add",
        [](const std::shared_ptr<example_interfaces::srv::AddTwoInts::Request> req,
           std::shared_ptr<example_interfaces::srv::AddTwoInts::Response> resp) {
            resp->sum = req->a + req->b;
        });

    std::atomic<bool> ros_stop{false};
    std::thread ros_spinner([&]() {
        rclcpp::executors::SingleThreadedExecutor rexec;
        rexec.add_node(ros_node);
        while (!ros_stop.load() && rclcpp::ok()) {
            rexec.spin_some(10ms);
            std::this_thread::sleep_for(5ms);
        }
    });

    // 2. DCLCPP peer node on the same ROS_DOMAIN_ID (ROS2 mode for wire interop).
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = domain;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::ROS2;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto dcl_node = dclcpp::value_or_throw(ctx->create_node("dclcpp_smoke_peer"));
    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec->add_node(dcl_node));

    auto qos = dclcpp::Qos::ros2_default();
    dclcpp::value_or_throw(qos.set_durability(dmw::DurabilityKind::TransientLocal));
    auto dcl_pub = dclcpp::value_or_throw(
        dcl_node->create_publisher<std_msgs::msg::String>("/dcl_to_ros", qos));
    std::string dcl_received;
    auto dcl_sub = dclcpp::value_or_throw(
        dcl_node->create_subscription<std_msgs::msg::String>(
            "/ros_to_dcl", qos, [&](const std_msgs::msg::String& m) { dcl_received = m.data; }));
    auto dcl_cli = dclcpp::value_or_throw(
        dcl_node->create_client<example_interfaces::srv::AddTwoInts>("/ros_add"));

    // Bidirectional topic verification!
    std_msgs::msg::String to_ros;
    to_ros.data = "from_dclcpp_to_ros2";
    std_msgs::msg::String to_dcl;
    to_dcl.data = "from_ros2_to_dclcpp";

    const auto deadline = std::chrono::steady_clock::now() + 8000ms;
    while ((!ros_got_msg.load() || dcl_received != "from_ros2_to_dclcpp") &&
           std::chrono::steady_clock::now() < deadline) {
        dclcpp::value_or_throw(dcl_pub->publish(to_ros));
        ros_pub->publish(to_dcl);
        (void)exec->spin_once(dclcpp::WaitTimeout::finite(50ms).value());
    }
    assert(ros_got_msg.load() && ros_received == "from_dclcpp_to_ros2");
    assert(dcl_received == "from_ros2_to_dclcpp");

    // Service call: DCLCPP Client -> real rclcpp Service!
    assert(dcl_cli->wait_for_service(dclcpp::WaitTimeout::finite(5000ms).value()).value());
    example_interfaces::srv::AddTwoInts::Request req{};
    req.a = 17;
    req.b = 25;
    auto fut = dclcpp::value_or_throw(
        dcl_cli->call_async(req, dclcpp::WaitTimeout::finite(3000ms).value()));
    assert(exec->spin_until_future_complete(fut, dclcpp::WaitTimeout::finite(3000ms).value()).value());
    assert(fut.get().value()->sum == 42);

    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());

    ros_stop.store(true);
    ros_spinner.join();
    rclcpp::shutdown();

    std::cout << "dclcpp_ros2_peer_smoke_test PASSED\n";
    return 0;
}
