#include <dclcpp/dclcpp.hpp>
#include "rosidl_test_provider.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {

template <class Pred>
bool spin_until(dclcpp::SingleThreadedExecutor& exec, Pred&& pred, std::chrono::milliseconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!pred() && std::chrono::steady_clock::now() < deadline) {
        auto r = exec.spin_once(dclcpp::WaitTimeout::finite(20ms).value());
        assert(static_cast<bool>(r));
    }
    return pred();
}

void test_typed_topic_all_overloads_and_negatives() {
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = 171;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
    opts.max_sample_bytes = 256;
    opts.max_control_sample_bytes = 256;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node("topic_node"));
    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec->add_node(node));

    auto qos = dclcpp::Qos::ros2_default();
    dclcpp::value_or_throw(qos.set_durability(dmw::DurabilityKind::TransientLocal));
    dclcpp::value_or_throw(qos.set_liveliness(dmw::LivelinessKind::ManualByTopic));
    dclcpp::value_or_throw(qos.set_liveliness_lease_duration(
        dmw::QosDuration::finite(std::chrono::seconds(5)).value()));
    auto pub = dclcpp::value_or_throw(node->create_publisher<std_msgs::msg::String>("/chatter", qos));
    assert(pub->topic_name() == "/chatter");
    assert(static_cast<bool>(pub->actual_qos()));
    assert(static_cast<bool>(pub->assert_liveliness()));

    // All 4 Subscription callback overloads!
    std::string r1, r2, r3, r4;
    bool got_info2 = false, got_info4 = false;

    auto sub1 = dclcpp::value_or_throw(node->create_subscription<std_msgs::msg::String>(
        "/chatter", qos, [&](const std_msgs::msg::String& m) { r1 = m.data; }));
    auto sub2 = dclcpp::value_or_throw(node->create_subscription<std_msgs::msg::String>(
        "/chatter", qos, [&](const std_msgs::msg::String& m, const dmw::MessageInfo& info) {
            r2 = m.data;
            got_info2 = (info.reader_timestamp >= 0);
        }));
    auto sub3 = dclcpp::value_or_throw(node->create_subscription<std_msgs::msg::String>(
        "/chatter", qos, [&](std::shared_ptr<const std_msgs::msg::String> m) { r3 = m->data; }));
    auto sub4 = dclcpp::value_or_throw(node->create_subscription<std_msgs::msg::String>(
        "/chatter", qos,
        [&](std::shared_ptr<const std_msgs::msg::String> m, const dmw::MessageInfo&) {
            r4 = m->data;
            got_info4 = true;
        }));
    assert(sub1->topic_name() == "/chatter");
    assert(static_cast<bool>(sub1->actual_qos()));

    // Event attachment on pub & sub works cleanly.
    auto pub_ev = dclcpp::value_or_throw(
        pub->create_event(dmw::EventType::OfferedDeadlineMissed, [](const dmw::EventInfo&) {}));
    auto sub_ev = dclcpp::value_or_throw(
        sub1->create_event(dmw::EventType::RequestedDeadlineMissed, [](const dmw::EventInfo&) {}));
    assert(!pub_ev->is_closed() && !sub_ev->is_closed());

    // Wait for all 4 subscribers to match.
    assert(spin_until(
        *exec,
        [&]() {
            auto c = pub->matched_subscriber_count();
            return c && c.value() >= 4;
        },
        3000ms));
    assert(sub1->matched_publisher_count().value() >= 1);

    // Negative: payload exceeding ContextOptions::max_payload_bytes -> ResourceExhausted.
    std_msgs::msg::String too_big;
    too_big.data.assign(512, 'x');
    auto big_r = pub->publish(too_big);
    assert(!big_r && big_r.error().code() == dclcpp::ErrorCode::ResourceExhausted);

    // Normal publish -> received by all 4 overloads!
    std_msgs::msg::String msg;
    msg.data = "hello_dclcpp";
    dclcpp::value_or_throw(pub->publish(msg));
    auto acked = pub->wait_for_all_acked(dclcpp::WaitTimeout::finite(1000ms).value());
    assert(acked && acked.value());

    assert(spin_until(
        *exec,
        [&]() { return r1 == "hello_dclcpp" && r2 == "hello_dclcpp" && r3 == "hello_dclcpp" && r4 == "hello_dclcpp"; },
        2000ms));
    assert(got_info2 && got_info4);

    // Negative: publish after close -> ParentDestroyed.
    dclcpp::value_or_throw(pub->close());
    assert(pub->publish(msg).error().code() == dclcpp::ErrorCode::ParentDestroyed);

    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());
}

