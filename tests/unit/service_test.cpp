#include "test_message.hpp"
#include "test_support.hpp"

#include <dclcpp/dclcpp.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace std::chrono_literals;
using testtypes::TestMessage;
using testtypes::TestMessagePubSubType;
using testsupport::expect_error;
using testsupport::wait_spin;
using testsupport::wait_until;

namespace {

using ClientType = dclcpp::Client<TestMessagePubSubType, TestMessagePubSubType>;
using ServerType = dclcpp::Server<TestMessagePubSubType, TestMessagePubSubType>;

std::shared_ptr<ClientType> make_client(
    const std::shared_ptr<dclcpp::Node>& node, const std::string& request_topic,
    const std::string& response_topic, std::size_t pending = 8,
    dclcpp::Duration default_timeout = std::chrono::seconds(1)) {
    ClientType::Options options;
    options.qos = dclcpp::QoS::reliable(10);
    options.pending = pending;
    options.default_timeout = default_timeout;
    return node->create_client<TestMessagePubSubType, TestMessagePubSubType>(
        request_topic, response_topic, options);
}

void test_multiple_clients_and_payloads() {
    dclcpp::Context context;
    auto node = context.create_node("service_multi");
    auto server = node->create_server<TestMessagePubSubType, TestMessagePubSubType>(
        "rq/service_multi_req", "rr/service_multi_resp", [](const TestMessage& request) {
            TestMessage response;
            response.value = request.value * 2 + 1;
            return response;
        });
    auto client_a = make_client(node, "rq/service_multi_req", "rr/service_multi_resp", 8);
    auto client_b = make_client(node, "rq/service_multi_req", "rr/service_multi_resp", 8);
    DCL_CHECK(server->get_request_topic_name() == "rq/service_multi_req");
    DCL_CHECK(server->get_response_topic_name() == "rr/service_multi_resp");
    DCL_CHECK(client_a->get_request_topic_name() == "rq/service_multi_req");
    DCL_CHECK(client_a->get_response_topic_name() == "rr/service_multi_resp");

    dclcpp::Executor executor(context);
    executor.add_node(node);
    DCL_CHECK(wait_spin(
        executor,
        [&] {
            return client_a->service_is_ready() && client_b->service_is_ready();
        },
        3000ms));
    DCL_CHECK(client_a->wait_for_service(0ms));

    std::vector<dclcpp::ResponseFuture<TestMessage>> futures;
    for (int value = 0; value < 4; ++value) {
        futures.push_back(client_a->async_send_request(TestMessage{value}));
        futures.push_back(client_b->async_send_request(TestMessage{value + 100}));
    }
    DCL_CHECK(wait_spin(
        executor, [&] {
            for (const auto& future : futures)
                if (!future.done()) return false;
            return true;
        }));
    for (int value = 0; value < 4; ++value) {
        DCL_CHECK(futures[value * 2].get().value == value * 2 + 1);
        DCL_CHECK(futures[value * 2 + 1].get().value == (value + 100) * 2 + 1);
    }
    client_a->close();
    client_b->close();
    server->close();
    executor.close();
}

void test_pending_capacity_timeout_and_cancel() {
    dclcpp::Context context;
    auto node = context.create_node("service_pending");
    auto client = make_client(
        node, "rq/service_pending_req", "rr/service_pending_resp", 2, 40ms);
    dclcpp::Executor executor(context);
    executor.add_node(node);

    DCL_CHECK(!client->wait_for_service(20ms));
    auto first = client->async_send_request(TestMessage{1});
    auto second = client->async_send_request(TestMessage{2}, 30ms);
    expect_error(dclcpp::ErrorCode::OutOfResources, [&] {
        (void)client->async_send_request(TestMessage{3});
    });
    DCL_CHECK(wait_spin(
        executor, [&] { return first.done() && second.done(); }, 3000ms));
    DCL_CHECK(first.state() == dclcpp::RequestState::TimedOut);
    DCL_CHECK(second.state() == dclcpp::RequestState::TimedOut);
    expect_error(dclcpp::ErrorCode::Timeout, [&] { (void)first.get(); });
    expect_error(dclcpp::ErrorCode::Timeout, [&] { (void)second.get(); });

    auto reusable = client->async_send_request(TestMessage{4}, 5s);
    DCL_CHECK(reusable.state() == dclcpp::RequestState::Pending);
    DCL_CHECK(reusable.cancel());
    DCL_CHECK(!reusable.cancel());
    DCL_CHECK(reusable.state() == dclcpp::RequestState::Cancelled);
    expect_error(dclcpp::ErrorCode::Cancelled, [&] { (void)reusable.get(); });

    auto after_cancel = client->async_send_request(TestMessage{5}, 5s);
    DCL_CHECK(after_cancel.cancel());
    expect_error(dclcpp::ErrorCode::Cancelled, [&] { (void)after_cancel.get(); });
    client->close();
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)client->service_is_ready(); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] { (void)client->wait_for_service(0ms); });
    expect_error(dclcpp::ErrorCode::AlreadyDeleted, [&] {
        (void)client->async_send_request(TestMessage{6});
    });
    client->close();
    executor.close();
}

