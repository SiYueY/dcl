#include "support/test_message.hpp"
#include "support/assertions.hpp"

#include <dclcpp/dclcpp.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using testtypes::TestMessage;
using testtypes::TestMessagePubSubType;

namespace {

void expect_error(dclcpp::ErrorCode code, const std::function<void()>& fn) {
    try {
        fn();
    } catch (const dclcpp::Error& e) {
        if (e.code() != code) {
            std::fprintf(
                stderr, "unexpected error code %d wanted %d: %s\n", static_cast<int>(e.code()),
                static_cast<int>(code), e.what());
            std::abort();
        }
        return;
    }
    std::fprintf(stderr, "expected dclcpp::Error not thrown\n");
    std::abort();
}

void test_qos_and_lifecycle() {
    expect_error(dclcpp::ErrorCode::BadParameter, [] {
        dclcpp::Context::Options bad;
        bad.domain_id = 233;
        dclcpp::Context ctx(bad);
    });
    dclcpp::Context ctx;
    DCL_CHECK(!ctx.is_shutdown());
    expect_error(dclcpp::ErrorCode::BadParameter, [&] { (void)ctx.create_node(""); });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] { (void)ctx.create_node("bad-name"); });
    auto node = ctx.create_node("controller");
    DCL_CHECK(node->get_name() == "controller");
    auto pub =
        node->create_publisher<TestMessagePubSubType>("rt/test_qos", dclcpp::QoS::reliable(10));
    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        (void)node->create_publisher<TestMessagePubSubType>("rt/bad", dclcpp::QoS::reliable(0));
    });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        auto q = dclcpp::QoS::reliable(10);
        q.max_samples = -1;
        (void)node->create_publisher<TestMessagePubSubType>("rt/bad2", q);
    });
    pub->close();
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)pub->get_subscriber_count(); });
    pub->close();
    node->close();
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] {
        (void)node->create_publisher<TestMessagePubSubType>(
            "rt/after_close", dclcpp::QoS::reliable(10));
    });
    ctx.shutdown();
    DCL_CHECK(ctx.is_shutdown());
    ctx.shutdown();
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)ctx.create_node("late"); });
}