void test_typed_service_all_overloads_timeout_and_negatives() {
    using AddTwoInts = example_interfaces::srv::AddTwoInts;
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = 172;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node("srv_node"));
    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));

    // Negative: call_async on unattached node -> InvalidState!
    auto unattached_cli = dclcpp::value_or_throw(node->create_client<AddTwoInts>("/add_unattached"));
    AddTwoInts::Request dummy_req{};
    dummy_req.a = 1;
    dummy_req.b = 2;
    assert(unattached_cli->call_async(dummy_req).error().code() == dclcpp::ErrorCode::InvalidState);

    dclcpp::value_or_throw(exec->add_node(node));

    // Test all 4 Service callback overloads across 4 services!
    auto srv1 = dclcpp::value_or_throw(node->create_service<AddTwoInts>(
        "/add1", [](const AddTwoInts::Request& req) {
            AddTwoInts::Response resp{};
            resp.sum = req.a + req.b;
            return resp;
        }));
    auto srv2 = dclcpp::value_or_throw(node->create_service<AddTwoInts>(
        "/add2", [](const AddTwoInts::Request& req) -> dclcpp::Result<AddTwoInts::Response> {
            if (req.a < 0) {
                return dclcpp::Result<AddTwoInts::Response>::failure(
                    dclcpp::Error(dclcpp::ErrorCode::InvalidArgument, "negative rejected"));
            }
            AddTwoInts::Response resp{};
            resp.sum = req.a + req.b + 10;
            return dclcpp::Result<AddTwoInts::Response>::success(resp);
        }));
    auto srv3 = dclcpp::value_or_throw(node->create_service<AddTwoInts>(
        "/add3", [](std::shared_ptr<const AddTwoInts::Request> req) {
            AddTwoInts::Response resp{};
            resp.sum = req->a * req->b;
            return resp;
        }));
    auto srv4 = dclcpp::value_or_throw(node->create_service<AddTwoInts>(
        "/add4",
        [](std::shared_ptr<const AddTwoInts::Request> req) -> dclcpp::Result<AddTwoInts::Response> {
            if (req->a == 999) throw std::runtime_error("boom");
            AddTwoInts::Response resp{};
            resp.sum = req->a - req->b;
            return dclcpp::Result<AddTwoInts::Response>::success(resp);
        }));

    auto cli1 = dclcpp::value_or_throw(node->create_client<AddTwoInts>("/add1"));
    auto cli2 = dclcpp::value_or_throw(node->create_client<AddTwoInts>("/add2"));
    auto cli3 = dclcpp::value_or_throw(node->create_client<AddTwoInts>("/add3"));
    auto cli4 = dclcpp::value_or_throw(node->create_client<AddTwoInts>("/add4"));

    assert(cli1->wait_for_service(dclcpp::WaitTimeout::finite(3000ms).value()).value());
    assert(cli1->service_is_ready().value());
    assert(cli2->wait_for_service(dclcpp::WaitTimeout::finite(3000ms).value()).value());
    assert(cli3->wait_for_service(dclcpp::WaitTimeout::finite(3000ms).value()).value());
    assert(cli4->wait_for_service(dclcpp::WaitTimeout::finite(3000ms).value()).value());

    AddTwoInts::Request req{};
    req.a = 15;
    req.b = 7;

    auto f1 = dclcpp::value_or_throw(cli1->call_async(req, dclcpp::WaitTimeout::finite(2000ms).value()));
    auto f2 = dclcpp::value_or_throw(cli2->call_async(req, dclcpp::WaitTimeout::finite(2000ms).value()));
    auto f3 = dclcpp::value_or_throw(cli3->call_async(req, dclcpp::WaitTimeout::finite(2000ms).value()));
    auto f4 = dclcpp::value_or_throw(cli4->call_async(req, dclcpp::WaitTimeout::finite(2000ms).value()));

    assert(exec->spin_until_future_complete(f1, dclcpp::WaitTimeout::finite(2000ms).value()).value());
    assert(exec->spin_until_future_complete(f2, dclcpp::WaitTimeout::finite(2000ms).value()).value());
    assert(exec->spin_until_future_complete(f3, dclcpp::WaitTimeout::finite(2000ms).value()).value());
    assert(exec->spin_until_future_complete(f4, dclcpp::WaitTimeout::finite(2000ms).value()).value());

    assert(f1.get().value()->sum == 22);
    assert(f2.get().value()->sum == 32);
    assert(f3.get().value()->sum == 105);
    assert(f4.get().value()->sum == 8);

    // Negative: server callback returning failure/throwing discards request -> client operation timeout!
    AddTwoInts::Request bad_req{};
    bad_req.a = -1;
    bad_req.b = 2;
    auto f_fail = dclcpp::value_or_throw(
        cli2->call_async(bad_req, dclcpp::WaitTimeout::finite(120ms).value()));
    assert(exec->spin_until_future_complete(f_fail, dclcpp::WaitTimeout::finite(1000ms).value()).value());
    auto r_fail = f_fail.get();
    assert(!r_fail && r_fail.error().code() == dclcpp::ErrorCode::Timeout);

    AddTwoInts::Request throw_req{};
    throw_req.a = 999;
    throw_req.b = 1;
    auto f_throw = dclcpp::value_or_throw(
        cli4->call_async(throw_req, dclcpp::WaitTimeout::finite(120ms).value()));
    assert(exec->spin_until_future_complete(f_throw, dclcpp::WaitTimeout::finite(1000ms).value()).value());
    auto r_throw = f_throw.get();
    assert(!r_throw && r_throw.error().code() == dclcpp::ErrorCode::Timeout);

    // Closing client fails pending futures cleanly with ParentDestroyed.
    auto f_close = dclcpp::value_or_throw(
        cli2->call_async(bad_req, dclcpp::WaitTimeout::finite(5000ms).value()));
    dclcpp::value_or_throw(cli2->close());
    assert(f_close.ready());
    auto r_close = f_close.get();
    assert(!r_close && r_close.error().code() == dclcpp::ErrorCode::ParentDestroyed);

    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());
}