void test_handler_exception_and_server_validation() {
    dclcpp::Context context;
    auto node = context.create_node("service_errors");

    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        (void)node->create_server<TestMessagePubSubType, TestMessagePubSubType>(
            "rq/same", "rq/same", [](const TestMessage& request) { return request; });
    });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        std::function<TestMessage(const TestMessage&)> empty;
        (void)node->create_server<TestMessagePubSubType, TestMessagePubSubType>(
            "rq/empty", "rr/empty", empty);
    });
    expect_error(dclcpp::ErrorCode::InconsistentPolicy, [&] {
        (void)node->create_server<TestMessagePubSubType, TestMessagePubSubType>(
            "rq/best", "rr/best", [](const TestMessage& request) { return request; },
            dclcpp::QoS::best_effort(10));
    });
    dclcpp::QoS durable;
    durable.durability = dclcpp::Durability::TransientLocal;
    expect_error(dclcpp::ErrorCode::InconsistentPolicy, [&] {
        (void)node->create_server<TestMessagePubSubType, TestMessagePubSubType>(
            "rq/durable", "rr/durable", [](const TestMessage& request) { return request; },
            durable);
    });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        (void)make_client(node, "rq/same", "rq/same");
    });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        (void)make_client(node, "rq/bad_pending", "rr/bad_pending", 0);
    });
    expect_error(dclcpp::ErrorCode::BadParameter, [&] {
        (void)make_client(node, "rq/bad_timeout", "rr/bad_timeout", 8, 0ms);
    });

    auto server = node->create_server<TestMessagePubSubType, TestMessagePubSubType>(
        "rq/handler_error_req", "rr/handler_error_resp", [](const TestMessage& request) {
            if (request.value < 0) throw std::runtime_error("handler failure");
            TestMessage response;
            response.value = request.value + 1;
            return response;
        });
    auto client = make_client(node, "rq/handler_error_req", "rr/handler_error_resp", 4, 1s);
    dclcpp::Executor executor(context);
    executor.add_node(node);
    DCL_CHECK(wait_spin(executor, [&] { return client->service_is_ready(); }));
    auto failing = client->async_send_request(TestMessage{-1}, 50ms);
    DCL_CHECK(wait_spin(executor, [&] { return failing.done(); }));
    DCL_CHECK(failing.state() == dclcpp::RequestState::TimedOut);
    expect_error(dclcpp::ErrorCode::Timeout, [&] { (void)failing.get(); });

    auto healthy = client->async_send_request(TestMessage{10}, 1s);
    DCL_CHECK(wait_spin(executor, [&] { return healthy.done(); }));
    DCL_CHECK(healthy.state() == dclcpp::RequestState::Succeeded);
    DCL_CHECK(healthy.get().value == 11);

    client->close();
    server->close();
    executor.close();
}

void test_stop_and_remove_terminalize_pending() {
    dclcpp::Context context;
    auto node = context.create_node("service_stop");
    auto client = make_client(node, "rq/service_stop_req", "rr/service_stop_resp", 4, 5s);
    dclcpp::Executor executor(context);
    executor.add_node(node);

    auto stopped = client->async_send_request(TestMessage{1});
    executor.request_stop();
    DCL_CHECK(stopped.state() == dclcpp::RequestState::Stopped);
    expect_error(dclcpp::ErrorCode::NotEnabled, [&] { (void)stopped.get(); });
    expect_error(dclcpp::ErrorCode::NotEnabled, [&] {
        (void)client->async_send_request(TestMessage{2});
    });
    executor.reset_stop();
    DCL_CHECK(!executor.is_stopped());

    auto removed = client->async_send_request(TestMessage{3}, 5s);
    executor.remove_node(node);
    DCL_CHECK(removed.state() == dclcpp::RequestState::Cancelled);
    expect_error(dclcpp::ErrorCode::Cancelled, [&] { (void)removed.get(); });
    client->close();
    executor.close();
}

}  // namespace

int main() {
    test_multiple_clients_and_payloads();
    test_pending_capacity_timeout_and_cancel();
    test_handler_exception_and_server_validation();
    test_stop_and_remove_terminalize_pending();
    return 0;
}
