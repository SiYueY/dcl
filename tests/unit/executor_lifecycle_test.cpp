#include "test_message.hpp"
#include "test_support.hpp"

#include <dclcpp/dclcpp.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using testtypes::TestMessage;
using testtypes::TestMessagePubSubType;
using testsupport::expect_error;
using testsupport::wait_spin;

namespace {

void test_callback_reentry_errors() {
    dclcpp::Context context;
    auto node = context.create_node("callback_reentry");
    auto executor = std::make_shared<dclcpp::Executor>(context);
    executor->add_node(node);

    std::atomic<int> checks{0};
    std::atomic<int> callback_failures{0};
    TestMessage polling_out;
    auto polling_sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/callback_polling", dclcpp::QoS::reliable(10));
    auto client = node->create_client<TestMessagePubSubType, TestMessagePubSubType>(
        "rq/callback_reentry_req", "rr/callback_reentry_resp");
    auto pending = client->async_send_request(TestMessage{1}, 5s);

    auto callback_sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/callback_reentry", dclcpp::QoS::reliable(10),
        [&](const TestMessage&) {
            auto record = [&](dclcpp::ErrorCode expected, const std::function<void()>& fn) {
                try {
                    fn();
                    callback_failures.fetch_add(1);
                } catch (const dclcpp::Error& error) {
                    if (error.code() != expected) callback_failures.fetch_add(1);
                }
                checks.fetch_add(1);
            };
            record(dclcpp::ErrorCode::IllegalOperation, [&] { executor->spin_once(0ms); });
            record(dclcpp::ErrorCode::IllegalOperation, [&] { executor->add_node(node); });
            record(dclcpp::ErrorCode::IllegalOperation, [&] { executor->remove_node(node); });
            record(dclcpp::ErrorCode::IllegalOperation, [&] { executor->reset_stop(); });
            record(dclcpp::ErrorCode::IllegalOperation, [&] { executor->close(); });
            record(dclcpp::ErrorCode::IllegalOperation, [&] { context.shutdown(); });
            record(dclcpp::ErrorCode::IllegalOperation, [&] { node->close(); });
            record(dclcpp::ErrorCode::IllegalOperation, [&] {
                (void)node->create_publisher<TestMessagePubSubType>(
                    "rt/from_callback", dclcpp::QoS::reliable(1));
            });
            record(dclcpp::ErrorCode::IllegalOperation, [&] { (void)client->wait_for_service(0ms); });
            record(dclcpp::ErrorCode::IllegalOperation, [&] {
                (void)polling_sub->subscribe(polling_out, 1ms);
            });
            record(dclcpp::ErrorCode::IllegalOperation, [&] { (void)pending.get(); });
            record(dclcpp::ErrorCode::IllegalOperation, [&] { (void)pending.wait_for(1ms); });
        });
    auto pub = node->create_publisher<TestMessagePubSubType>(
        "rt/callback_reentry", dclcpp::QoS::reliable(10));
    DCL_CHECK(wait_spin(
        *executor,
        [&] { return pub->get_subscriber_count() > 0 && callback_sub->get_publisher_count() > 0; }));
    pub->publish(TestMessage{1});
    DCL_CHECK(wait_spin(*executor, [&] { return checks.load() == 12; }, 3000ms));
    DCL_CHECK(callback_failures.load() == 0);

    pending.cancel();
    pub->close();
    callback_sub->close();
    polling_sub->close();
    client->close();
    executor->close();
    node->close();
}

