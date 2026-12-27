#include "alt_test_message.hpp"
#include "test_message.hpp"
#include "test_support.hpp"

#include <dclcpp/dclcpp.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using testtypes::AltTestMessagePubSubType;
using testtypes::TestMessage;
using testtypes::TestMessagePubSubType;
using testsupport::expect_error;
using testsupport::wait_spin;
using testsupport::wait_until;

namespace {

void test_qos_validation_and_resolution() {
    dclcpp::Context context;
    auto node = context.create_node("qos_node");

    expect_error(dclcpp::ErrorCode::BadParameter, [&] { (void)context.create_node(""); });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] { (void)context.create_node("1bad"); });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] { (void)context.create_node("bad-name"); });

    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        (void)node->create_publisher<TestMessagePubSubType>("", dclcpp::QoS::reliable(1));
    });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        const std::string bad_topic("rt/bad\0name", 11);
        (void)node->create_publisher<TestMessagePubSubType>(bad_topic, dclcpp::QoS::reliable(1));
    });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        const std::string too_long(256, 'a');
        (void)node->create_publisher<TestMessagePubSubType>(too_long, dclcpp::QoS::reliable(1));
    });

    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        (void)node->create_publisher<TestMessagePubSubType>("rt/qos", dclcpp::QoS::reliable(0));
    });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        auto qos = dclcpp::QoS::reliable(10);
        qos.max_samples = -1;
        (void)node->create_publisher<TestMessagePubSubType>("rt/qos", qos);
    });
    expect_error(dclcpp::ErrorCode::InconsistentPolicy, [&] {
        auto qos = dclcpp::QoS::reliable(10);
        qos.max_samples = 5;
        (void)node->create_publisher<TestMessagePubSubType>("rt/qos", qos);
    });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        auto qos = dclcpp::QoS::reliable(10);
        qos.max_blocking_time = -1ms;
        (void)node->create_publisher<TestMessagePubSubType>("rt/qos", qos);
    });

    auto defaults = node->create_publisher<TestMessagePubSubType>(
        "rt/qos_defaults",
        dclcpp::QoS{dclcpp::Reliability::Reliable, dclcpp::Durability::Volatile, 4, 0, 0, 0, 0ns});
    const auto resolved_defaults = defaults->get_qos();
    DCL_CHECK(resolved_defaults.reliability == dclcpp::Reliability::Reliable);
    DCL_CHECK(resolved_defaults.durability == dclcpp::Durability::Volatile);
    DCL_CHECK(resolved_defaults.depth == 4);
    DCL_CHECK(resolved_defaults.max_samples == 128);
    DCL_CHECK(resolved_defaults.max_instances == 1);
    DCL_CHECK(resolved_defaults.max_samples_per_instance == 128);
    DCL_CHECK(resolved_defaults.max_blocking_time == 100ms);

    dclcpp::QoS explicit_qos;
    explicit_qos.reliability = dclcpp::Reliability::BestEffort;
    explicit_qos.durability = dclcpp::Durability::TransientLocal;
    explicit_qos.depth = 3;
    explicit_qos.max_samples = 50;
    explicit_qos.max_instances = 2;
    explicit_qos.max_samples_per_instance = 20;
    explicit_qos.max_blocking_time = 7ms;
    auto explicit_pub =
        node->create_publisher<TestMessagePubSubType>("rt/qos_explicit", explicit_qos);
    const auto resolved_explicit = explicit_pub->get_qos();
    DCL_CHECK(resolved_explicit.reliability == dclcpp::Reliability::BestEffort);
    DCL_CHECK(resolved_explicit.durability == dclcpp::Durability::TransientLocal);
    DCL_CHECK(resolved_explicit.depth == 3);
    DCL_CHECK(resolved_explicit.max_samples == 50);
    DCL_CHECK(resolved_explicit.max_instances == 2);
    DCL_CHECK(resolved_explicit.max_samples_per_instance == 20);
    DCL_CHECK(resolved_explicit.max_blocking_time == 7ms);

    auto typed = node->create_publisher<TestMessagePubSubType>("rt/type_conflict");
    expect_error(dclcpp::ErrorCode::PreconditionNotMet, [&] {
        (void)node->create_publisher<AltTestMessagePubSubType>(
            "rt/type_conflict", dclcpp::QoS::reliable(10));
    });
    expect_error(dclcpp::ErrorCode::PreconditionNotMet, [&] {
        (void)node->create_publisher<AltTestMessagePubSubType>(
            "rt/type_conflict_2", dclcpp::QoS::reliable(10));
    });
}