void test_pub_sub() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("pubsub");
    int received = 0;
    auto sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/test_pubsub", dclcpp::QoS::reliable(10),
        [&](const TestMessage& msg) { received = msg.value; });
    auto pub =
        node->create_publisher<TestMessagePubSubType>("rt/test_pubsub", dclcpp::QoS::reliable(10));
    dclcpp::Executor exec(ctx);
    exec.add_node(node);
    for (int i = 0; i < 300 && pub->get_subscriber_count() == 0; ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(pub->get_subscriber_count() > 0);
    DCL_CHECK(sub->get_publisher_count() > 0);
    TestMessage msg;
    msg.value = 42;
    pub->publish(msg);
    for (int i = 0; i < 100 && received == 0; ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(received == 42);
    exec.close();
    sub->close();
    pub->close();
    ctx.shutdown();
}

void test_client_server() {
    dclcpp::Context ctx;
    auto server_node = ctx.create_node("server");
    auto client_node = ctx.create_node("client");
    auto server = server_node->create_server<TestMessagePubSubType, TestMessagePubSubType>(
        "rq/test_request", "rr/test_response", [](const TestMessage& req) {
            TestMessage resp;
            resp.value = req.value + 1;
            return resp;
        });
    auto client = client_node->create_client<TestMessagePubSubType, TestMessagePubSubType>(
        "rq/test_request", "rr/test_response");
    dclcpp::Executor exec(ctx);
    exec.add_node(server_node);
    exec.add_node(client_node);
    bool matched = false;
    for (int i = 0; i < 300 && !matched; ++i) {
        exec.spin_once(10ms);
        matched = client->wait_for_service(0ms);
    }
    DCL_CHECK(matched);
    TestMessage req;
    req.value = 99;
    auto future = client->async_send_request(req, 2s);
    for (int i = 0; i < 500 && !future.done(); ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(future.done());
    DCL_CHECK(future.state() == dclcpp::RequestState::Succeeded);
    DCL_CHECK(future.get().value == 100);
    exec.close();
    server->close();
    client->close();
    ctx.shutdown();
}

void test_timeout_future() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("timeout_node");
    auto client = node->create_client<TestMessagePubSubType, TestMessagePubSubType>(
        "rq/no_server", "rr/no_response");
    dclcpp::Executor exec(ctx);
    exec.add_node(node);
    TestMessage req;
    req.value = 1;
    auto future = client->async_send_request(req, 30ms);
    for (int i = 0; i < 100 && !future.done(); ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(future.done());
    DCL_CHECK(future.state() == dclcpp::RequestState::TimedOut);
    expect_error(dclcpp::ErrorCode::Timeout, [&] { (void)future.get(); });
    exec.close();
    ctx.shutdown();
}

void test_cancel_and_stop() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("cancel_node");
    auto client = node->create_client<TestMessagePubSubType, TestMessagePubSubType>(
        "rq/cancel_request", "rr/cancel_response");
    dclcpp::Executor exec(ctx);
    exec.add_node(node);
    TestMessage req;
    req.value = 7;
    auto cancelled = client->async_send_request(req, dclcpp::Duration(std::chrono::seconds(5)));
    DCL_CHECK(cancelled.cancel());
    DCL_CHECK(cancelled.state() == dclcpp::RequestState::Cancelled);
    expect_error(dclcpp::ErrorCode::Cancelled, [&] { (void)cancelled.get(); });
    auto stopped = client->async_send_request(req, dclcpp::Duration(std::chrono::seconds(5)));
    exec.request_stop();
    DCL_CHECK(exec.is_stopped());
    DCL_CHECK(stopped.done());
    DCL_CHECK(stopped.state() == dclcpp::RequestState::Stopped);
    expect_error(dclcpp::ErrorCode::NotEnabled, [&] { (void)stopped.get(); });
    exec.reset_stop();
    DCL_CHECK(!exec.is_stopped());
    exec.close();
    ctx.shutdown();
}

void test_subscriber_polling() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("polling_node");
    auto sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/test_polling", dclcpp::QoS::reliable(10));
    auto pub =
        node->create_publisher<TestMessagePubSubType>("rt/test_polling", dclcpp::QoS::reliable(10));
    for (int i = 0;
         i < 400 && (pub->get_subscriber_count() == 0 || sub->get_publisher_count() == 0); ++i) {
        std::this_thread::sleep_for(5ms);
    }
    DCL_CHECK(pub->get_subscriber_count() > 0);
    DCL_CHECK(sub->get_publisher_count() > 0);

    TestMessage out;
    DCL_CHECK(!sub->subscribe(out));
    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        (void)sub->subscribe(out, std::chrono::milliseconds(-1));
    });

    TestMessage msg;
    msg.value = 17;
    pub->publish(msg);
    bool got = false;
    for (int i = 0; i < 100 && !got; ++i) {
        got = sub->subscribe(out, 10ms);
    }
    DCL_CHECK(got);
    DCL_CHECK(out.value == 17);
    DCL_CHECK(!sub->subscribe(out));

    std::thread delayed_publisher([&] {
        std::this_thread::sleep_for(30ms);
        TestMessage delayed;
        delayed.value = 77;
        pub->publish(delayed);
    });
    got = sub->subscribe(out, 2s);
    delayed_publisher.join();
    DCL_CHECK(got);
    DCL_CHECK(out.value == 77);

    DCL_CHECK(!sub->subscribe(out, 20ms));

    auto callback_sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/test_callback_mode", dclcpp::QoS::reliable(10), [](const TestMessage&) {});
    expect_error(dclcpp::ErrorCode::BadParameter, [&] { (void)callback_sub->subscribe(out); });

    callback_sub->close();
    sub->close();
    pub->close();
    ctx.shutdown();
}