void test_executor_owner_stop_reset_and_close() {
    dclcpp::Context context;
    auto node = context.create_node("executor_modes");
    dclcpp::Executor executor(context);
    executor.add_node(node);

    expect_error(dclcpp::ErrorCode::BadParameter, [&] { executor.spin_once(-1ms); });
    executor.spin_once(0ms);

    std::atomic<bool> callback_ran{false};
    auto barrier_sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/executor_barrier", dclcpp::QoS::reliable(10),
        [&](const TestMessage&) { callback_ran.store(true); });
    auto barrier_pub = node->create_publisher<TestMessagePubSubType>(
        "rt/executor_barrier", dclcpp::QoS::reliable(10));
    DCL_CHECK(testsupport::wait_until(
        [&] { return barrier_pub->get_subscriber_count() > 0; }));
    barrier_pub->publish(TestMessage{1});

    std::atomic<int> spin_error{0};
    std::thread spinner([&] {
        try {
            executor.spin();
        } catch (const dclcpp::Error&) {
            spin_error.store(1);
        }
    });
    DCL_CHECK(testsupport::wait_until([&] { return callback_ran.load(); }, 3000ms));
    expect_error(dclcpp::ErrorCode::PreconditionNotMet, [&] { executor.spin_once(0ms); });
    expect_error(dclcpp::ErrorCode::PreconditionNotMet, [&] { executor.reset_stop(); });
    expect_error(dclcpp::ErrorCode::PreconditionNotMet, [&] { executor.close(); });
    expect_error(dclcpp::ErrorCode::PreconditionNotMet, [&] {
        (void)node->create_publisher<TestMessagePubSubType>(
            "rt/busy_topology", dclcpp::QoS::reliable(1));
    });
    executor.request_stop();
    spinner.join();
    DCL_CHECK(spin_error.load() == 0);
    DCL_CHECK(executor.is_stopped());
    executor.spin_once(0ms);
    executor.reset_stop();
    DCL_CHECK(!executor.is_stopped());
    barrier_pub->close();
    barrier_sub->close();
    executor.close();
    DCL_CHECK(executor.is_closed());
    executor.close();
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { executor.spin_once(0ms); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { executor.add_node(node); });
    node->close();
}

void test_executor_attachment_and_context_isolation() {
    dclcpp::Context::Options options_a;
    options_a.domain_id = 31;
    dclcpp::Context::Options options_b;
    options_b.domain_id = 32;
    dclcpp::Context context_a(options_a);
    dclcpp::Context context_b(options_b);
    auto node_a = context_a.create_node("node_a");
    auto node_b = context_b.create_node("node_b");
    dclcpp::Executor executor_a(context_a);
    dclcpp::Executor executor_b(context_b);

    executor_a.add_node(node_a);
    expect_error(dclcpp::ErrorCode::BadParameter, [&] { (void)executor_a.add_node(node_a); });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] { (void)executor_a.add_node(node_b); });
    expect_error(dclcpp::ErrorCode::PreconditionNotMet, [&] {
        executor_a.remove_node(node_b);
    });
    executor_a.remove_node(node_a);
    expect_error(dclcpp::ErrorCode::PreconditionNotMet, [&] {
        executor_a.remove_node(node_a);
    });

    auto pub = node_a->create_publisher<TestMessagePubSubType>(
        "rt/domain_isolation", dclcpp::QoS::reliable(10));
    auto sub = node_b->create_subscriber<TestMessagePubSubType>(
        "rt/domain_isolation", dclcpp::QoS::reliable(10));
    (void)testsupport::wait_until([] { return false; }, 150ms);
    DCL_CHECK(pub->get_subscriber_count() == 0);
    DCL_CHECK(sub->get_publisher_count() == 0);
    pub->close();
    sub->close();
    executor_a.close();
    executor_b.close();
    node_a->close();
    node_b->close();
}

void test_close_and_context_shutdown_semantics() {
    expect_error(dclcpp::ErrorCode::BadParameter, [] {
        dclcpp::Context::Options options;
        options.domain_id = 233;
        dclcpp::Context context(options);
    });
    expect_error(dclcpp::ErrorCode::BadParameter, [] {
        dclcpp::Context::Options options;
        options.xml_path = "/tmp/dclcpp-missing-profile.xml";
        dclcpp::Context context(options);
    });

    dclcpp::Context context;
    auto node = context.create_node("close_semantics");
    auto pub = node->create_publisher<TestMessagePubSubType>(
        "rt/close_semantics", dclcpp::QoS::reliable(10));
    auto sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/close_semantics", dclcpp::QoS::reliable(10));
    node->close();
    node->close();
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] {
        (void)node->create_publisher<TestMessagePubSubType>(
            "rt/after_node_close", dclcpp::QoS::reliable(1));
    });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)pub->get_topic_name(); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)sub->get_topic_name(); });
    pub->close();
    sub->close();

    auto node2 = context.create_node("shutdown_node");
    auto pub2 = node2->create_publisher<TestMessagePubSubType>(
        "rt/shutdown_semantics", dclcpp::QoS::reliable(10));
    context.shutdown();
    DCL_CHECK(context.is_shutdown());
    context.shutdown();
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)context.create_node("late"); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)pub2->publish(TestMessage{1}); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)pub2->get_topic_name(); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { pub2->close(); });
    node2->close();
}

}  // namespace

int main() {
    test_callback_reentry_errors();
    test_executor_owner_stop_reset_and_close();
    test_executor_attachment_and_context_isolation();
    test_close_and_context_shutdown_semantics();
    return 0;
}