void test_qos_matching_and_transient_local() {
    dclcpp::Context context;
    auto node = context.create_node("qos_match_node");

    auto best_effort_pub = node->create_publisher<TestMessagePubSubType>(
        "rt/qos_mismatch", dclcpp::QoS::best_effort(10));
    auto reliable_sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/qos_mismatch", dclcpp::QoS::reliable(10));
    (void)wait_until([] { return false; }, 100ms);
    DCL_CHECK(best_effort_pub->get_subscriber_count() == 0);
    DCL_CHECK(reliable_sub->get_publisher_count() == 0);

    auto reliable_pub = node->create_publisher<TestMessagePubSubType>(
        "rt/qos_compatible", dclcpp::QoS::reliable(10));
    auto best_effort_sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/qos_compatible", dclcpp::QoS::best_effort(10));
    DCL_CHECK(wait_until([&] {
        return reliable_pub->get_subscriber_count() > 0 &&
               best_effort_sub->get_publisher_count() > 0;
    }));

    const dclcpp::QoS durable_qos{
        dclcpp::Reliability::Reliable, dclcpp::Durability::TransientLocal, 10, 0, 0, 0, 0ns};
    auto durable_pub =
        node->create_publisher<TestMessagePubSubType>("rt/qos_durable", durable_qos);
    TestMessage historical;
    historical.value = 77;
    DCL_CHECK(durable_pub->publish(historical));

    std::atomic<int> durable_received{0};
    auto durable_sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/qos_durable", durable_qos,
        [&](const TestMessage& message) {
            if (message.value == 77) durable_received.store(message.value);
        });
    dclcpp::Executor executor(context);
    executor.add_node(node);
    DCL_CHECK(wait_spin(
        executor, [&] { return durable_received.load() == 77; }, 3000ms));
    DCL_CHECK(durable_pub->get_subscriber_count() > 0);
    DCL_CHECK(durable_sub->get_publisher_count() > 0);
    executor.close();
}

void test_pub_sub_callbacks_polling_and_errors() {
    dclcpp::Context context;
    auto node = context.create_node("topic_node");
    std::atomic<int> first{0};
    std::atomic<int> second{0};

    auto throwing_sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/topic_callbacks", dclcpp::QoS::reliable(10), [&](const TestMessage& message) {
            if (message.value == -1) throw std::runtime_error("callback failure");
            first.store(message.value);
        });
    auto second_sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/topic_callbacks", dclcpp::QoS::reliable(10),
        [&](const TestMessage& message) { second.store(message.value); });
    auto pub =
        node->create_publisher<TestMessagePubSubType>("rt/topic_callbacks", dclcpp::QoS::reliable(10));
    dclcpp::Executor executor(context);
    executor.add_node(node);
    DCL_CHECK(wait_spin(
        executor,
        [&] {
            return pub->get_subscriber_count() >= 2 && throwing_sub->get_publisher_count() > 0 &&
                   second_sub->get_publisher_count() > 0;
        }));
    TestMessage message;
    message.value = -1;
    DCL_CHECK(pub->publish(message));
    message.value = 42;
    DCL_CHECK(pub->publish(message));
    DCL_CHECK(wait_spin(
        executor, [&] { return first.load() == 42 && second.load() == 42; }, 3000ms));

    auto polling_sub = node->create_subscriber<TestMessagePubSubType>(
        "rt/topic_polling", dclcpp::QoS::reliable(10));
    auto polling_pub = node->create_publisher<TestMessagePubSubType>(
        "rt/topic_polling", dclcpp::QoS::reliable(10));
    DCL_CHECK(wait_spin(executor, [&] {
        return polling_pub->get_subscriber_count() > 0 &&
               polling_sub->get_publisher_count() > 0;
    }));
    TestMessage out;
    DCL_CHECK(!polling_sub->subscribe(out, 0ms));
    DCL_CHECK(!polling_sub->subscribe(out, 30ms));
    message.value = 7;
    DCL_CHECK(polling_pub->publish(message));
    DCL_CHECK(polling_sub->subscribe(out, 1000ms));
    DCL_CHECK(out.value == 7);
    DCL_CHECK(!polling_sub->subscribe(out, 20ms));

    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        (void)throwing_sub->subscribe(out, 0ms);
    });

    polling_pub->close();
    polling_sub->close();
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)polling_pub->publish(message); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)polling_pub->get_topic_name(); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] {
        (void)polling_sub->get_topic_name();
    });
    throwing_sub->close();
    second_sub->close();
    pub->close();
    executor.close();
}

}  // namespace

int main() {
    test_qos_validation_and_resolution();
    test_qos_matching_and_transient_local();
    test_pub_sub_callbacks_polling_and_errors();
    return 0;
}