void test_executor_skips_polling_subscriber() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("mixed_node");
    int received = 0;
    auto callback_sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/test_mixed", dclcpp::QoS::reliable(10),
        [&](const TestMessage& msg) { received = msg.value; });
    auto polling_sub =
        node->create_subscriber<TestMessagePubSubType>("rt/test_mixed", dclcpp::QoS::reliable(10));
    auto pub =
        node->create_publisher<TestMessagePubSubType>("rt/test_mixed", dclcpp::QoS::reliable(10));
    dclcpp::Executor exec(ctx);
    exec.add_node(node);
    for (int i = 0; i < 300 && pub->get_subscriber_count() == 0; ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(pub->get_subscriber_count() > 0);
    TestMessage msg;
    msg.value = 123;
    pub->publish(msg);
    for (int i = 0; i < 100 && received != 123; ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(received == 123);
    TestMessage out;
    DCL_CHECK(polling_sub->subscribe(out, 200ms));
    DCL_CHECK(out.value == 123);
    exec.close();
    callback_sub->close();
    polling_sub->close();
    pub->close();
    ctx.shutdown();
}

void test_executor_schedule_refresh() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("refresh_node");
    dclcpp::Executor exec(ctx);
    exec.add_node(node);
    for (int i = 0; i < 5; ++i) exec.spin_once(0ms);

    int received = 0;
    auto sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/test_refresh", dclcpp::QoS::reliable(10),
        [&](const TestMessage& msg) { received = msg.value; });
    auto pub =
        node->create_publisher<TestMessagePubSubType>("rt/test_refresh", dclcpp::QoS::reliable(10));
    for (int i = 0; i < 300 && pub->get_subscriber_count() == 0; ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(pub->get_subscriber_count() > 0);
    TestMessage msg;
    msg.value = 9;
    pub->publish(msg);
    for (int i = 0; i < 100 && received == 0; ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(received == 9);

    sub->close();
    exec.spin_once(0ms);
    exec.spin_once(10ms);
    exec.close();
    pub->close();
    ctx.shutdown();
}

void test_executor_batch_messages() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("batch_node");
    std::vector<int32_t> received;
    auto sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/test_batch", dclcpp::QoS::reliable(64),
        [&](const TestMessage& msg) { received.push_back(msg.value); });
    auto pub =
        node->create_publisher<TestMessagePubSubType>("rt/test_batch", dclcpp::QoS::reliable(64));
    dclcpp::Executor exec(ctx);
    exec.add_node(node);
    for (int i = 0; i < 300 && pub->get_subscriber_count() == 0; ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(pub->get_subscriber_count() > 0);
    for (int32_t i = 0; i < 40; ++i) {
        TestMessage msg;
        msg.value = i;
        pub->publish(msg);
    }
    for (int i = 0; i < 300 && received.size() < 40; ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(received.size() == 40);
    for (int32_t i = 0; i < 40; ++i) {
        DCL_CHECK(received[static_cast<std::size_t>(i)] == i);
    }
    exec.close();
    sub->close();
    pub->close();
    ctx.shutdown();
}

void test_executor_deadline_wake() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("deadline_wake_node");
    auto client = node->create_client<TestMessagePubSubType, TestMessagePubSubType>(
        "rq/deadline_wake", "rr/deadline_response");
    dclcpp::Executor exec(ctx);
    exec.add_node(node);
    std::thread spin_thread([&] { exec.spin(); });
    TestMessage req;
    req.value = 1;
    auto future = client->async_send_request(req, 40ms);
    for (int i = 0; i < 300 && !future.done(); ++i) {
        std::this_thread::sleep_for(1ms);
    }
    DCL_CHECK(future.done());
    DCL_CHECK(future.state() == dclcpp::RequestState::TimedOut);
    exec.request_stop();
    spin_thread.join();
    exec.close();
    ctx.shutdown();
}

void test_ros2_queries() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("query_node");
    DCL_CHECK(node->get_name() == "query_node");

    dclcpp::QoS qos = dclcpp::QoS::reliable(7);
    qos.max_samples = 64;
    qos.max_instances = 1;
    qos.max_samples_per_instance = 64;
    qos.max_blocking_time = 250ms;

    auto pub = node->create_publisher<TestMessagePubSubType>("rt/query_pub", qos);
    auto sub = node->create_subscriber<TestMessagePubSubType>("rt/query_sub", qos);
    DCL_CHECK(pub->get_topic_name() == "rt/query_pub");
    DCL_CHECK(sub->get_topic_name() == "rt/query_sub");
    DCL_CHECK(pub->get_subscriber_count() == 0);
    DCL_CHECK(sub->get_publisher_count() == 0);

    const auto actual_pub = pub->get_qos();
    const auto actual_sub = sub->get_qos();
    DCL_CHECK(actual_pub.reliability == dclcpp::Reliability::Reliable);
    DCL_CHECK(actual_pub.durability == dclcpp::Durability::Volatile);
    DCL_CHECK(actual_pub.depth == 7);
    DCL_CHECK(actual_pub.max_samples == 64);
    DCL_CHECK(actual_pub.max_instances == 1);
    DCL_CHECK(actual_pub.max_samples_per_instance == 64);
    DCL_CHECK(actual_pub.max_blocking_time == 250ms);
    DCL_CHECK(actual_sub.depth == 7);
    DCL_CHECK(actual_sub.max_samples == 64);
    DCL_CHECK(actual_sub.max_blocking_time == 250ms);

    pub->close();
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)pub->get_subscriber_count(); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)pub->get_qos(); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)pub->get_topic_name(); });
    sub->close();
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)sub->get_publisher_count(); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)sub->get_qos(); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)sub->get_topic_name(); });
    ctx.shutdown();
}

