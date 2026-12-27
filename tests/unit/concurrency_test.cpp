#include "test_message.hpp"
#include "test_support.hpp"

#include <dclcpp/dclcpp.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using testtypes::TestMessage;
using testtypes::TestMessagePubSubType;
using testsupport::expect_error;
using testsupport::wait_spin;
using testsupport::wait_until;

namespace {

using ClientType = dclcpp::Client<TestMessagePubSubType, TestMessagePubSubType>;

void test_concurrent_publish_and_close() {
    dclcpp::Context context;
    auto node = context.create_node("concurrent_publish");
    std::atomic<int> received{0};
    auto sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/concurrent_publish", dclcpp::QoS::reliable(200), [&](const TestMessage&) {
            received.fetch_add(1, std::memory_order_relaxed);
        });
    auto pub = node->create_publisher<TestMessagePubSubType>(
        "rt/concurrent_publish", dclcpp::QoS::reliable(200));
    dclcpp::Executor executor(context);
    executor.add_node(node);
    DCL_CHECK(wait_spin(
        executor,
        [&] { return pub->get_subscriber_count() > 0 && sub->get_publisher_count() > 0; }));

    constexpr int thread_count = 4;
    constexpr int messages_per_thread = 25;
    std::atomic<int> failures{0};
    std::vector<std::thread> publishers;
    for (int thread = 0; thread < thread_count; ++thread) {
        publishers.emplace_back([&, thread] {
            for (int i = 0; i < messages_per_thread; ++i) {
                try {
                    TestMessage message;
                    message.value = thread * 1000 + i;
                    if (!pub->publish(message)) failures.fetch_add(1);
                } catch (const dclcpp::Error&) {
                    failures.fetch_add(1);
                }
            }
        });
    }
    DCL_CHECK(wait_spin(
        executor,
        [&] { return received.load(std::memory_order_relaxed) >=
                     thread_count * messages_per_thread; },
        5000ms));
    for (auto& thread : publishers) thread.join();
    DCL_CHECK(failures.load() == 0);
    DCL_CHECK(received.load(std::memory_order_relaxed) == thread_count * messages_per_thread);
    pub->close();
    sub->close();
    executor.close();

    auto race_node = context.create_node("concurrent_close");
    auto race_pub = race_node->create_publisher<TestMessagePubSubType>(
        "rt/concurrent_close", dclcpp::QoS::reliable(10));
    std::atomic<int> attempts{0};
    std::atomic<bool> saw_closed{false};
    std::thread writer([&] {
        for (int i = 0; i < 5000; ++i) {
            try {
                (void)race_pub->publish(TestMessage{i});
                attempts.fetch_add(1, std::memory_order_relaxed);
            } catch (const dclcpp::Error& error) {
                if (error.code() == dclcpp::ErrorCode::AlreadyDeleted ||
                    error.code() == dclcpp::ErrorCode::PreconditionNotMet) {
                    saw_closed.store(true);
                    return;
                }
                throw;
            }
        }
    });
    DCL_CHECK(wait_until([&] { return attempts.load(std::memory_order_relaxed) >= 5; }));
    race_pub->close();
    writer.join();
    DCL_CHECK(saw_closed.load() || attempts.load() == 5000);
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] {
        (void)race_pub->publish(TestMessage{0});
    });
    race_node->close();
}

void test_concurrent_client_requests() {
    dclcpp::Context context;
    auto node = context.create_node("concurrent_clients");
    auto server = node->create_server<TestMessagePubSubType, TestMessagePubSubType>(
        "rq/concurrent_req", "rr/concurrent_resp", [](const TestMessage& request) {
            TestMessage response;
            response.value = request.value + 1000;
            return response;
        });

    constexpr int client_count = 4;
    constexpr int requests_per_client = 10;
    std::vector<std::shared_ptr<ClientType>> clients;
    for (int i = 0; i < client_count; ++i) {
        ClientType::Options options;
        options.qos = dclcpp::QoS::reliable(10);
        options.pending = 32;
        options.default_timeout = 5s;
        clients.push_back(node->create_client<TestMessagePubSubType, TestMessagePubSubType>(
            "rq/concurrent_req", "rr/concurrent_resp", options));
    }
    dclcpp::Executor executor(context);
    executor.add_node(node);
    DCL_CHECK(wait_spin(
        executor,
        [&] {
            for (const auto& client : clients)
                if (!client->service_is_ready()) return false;
            return true;
        },
        5000ms));

    std::atomic<int> active{client_count};
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    for (int index = 0; index < client_count; ++index) {
        workers.emplace_back([&, index] {
            for (int request_index = 0; request_index < requests_per_client; ++request_index) {
                const int value = index * 100 + request_index;
                try {
                    auto future = clients[index]->async_send_request(TestMessage{value}, 5s);
                    const auto response = future.get();
                    if (response.value != value + 1000) {
                        std::fprintf(
                            stderr, "mismatch client=%d req=%d got=%d expected=%d\n", index,
                            request_index, response.value, value + 1000);
                        failures.fetch_add(1);
                    }
                } catch (const dclcpp::Error& error) {
                    std::fprintf(
                        stderr, "error client=%d req=%d code=%d message=%s\n", index,
                        request_index, static_cast<int>(error.code()), error.what());
                    failures.fetch_add(1);
                }
            }
            active.fetch_sub(1);
        });
    }
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (active.load() > 0 && std::chrono::steady_clock::now() < deadline) {
        executor.spin_once(5ms);
    }
    for (auto& worker : workers) worker.join();
    DCL_CHECK(active.load() == 0);
    DCL_CHECK(failures.load() == 0);
    for (auto& client : clients) client->close();
    server->close();
    executor.close();
    node->close();
}

void test_executor_stop_reset_cycles() {
    dclcpp::Context context;
    auto node = context.create_node("executor_cycles");
    dclcpp::Executor executor(context);
    executor.add_node(node);

    for (int cycle = 0; cycle < 20; ++cycle) {
        std::atomic<bool> started{false};
        std::thread worker([&] {
            started.store(true);
            executor.spin_once(50ms);
        });
        DCL_CHECK(wait_until([&] { return started.load(); }));
        executor.request_stop();
        worker.join();
        DCL_CHECK(executor.is_stopped());
        executor.reset_stop();
        DCL_CHECK(!executor.is_stopped());
    }
    executor.close();
    node->close();
}

void test_endpoint_create_close_stress() {
    dclcpp::Context context;
    auto node = context.create_node("endpoint_stress");
    for (int i = 0; i < 20; ++i) {
        const std::string topic = "rt/endpoint_stress_" + std::to_string(i);
        auto pub = node->create_publisher<TestMessagePubSubType>(
            topic, dclcpp::QoS::reliable(4));
        auto sub = node->create_subscriber<TestMessagePubSubType>(
            topic, dclcpp::QoS::reliable(4));
        TestMessage message;
        message.value = i;
        DCL_CHECK(pub->publish(message));
        pub->close();
        sub->close();
    }
    node->close();
}

}  // namespace

int main() {
    test_concurrent_publish_and_close();
    test_concurrent_client_requests();
    test_executor_stop_reset_cycles();
    test_endpoint_create_close_stress();
    return 0;
}
