#include <dclcpp/dclcpp.hpp>
#include <example_interfaces_dcl/srv/add_two_ints.hpp>
#include <std_msgs_dcl/msg/string.hpp>

#include <atomic>
#include <cassert>
#include <chrono>
#include <iostream>
#include <memory>
#include <optional>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;
using Add = example_interfaces::srv::AddTwoInts;

namespace {

dclcpp::NodeOptions make_node_opts(const char* name) {
    dclcpp::NodeOptions opts;
    opts.runtime.node_name = name;
    opts.enable_parameter_services = false;
    opts.enable_parameter_events = false;
    return opts;
}

void test_client_prepaid_response_under_saturated_ordinary_pool(std::uint32_t domain) {
    // Configure tight ordinary budget:
    // total ops = 10, reserved_control = 4 -> ordinary ops = 6.
    // total bytes = 1024, reserved_control = 256 -> ordinary bytes = 768.
    // max_sample_bytes = 256 -> each call prepays req_bytes + 256, then shrinks to 256 after write.
    // Two pending calls hold 512 bytes; a third call needs req_bytes + 256 which fits if <= 256,
    // while a fourth call exceeds ordinary 768 bytes and is rejected BEFORE sending!
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = domain;
    opts.max_pending_operations = 10;
    opts.max_pending_operations_per_entity = 2;
    opts.reserved_control_operations = 4;
    opts.reserved_cancel_operations = 1;
    opts.max_pending_payload_bytes = 1024;
    opts.reserved_control_payload_bytes = 256;
    opts.max_sample_bytes = 256;
    opts.max_control_sample_bytes = 64;

    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node(make_node_opts("prepay_node")));
    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec->add_node(node));

    auto srv = dclcpp::value_or_throw(node->create_service<Add>(
        "/prepay_add", [](const Add::Request& req) {
            Add::Response resp{};
            resp.sum = req.a + req.b;
            return resp;
        }));
    auto cli = dclcpp::value_or_throw(node->create_client<Add>("/prepay_add"));
    const auto to = dclcpp::WaitTimeout::finite(5s).value();
    assert(dclcpp::value_or_throw(cli->wait_for_service(to)));

    Add::Request req{};
    req.a = 11;
    req.b = 31;

    // Two concurrent calls saturate per-entity limit (2) and consume 512 of 768 ordinary bytes.
    auto f1 = dclcpp::value_or_throw(cli->call_async(req, to));
    auto f2 = dclcpp::value_or_throw(cli->call_async(req, to));

    // Third call must be rejected with ResourceExhausted BEFORE snapshot/write.
    auto f3 = cli->call_async(req, to);
    assert(!f3 && f3.error().code() == dclcpp::ErrorCode::ResourceExhausted);

    // Even while per-entity limit is full, both prepaid calls complete cleanly!
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(f1, to)));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(f2, to)));
    assert(dclcpp::value_or_throw(f1.get())->sum == 42);
    assert(dclcpp::value_or_throw(f2.get())->sum == 42);

    // After completion, capacity is returned and new calls succeed.
    auto f4 = dclcpp::value_or_throw(cli->call_async(req, to));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(f4, to)));
    assert(dclcpp::value_or_throw(f4.get())->sum == 42);

    dclcpp::value_or_throw(cli->close());
    dclcpp::value_or_throw(srv->close());
    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());
}