void test_service_queries() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("service_query_node");
    auto client = node->create_client<TestMessagePubSubType, TestMessagePubSubType>(
        "rq/query_request", "rr/query_response");
    DCL_CHECK(client->get_request_topic_name() == "rq/query_request");
    DCL_CHECK(client->get_response_topic_name() == "rr/query_response");
    DCL_CHECK(!client->service_is_ready());

    auto server = node->create_server<TestMessagePubSubType, TestMessagePubSubType>(
        "rq/query_request", "rr/query_response", [](const TestMessage& req) {
            TestMessage resp;
            resp.value = req.value;
            return resp;
        });
    DCL_CHECK(server->get_request_topic_name() == "rq/query_request");
    DCL_CHECK(server->get_response_topic_name() == "rr/query_response");
    bool ready = false;
    for (int i = 0; i < 400 && !ready; ++i) {
        ready = client->service_is_ready();
        if (!ready) std::this_thread::sleep_for(5ms);
    }
    DCL_CHECK(ready);

    server->close();
    expect_error(
        dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)server->get_request_topic_name(); });
    expect_error(
        dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)server->get_response_topic_name(); });
    client->close();
    expect_error(
        dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)client->get_request_topic_name(); });
    expect_error(
        dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)client->get_response_topic_name(); });
    ctx.shutdown();
}

void test_raii_endpoint_lifetime() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("raii_node");
    auto sub =
        node->create_subscriber<TestMessagePubSubType>("rt/raii_auto", dclcpp::QoS::reliable(10));
    auto pub =
        node->create_publisher<TestMessagePubSubType>("rt/raii_auto", dclcpp::QoS::reliable(10));
    for (int i = 0; i < 400 && sub->get_publisher_count() == 0; ++i) {
        std::this_thread::sleep_for(5ms);
    }
    DCL_CHECK(sub->get_publisher_count() > 0);
    pub.reset();
    for (int i = 0; i < 400 && sub->get_publisher_count() != 0; ++i) {
        std::this_thread::sleep_for(5ms);
    }
    DCL_CHECK(sub->get_publisher_count() == 0);
    sub.reset();
    ctx.shutdown();
}

void test_raii_node_handle_lifetime() {
    dclcpp::Context ctx;
    std::shared_ptr<dclcpp::Subscriber<TestMessagePubSubType>> sub;
    {
        auto node = ctx.create_node("raii_owner_node");
        sub = node->create_subscriber<TestMessagePubSubType>(
            "rt/raii_owner", dclcpp::QoS::reliable(10));
        DCL_CHECK(sub->get_topic_name() == "rt/raii_owner");
    }
    DCL_CHECK(sub->get_topic_name() == "rt/raii_owner");
    DCL_CHECK(sub->get_publisher_count() == 0);
    sub.reset();
    ctx.shutdown();
}

void test_raii_context_lifetime() {
    std::shared_ptr<dclcpp::Publisher<TestMessagePubSubType>> pub;
    {
        dclcpp::Context ctx;
        auto node = ctx.create_node("raii_ctx_node");
        pub =
            node->create_publisher<TestMessagePubSubType>("rt/raii_ctx", dclcpp::QoS::reliable(10));
        DCL_CHECK(pub->get_topic_name() == "rt/raii_ctx");
    }
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)pub->get_subscriber_count(); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)pub->get_topic_name(); });
    pub.reset();
}