void test_typed_action_full_lifecycle() {
    using Fibonacci = example_interfaces::action::Fibonacci;
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = 173;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node("action_node"));
    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec->add_node(node));

    std::shared_ptr<dclcpp::ServerGoalHandle<Fibonacci>> deferred_handle;

    dclcpp::ActionServerCallbacks<Fibonacci> cbs;
    cbs.goal = [](const dmw::GoalId&, std::shared_ptr<const Fibonacci::Goal> g) {
        if (g->order < 0) return dclcpp::GoalResponse::Reject;
        if (g->order == 99) return dclcpp::GoalResponse::AcceptAndDefer;
        return dclcpp::GoalResponse::AcceptAndExecute;
    };
    cbs.cancel = [](std::shared_ptr<dclcpp::ServerGoalHandle<Fibonacci>>) {
        return dclcpp::CancelResponse::Accept;
    };
    cbs.accepted = [&deferred_handle](std::shared_ptr<dclcpp::ServerGoalHandle<Fibonacci>> h) {
        const int order = h->goal()->order;
        if (order == 77) {
            throw std::runtime_error("accepted callback threw -> auto abort");
        }
        if (order == 99) {
            deferred_handle = std::move(h);
            return;
        }
        Fibonacci::Feedback fb{};
        fb.sequence = {0, 1};
        dclcpp::value_or_throw(h->publish_feedback(fb));
        for (int i = 2; i <= order; ++i) {
            fb.sequence.push_back(fb.sequence[i - 1] + fb.sequence[i - 2]);
            dclcpp::value_or_throw(h->publish_feedback(fb));
        }
        Fibonacci::Result res{};
        res.sequence = fb.sequence;
        dclcpp::value_or_throw(h->succeed(res));
    };

    auto server = dclcpp::value_or_throw(node->create_action_server<Fibonacci>("/fibonacci", cbs));
    auto client = dclcpp::value_or_throw(node->create_action_client<Fibonacci>("/fibonacci"));
    assert(client->wait_for_server(dclcpp::WaitTimeout::finite(3000ms).value()).value());

    // 1. Succeeding goal with feedback.
    std::vector<std::size_t> fb_lengths;
    Fibonacci::Goal g_ok{};
    g_ok.order = 5;
    auto gh_fut = dclcpp::value_or_throw(client->send_goal_async(
        g_ok,
        [&fb_lengths](const dmw::GoalId&, std::shared_ptr<const Fibonacci::Feedback> fb) {
            fb_lengths.push_back(fb->sequence.size());
        },
        dclcpp::WaitTimeout::finite(3000ms).value()));
    assert(exec->spin_until_future_complete(gh_fut, dclcpp::WaitTimeout::finite(3000ms).value()).value());
    auto gh = gh_fut.get().value();
    assert(gh->accepted());

    auto res_fut = dclcpp::value_or_throw(
        const_cast<dclcpp::ClientGoalHandle<Fibonacci>&>(*gh).get_result_async(
            dclcpp::WaitTimeout::finite(3000ms).value()));
    assert(exec->spin_until_future_complete(res_fut, dclcpp::WaitTimeout::finite(3000ms).value()).value());
    auto wrapped = res_fut.get().value();
    assert(wrapped->state == dmw::GoalState::Succeeded);
    const std::vector<std::int32_t> expected = {0, 1, 1, 2, 3, 5};
    assert(wrapped->result->sequence == expected);
    assert(spin_until(*exec, [&]() { return !fb_lengths.empty(); }, 1000ms));

    // 2. Rejected goal -> accepted() == false, get_result_async -> InvalidState.
    Fibonacci::Goal g_rej{};
    g_rej.order = -5;
    auto rej_fut = dclcpp::value_or_throw(client->send_goal_async(g_rej));
    assert(exec->spin_until_future_complete(rej_fut, dclcpp::WaitTimeout::finite(3000ms).value()).value());
    auto rej_gh = rej_fut.get().value();
    assert(!rej_gh->accepted());
    assert(const_cast<dclcpp::ClientGoalHandle<Fibonacci>&>(*rej_gh)
               .get_result_async()
               .error()
               .code() == dclcpp::ErrorCode::InvalidState);

    // 3. Deferred goal -> execute() -> cancel_goal_async -> handle->canceled() -> Canceled!
    Fibonacci::Goal g_def{};
    g_def.order = 99;
    auto def_fut = dclcpp::value_or_throw(client->send_goal_async(g_def));
    assert(exec->spin_until_future_complete(def_fut, dclcpp::WaitTimeout::finite(3000ms).value()).value());
    auto def_gh = def_fut.get().value();
    assert(def_gh->accepted());
    assert(deferred_handle != nullptr);
    dclcpp::value_or_throw(deferred_handle->execute());

    auto cancel_fut = dclcpp::value_or_throw(
        const_cast<dclcpp::ClientGoalHandle<Fibonacci>&>(*def_gh).cancel_goal_async(
            dclcpp::WaitTimeout::finite(3000ms).value()));
    assert(exec->spin_until_future_complete(cancel_fut, dclcpp::WaitTimeout::finite(3000ms).value()).value());
    assert(cancel_fut.get().value()->return_code == 0);
    assert(deferred_handle->is_canceling());

    auto def_res_fut = dclcpp::value_or_throw(
        const_cast<dclcpp::ClientGoalHandle<Fibonacci>&>(*def_gh).get_result_async(
            dclcpp::WaitTimeout::finite(3000ms).value()));
    Fibonacci::Result cancel_res{};
    cancel_res.sequence = {0};
    dclcpp::value_or_throw(deferred_handle->canceled(cancel_res));
    assert(exec->spin_until_future_complete(def_res_fut, dclcpp::WaitTimeout::finite(3000ms).value()).value());
    assert(def_res_fut.get().value()->state == dmw::GoalState::Canceled);

    // 4. Exception in accepted callback -> automatic Abort!
    Fibonacci::Goal g_abort{};
    g_abort.order = 77;
    auto ab_fut = dclcpp::value_or_throw(client->send_goal_async(g_abort));
    assert(exec->spin_until_future_complete(ab_fut, dclcpp::WaitTimeout::finite(3000ms).value()).value());
    auto ab_gh = ab_fut.get().value();
    assert(ab_gh->accepted());
    auto ab_res_fut = dclcpp::value_or_throw(
        const_cast<dclcpp::ClientGoalHandle<Fibonacci>&>(*ab_gh).get_result_async(
            dclcpp::WaitTimeout::finite(3000ms).value()));
    assert(exec->spin_until_future_complete(ab_res_fut, dclcpp::WaitTimeout::finite(3000ms).value()).value());
    assert(ab_res_fut.get().value()->state == dmw::GoalState::Aborted);

    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());
}