void test_client_wait_interrupt_stop_reattach_and_context_shutdown(std::uint32_t domain) {
    // 1. wait_for_service(infinite) interrupted by concurrent client->close().
    {
        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = domain;
        auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
        auto node = dclcpp::value_or_throw(ctx->create_node(make_node_opts("cli_wait_int")));
        auto cli = dclcpp::value_or_throw(node->create_client<Add>("/absent_srv_wait"));

        std::atomic<bool> started{false};
        std::optional<dclcpp::Result<bool>> out;
        std::thread waiter([&] {
            started.store(true, std::memory_order_release);
            out.emplace(cli->wait_for_service(dclcpp::WaitTimeout::infinite()));
        });
        while (!started.load(std::memory_order_acquire)) std::this_thread::sleep_for(1ms);
        std::this_thread::sleep_for(15ms);
        dclcpp::value_or_throw(cli->close());
        waiter.join();
        assert(out && !(*out) && out->error().code() == dclcpp::ErrorCode::ParentDestroyed);
        dclcpp::value_or_throw(cli->wait_closed(dclcpp::WaitTimeout::finite(2s).value()));
        dclcpp::value_or_throw(ctx->shutdown());
    }

    // 2. Executor stop -> Interrupted, reusable after re-attach -> Context shutdown -> ContextShutdown.
    {
        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = domain + 1;
        auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
        auto node = dclcpp::value_or_throw(ctx->create_node(make_node_opts("cli_stop_reattach")));
        auto exec1 = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
        dclcpp::value_or_throw(exec1->add_node(node));

        auto cli = dclcpp::value_or_throw(node->create_client<Add>("/absent_srv_stop"));
        auto f1 = dclcpp::value_or_throw(cli->call_async(Add::Request{}));
        dclcpp::value_or_throw(exec1->shutdown());
        assert(f1.ready() && !f1.cancelled());
        assert(f1.get(dclcpp::WaitTimeout::poll()).error().code() == dclcpp::ErrorCode::Interrupted);

        // Re-attach and verify Context::shutdown() completes pending future with ContextShutdown.
        auto exec2 = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
        dclcpp::value_or_throw(exec2->add_node(node));
        auto f2 = dclcpp::value_or_throw(cli->call_async(Add::Request{}));
        dclcpp::value_or_throw(ctx->shutdown());
        assert(f2.ready() && !f2.cancelled());
        assert(f2.get(dclcpp::WaitTimeout::poll()).error().code() == dclcpp::ErrorCode::ContextShutdown);
    }
}

void test_self_close_inside_subscription_and_service_callbacks(std::uint32_t domain) {
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = domain;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node(make_node_opts("self_close_sub_srv")));
    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec->add_node(node));

    std::shared_ptr<dclcpp::Subscription<std_msgs::msg::String>> sub;
    std::atomic<bool> sub_fired{false};
    sub = dclcpp::value_or_throw(node->create_subscription<std_msgs::msg::String>(
        "/self_close_topic",
        [&sub, &sub_fired](const std_msgs::msg::String& m) {
            assert(m.data == "close_me");
            sub_fired.store(true, std::memory_order_release);
            dclcpp::value_or_throw(sub->close());
        }));
    auto pub = dclcpp::value_or_throw(node->create_publisher<std_msgs::msg::String>("/self_close_topic"));
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (pub->matched_subscriber_count().value() < 1 &&
           std::chrono::steady_clock::now() < deadline) {
        (void)exec->spin_once(dclcpp::WaitTimeout::finite(20ms).value());
    }
    std_msgs::msg::String msg;
    msg.data = "close_me";
    dclcpp::value_or_throw(pub->publish(msg));
    while (!sub_fired.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        (void)exec->spin_once(dclcpp::WaitTimeout::finite(20ms).value());
    }
    assert(sub_fired.load(std::memory_order_acquire));
    dclcpp::value_or_throw(sub->wait_closed(dclcpp::WaitTimeout::finite(2s).value()));
    assert(sub->is_closed());

    // Service closing itself inside request callback -> deferred native destroy completes cleanly.
    std::shared_ptr<dclcpp::Service<Add>> srv;
    std::atomic<bool> srv_fired{false};
    srv = dclcpp::value_or_throw(node->create_service<Add>(
        "/self_close_srv",
        [&srv, &srv_fired](const Add::Request& r) {
            srv_fired.store(true, std::memory_order_release);
            dclcpp::value_or_throw(srv->close());
            Add::Response resp{};
            resp.sum = r.a + r.b;
            return resp;
        }));
    auto cli = dclcpp::value_or_throw(node->create_client<Add>("/self_close_srv"));
    const auto to = dclcpp::WaitTimeout::finite(5s).value();
    assert(dclcpp::value_or_throw(cli->wait_for_service(to)));
    Add::Request req{};
    req.a = 3;
    req.b = 4;
    auto fut = dclcpp::value_or_throw(cli->call_async(req, to));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(fut, to)));
    assert(srv_fired.load(std::memory_order_acquire));
    assert(dclcpp::value_or_throw(fut.get())->sum == 7);
    dclcpp::value_or_throw(srv->wait_closed(dclcpp::WaitTimeout::finite(2s).value()));
    assert(srv->is_closed());

    dclcpp::value_or_throw(cli->close());
    dclcpp::value_or_throw(pub->close());
    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());
}

}  // namespace

int main() {
    const std::uint32_t base = static_cast<std::uint32_t>(160 + (::getpid() % 15));
    test_client_prepaid_response_under_saturated_ordinary_pool(base);
    test_client_wait_interrupt_stop_reattach_and_context_shutdown(base + 1);
    test_self_close_inside_subscription_and_service_callbacks(base + 3);
    std::cout << "dclcpp_service_topic_resource_test PASSED\n";
    return 0;
}