void test_raii_with_executor() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("raii_exec_node");
    std::atomic<int> received{0};
    auto sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/raii_exec", dclcpp::QoS::reliable(10), [&](const TestMessage&) { ++received; });
    auto pub =
        node->create_publisher<TestMessagePubSubType>("rt/raii_exec", dclcpp::QoS::reliable(10));
    dclcpp::Executor exec(ctx);
    exec.add_node(node);
    for (int i = 0; i < 300 && pub->get_subscriber_count() == 0; ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(pub->get_subscriber_count() > 0);
    TestMessage msg;
    msg.value = 5;
    pub->publish(msg);
    for (int i = 0; i < 100 && received.load() == 0; ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(received.load() == 1);
    pub.reset();
    for (int i = 0; i < 400 && sub->get_publisher_count() != 0; ++i) {
        std::this_thread::sleep_for(5ms);
    }
    DCL_CHECK(sub->get_publisher_count() == 0);
    sub.reset();
    exec.spin_once(0ms);
    exec.close();
    ctx.shutdown();
}

void test_raii_during_spin_thread() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("raii_spin_node");
    std::atomic<int> received{0};
    auto sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/raii_spin", dclcpp::QoS::reliable(10), [&](const TestMessage&) { ++received; });
    auto pub =
        node->create_publisher<TestMessagePubSubType>("rt/raii_spin", dclcpp::QoS::reliable(10));
    dclcpp::Executor exec(ctx);
    exec.add_node(node);
    std::thread spin_thread([&] { exec.spin(); });
    for (int i = 0; i < 400 && pub->get_subscriber_count() == 0; ++i) {
        std::this_thread::sleep_for(5ms);
    }
    DCL_CHECK(pub->get_subscriber_count() > 0);
    TestMessage msg;
    msg.value = 8;
    pub->publish(msg);
    for (int i = 0; i < 400 && received.load() == 0; ++i) {
        std::this_thread::sleep_for(5ms);
    }
    DCL_CHECK(received.load() == 1);
    sub.reset();
    exec.request_stop();
    spin_thread.join();
    for (int i = 0; i < 400 && pub->get_subscriber_count() != 0; ++i) {
        std::this_thread::sleep_for(5ms);
    }
    DCL_CHECK(pub->get_subscriber_count() == 0);
    pub.reset();
    exec.close();
    ctx.shutdown();
}

void test_raii_drop_in_callback() {
    dclcpp::Context ctx;
    auto node = ctx.create_node("raii_callback_node");
    int received = 0;
    std::shared_ptr<dclcpp::Publisher<TestMessagePubSubType>> pub;
    auto sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/raii_callback", dclcpp::QoS::reliable(10), [&](const TestMessage&) {
            ++received;
            pub.reset();
        });
    pub = node->create_publisher<TestMessagePubSubType>(
        "rt/raii_callback", dclcpp::QoS::reliable(10));
    dclcpp::Executor exec(ctx);
    exec.add_node(node);
    for (int i = 0; i < 300 && pub->get_subscriber_count() == 0; ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(pub->get_subscriber_count() > 0);
    TestMessage msg;
    msg.value = 11;
    pub->publish(msg);
    for (int i = 0; i < 100 && received == 0; ++i) {
        exec.spin_once(10ms);
    }
    DCL_CHECK(received == 1);
    DCL_CHECK(!pub);
    for (int i = 0; i < 400 && sub->get_publisher_count() != 0; ++i) {
        std::this_thread::sleep_for(5ms);
    }
    DCL_CHECK(sub->get_publisher_count() == 0);
    sub.reset();
    exec.spin_once(0ms);
    exec.close();
    ctx.shutdown();
}

}  // namespace

int main() {
    test_qos_and_lifecycle();
    test_pub_sub();
    test_client_server();
    test_timeout_future();
    test_cancel_and_stop();
    test_subscriber_polling();
    test_executor_skips_polling_subscriber();
    test_executor_schedule_refresh();
    test_executor_batch_messages();
    test_executor_deadline_wake();
    test_ros2_queries();
    test_service_queries();
    test_raii_endpoint_lifetime();
    test_raii_node_handle_lifetime();
    test_raii_context_lifetime();
    test_raii_with_executor();
    test_raii_during_spin_thread();
    test_raii_drop_in_callback();
    std::puts("PASS runtime_test");
    return 0;
}