void test_clock_time_jump_and_graph_queries() {
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = 174;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node("graph_clock_node", "/demo"));
    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec->add_node(node));

    // Clock + TimeJumpEvent
    auto clk = dclcpp::value_or_throw(node->get_clock());
    bool jump_fired = false;
    auto jump_ev = dclcpp::value_or_throw(
        node->create_time_jump_event([&](const dmw::TimeJumpInfo&) { jump_fired = true; }));
    dclcpp::value_or_throw(clk->enable_ros_time_override(true));
    assert(clk->ros_time_override_enabled().value());
    dclcpp::value_or_throw(clk->set_ros_time(dmw::TimePoint{5000000000LL, dmw::ClockType::Ros}));
    assert(clk->now().value().nanoseconds == 5000000000LL);
    assert(spin_until(*exec, [&]() { return jump_fired; }, 1000ms));

    // GraphEvent + Graph queries
    std::atomic<bool> graph_fired{false};
    auto graph_ev = dclcpp::value_or_throw(
        node->create_graph_event([&](const dmw::GraphChangeInfo&) { graph_fired.store(true); }));
    auto pub = dclcpp::value_or_throw(
        node->create_publisher<std_msgs::msg::String>("/graph_probe", dclcpp::Qos::ros2_default()));
    assert(spin_until(
        *exec,
        [&]() {
            auto c = node->count_publishers("/graph_probe");
            return c && c.value() >= 1;
        },
        2000ms));
    assert(node->get_publishers_info_by_topic("/graph_probe").value().size() >= 1);
    assert(!node->get_topics().value().empty());
    assert(!node->get_node_names_and_namespaces().value().empty());
    assert(static_cast<bool>(node->graph_snapshot()));
    assert(static_cast<bool>(node->get_services()));
    assert(static_cast<bool>(node->get_actions()));

    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());
}

}  // namespace

int main() {
    test_typed_topic_all_overloads_and_negatives();
    test_typed_service_all_overloads_timeout_and_negatives();
    test_typed_action_full_lifecycle();
    test_clock_time_jump_and_graph_queries();
    std::cout << "dclcpp_typed_comm_test PASSED\n";
    return 0;
}
