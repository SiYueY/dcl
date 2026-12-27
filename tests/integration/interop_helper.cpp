#include "test_message.hpp"

#include <dclcpp/dclcpp.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

using namespace std::chrono_literals;
using testtypes::TestMessage;
using testtypes::TestMessagePubSubType;

namespace {

constexpr std::uint32_t kInteropDomain = 42;

template <class Predicate>
bool wait_until(
    Predicate&& predicate, std::chrono::milliseconds timeout = 10s,
    std::chrono::milliseconds interval = 5ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(interval);
    }
    return predicate();
}

dclcpp::Context make_context() {
    dclcpp::Context::Options options;
    options.domain_id = kInteropDomain;
    return dclcpp::Context(options);
}

int publish_message(const std::string& topic_name, int value) {
    dclcpp::Context context = make_context();
    auto node = context.create_node("interop_cpp_publisher");
    auto publisher = node->create_publisher<TestMessagePubSubType>(
        topic_name, dclcpp::QoS::reliable(10));
    if (!wait_until([&] { return publisher->get_subscriber_count() > 0; })) {
        std::cerr << "publisher did not match subscriber\n";
        return 10;
    }
    TestMessage message;
    message.value = value;
    if (!publisher->publish(message)) return 11;
    std::this_thread::sleep_for(100ms);
    publisher->close();
    node->close();
    return 0;
}

int subscribe_message(const std::string& topic_name, int timeout_ms) {
    dclcpp::Context context = make_context();
    auto node = context.create_node("interop_cpp_subscriber");
    auto subscriber = node->create_subscriber<TestMessagePubSubType>(
        topic_name, dclcpp::QoS::reliable(10));
    TestMessage message;
    if (!subscriber->subscribe(
            message, std::chrono::duration_cast<dclcpp::Duration>(
                         std::chrono::milliseconds(timeout_ms)))) {
        std::cerr << "subscription timed out\n";
        return 12;
    }
    std::cout << "VALUE " << message.value << std::endl;
    subscriber->close();
    node->close();
    return 0;
}

int serve(const std::string& request_topic, const std::string& response_topic, int delta) {
    dclcpp::Context context = make_context();
    auto node = context.create_node("interop_cpp_server");
    std::atomic<bool> handled{false};
    auto server = node->create_server<TestMessagePubSubType, TestMessagePubSubType>(
        request_topic, response_topic,
        [&](const TestMessage& request) {
            handled.store(true);
            TestMessage response;
            response.value = request.value + delta;
            return response;
        });
    dclcpp::Executor executor(context);
    executor.add_node(node);
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!handled.load() && std::chrono::steady_clock::now() < deadline) {
        executor.spin_once(20ms);
    }
    if (!handled.load()) {
        std::cerr << "server did not receive request\n";
        return 13;
    }
    // Allow the response write to be observed by the client.
    std::this_thread::sleep_for(100ms);
    server->close();
    executor.close();
    node->close();
    return 0;
}

int call_service(
    const std::string& request_topic, const std::string& response_topic, int value,
    int timeout_ms) {
    dclcpp::Context context = make_context();
    auto node = context.create_node("interop_cpp_client");
    dclcpp::Client<TestMessagePubSubType, TestMessagePubSubType>::Options options;
    options.qos = dclcpp::QoS::reliable(10);
    options.pending = 8;
    options.default_timeout = std::chrono::seconds(5);
    auto client = node->create_client<TestMessagePubSubType, TestMessagePubSubType>(
        request_topic, response_topic, options);
    dclcpp::Executor executor(context);
    executor.add_node(node);
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!client->service_is_ready() && std::chrono::steady_clock::now() < deadline) {
        executor.spin_once(20ms);
    }
    if (!client->service_is_ready()) {
        std::cerr << "service did not become ready\n";
        return 14;
    }
    auto future = client->async_send_request(
        TestMessage{value}, std::chrono::duration_cast<dclcpp::Duration>(
                                std::chrono::milliseconds(timeout_ms)));
    const auto response_deadline = std::chrono::steady_clock::now() + 10s;
    while (!future.done() && std::chrono::steady_clock::now() < response_deadline) {
        executor.spin_once(20ms);
    }
    if (!future.done()) {
        std::cerr << "response timed out\n";
        return 15;
    }
    const auto response = future.get();
    std::cout << "VALUE " << response.value << std::endl;
    client->close();
    executor.close();
    node->close();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: interop_helper <publish|subscribe|serve|call> ...\n";
        return 2;
    }
    try {
        const std::string mode = argv[1];
        if (mode == "publish" && argc >= 4) {
            return publish_message(argv[2], std::atoi(argv[3]));
        }
        if (mode == "subscribe" && argc >= 3) {
            const int timeout_ms = argc >= 4 ? std::atoi(argv[3]) : 5000;
            return subscribe_message(argv[2], timeout_ms);
        }
        if (mode == "serve" && argc >= 4) {
            const int delta = argc >= 5 ? std::atoi(argv[4]) : 100;
            return serve(argv[2], argv[3], delta);
        }
        if (mode == "call" && argc >= 5) {
            return call_service(argv[2], argv[3], std::atoi(argv[4]), 5000);
        }
        std::cerr << "invalid arguments\n";
        return 2;
    } catch (const dclcpp::Error& error) {
        std::cerr << "dclcpp error: " << static_cast<int>(error.code()) << ": " << error.what()
                  << '\n';
        return 20;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 21;
    }
}
