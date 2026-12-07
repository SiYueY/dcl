// DCLCPP Contract Closure Verification Test (C2 + C6):
// - Real AsyncParametersClient (all 6 RPCs + wait_for_service) against Node auto-enabled
//   ROS 2 parameter services + /parameter_events subscription verification
// - Per-Node Parameter MutationCoordinator (concurrent -> Busy, recursive -> InvalidState)
// - Application contracts (ROS_DOMAIN_ID parsing, ambiguous args rejection, default executor + auto-attach)
// - Official C++ ROSIDL providers (std_msgs_dcl, std_srvs_dcl, example_interfaces_dcl, rcl_interfaces_dcl)

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include <dclcpp/dclcpp.hpp>
#include <example_interfaces_dcl/action/fibonacci.hpp>
#include <example_interfaces_dcl/srv/add_two_ints.hpp>
#include <rcl_interfaces/msg/parameter_type.hpp>
#include <rcl_interfaces_dcl/msg/parameter_event.hpp>
#include <std_msgs_dcl/msg/string.hpp>
#include <std_srvs_dcl/srv/set_bool.hpp>

namespace {

void test_remote_parameters_and_events(std::uint32_t domain_id) {
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = domain_id;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::ROS2;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));

    auto server_node = dclcpp::value_or_throw(ctx->create_node("param_srv_node", "/c2"));
    auto client_node = dclcpp::value_or_throw(ctx->create_node("param_cli_node", "/c2"));

    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec->add_node(server_node));
    dclcpp::value_or_throw(exec->add_node(client_node));

    // Subscribe to /parameter_events using official rcl_interfaces_dcl provider
    std::vector<rcl_interfaces::msg::ParameterEvent> observed_events;
    auto ev_sub = dclcpp::value_or_throw(
        client_node->create_subscription<rcl_interfaces::msg::ParameterEvent>(
            "/parameter_events", dclcpp::Qos::ros2_parameter_events(),
            [&](std::shared_ptr<const rcl_interfaces::msg::ParameterEvent> ev) {
                if (ev->node == "/c2/param_srv_node") {
                    observed_events.push_back(*ev);
                }
            }));

    // Wait for /parameter_events subscription to match
    for (int i = 0; i < 100; ++i) {
        auto mc = ev_sub->matched_publisher_count();
        if (mc && mc.value() > 0) break;
        (void)exec->spin_once(dclcpp::WaitTimeout::finite(std::chrono::milliseconds(20)).value());
    }

    // Declare initial parameters on server_node
    dclcpp::ParameterDescriptor desc;
    desc.description = "loop frequency";
    dclcpp::value_or_throw(server_node->declare_parameter("ctrl.rate", 50, desc));
    dclcpp::value_or_throw(server_node->declare_parameter("ctrl.enabled", true));
    dclcpp::value_or_throw(server_node->declare_parameter("label", std::string("alpha")));

    auto pcli = dclcpp::value_or_throw(
        dclcpp::AsyncParametersClient::create(client_node, "/c2/param_srv_node"));
    const auto timeout = dclcpp::WaitTimeout::finite(std::chrono::seconds(5)).value();
    assert(dclcpp::value_or_throw(pcli->wait_for_service(timeout)));

    // 1. list_parameters
    auto list_fut = dclcpp::value_or_throw(pcli->list_parameters({"ctrl"}, 0, timeout));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(list_fut, timeout)));
    auto list_resp = dclcpp::value_or_throw(list_fut.get());
    assert(list_resp->result.names.size() == 2U);

    // 2. get_parameters (including one missing parameter -> PARAMETER_NOT_SET)
    auto get_fut = dclcpp::value_or_throw(
        pcli->get_parameters({"ctrl.rate", "label", "nonexistent"}, timeout));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(get_fut, timeout)));
    auto get_resp = dclcpp::value_or_throw(get_fut.get());
    assert(get_resp->values.size() == 3U);
    assert(get_resp->values[0].integer_value == 50);
    assert(get_resp->values[1].string_value == "alpha");
    assert(get_resp->values[2].type == rcl_interfaces::msg::ParameterType::PARAMETER_NOT_SET);

    // 3. get_parameter_types
    auto types_fut = dclcpp::value_or_throw(
        pcli->get_parameter_types({"ctrl.rate", "ctrl.enabled", "label"}, timeout));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(types_fut, timeout)));
    auto types_resp = dclcpp::value_or_throw(types_fut.get());
    assert(types_resp->types.size() == 3U);
    assert(types_resp->types[0] == rcl_interfaces::msg::ParameterType::PARAMETER_INTEGER);
    assert(types_resp->types[1] == rcl_interfaces::msg::ParameterType::PARAMETER_BOOL);
    assert(types_resp->types[2] == rcl_interfaces::msg::ParameterType::PARAMETER_STRING);

    // 4. describe_parameters
    auto desc_fut = dclcpp::value_or_throw(pcli->describe_parameters({"ctrl.rate"}, timeout));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(desc_fut, timeout)));
    auto desc_resp = dclcpp::value_or_throw(desc_fut.get());
    assert(desc_resp->descriptors.size() == 1U);
    assert(desc_resp->descriptors[0].name == "ctrl.rate");
    assert(desc_resp->descriptors[0].description == "loop frequency");

    // 5. set_parameters
    auto set_fut = dclcpp::value_or_throw(pcli->set_parameters(
        {dclcpp::Parameter{"ctrl.rate", dmw::ParameterValue::make_integer(120)},
         dclcpp::Parameter{"nonexistent", dmw::ParameterValue::make_integer(1)}},
        timeout));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(set_fut, timeout)));
    auto set_resp = dclcpp::value_or_throw(set_fut.get());
    assert(set_resp->results.size() == 2U);
    assert(set_resp->results[0].successful);
    assert(!set_resp->results[1].successful);
    assert(server_node->get_parameter<int>("ctrl.rate").value() == 120);

    // 6. set_parameters_atomically (rejected atomically when one fails, accepted when all valid)
    auto atom_bad = dclcpp::value_or_throw(pcli->set_parameters_atomically(
        {dclcpp::Parameter{"ctrl.rate", dmw::ParameterValue::make_integer(200)},
         dclcpp::Parameter{"nonexistent", dmw::ParameterValue::make_integer(1)}},
        timeout));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(atom_bad, timeout)));
    assert(!dclcpp::value_or_throw(atom_bad.get())->result.successful);
    assert(server_node->get_parameter<int>("ctrl.rate").value() == 120);

    auto atom_ok = dclcpp::value_or_throw(pcli->set_parameters_atomically(
        {dclcpp::Parameter{"ctrl.rate", dmw::ParameterValue::make_integer(250)},
         dclcpp::Parameter{"label", dmw::ParameterValue::make_string("beta")}},
        timeout));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(atom_ok, timeout)));
    assert(dclcpp::value_or_throw(atom_ok.get())->result.successful);
    assert(server_node->get_parameter<int>("ctrl.rate").value() == 250);
    assert(server_node->get_parameter<std::string>("label").value() == "beta");

    // Undeclare parameter to trigger deleted_parameters event
    dclcpp::value_or_throw(server_node->undeclare_parameter("label"));

    // Spin briefly to collect /parameter_events
    bool saw_new = false;
    bool saw_changed = false;
    bool saw_deleted = false;
    for (int i = 0; i < 60 && !(saw_new && saw_changed && saw_deleted); ++i) {
        (void)exec->spin_once(dclcpp::WaitTimeout::finite(std::chrono::milliseconds(20)).value());
        for (const auto& ev : observed_events) {
            if (!ev.new_parameters.empty()) saw_new = true;
            if (!ev.changed_parameters.empty()) saw_changed = true;
            if (!ev.deleted_parameters.empty()) saw_deleted = true;
        }
    }
    assert(saw_new && saw_changed && saw_deleted);

    dclcpp::value_or_throw(pcli->close());
    dclcpp::value_or_throw(ev_sub->close());
    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());
}

void test_parameter_mutation_coordinator(std::uint32_t domain_id) {
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = domain_id;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node("mut_coord_node"));
    dclcpp::value_or_throw(node->declare_parameter("x", 1));

    // 1. Recursive mutation inside on_set callback -> ErrorCode::InvalidState
    dclcpp::ErrorCode recursive_on_code = dclcpp::ErrorCode::DDSError;
    auto on_h = dclcpp::value_or_throw(node->add_on_set_parameters_callback(
        [&](const std::vector<dclcpp::Parameter>&) -> dclcpp::SetParameterResult {
            auto r = node->set_parameters_atomically(
                {dclcpp::Parameter{"x", dmw::ParameterValue::make_integer(99)}});
            assert(!r);
            recursive_on_code = r.error().code();
            return {true, ""};
        }));
    auto r1 = node->set_parameters_atomically(
        {dclcpp::Parameter{"x", dmw::ParameterValue::make_integer(2)}});
    assert(r1 && r1.value().successful);
    assert(recursive_on_code == dclcpp::ErrorCode::InvalidState);
    dclcpp::value_or_throw(on_h->close());

    // 2. Recursive mutation inside post_set callback -> ErrorCode::InvalidState
    dclcpp::ErrorCode recursive_post_code = dclcpp::ErrorCode::DDSError;
    auto post_h = dclcpp::value_or_throw(node->add_post_set_parameters_callback(
        [&](const dclcpp::ParameterChangeSet&) {
            auto r = node->declare_parameter("nested", 5);
            assert(!r);
            recursive_post_code = r.error().code();
        }));
    auto r2 = node->set_parameters_atomically(
        {dclcpp::Parameter{"x", dmw::ParameterValue::make_integer(3)}});
    assert(r2 && r2.value().successful);
    assert(recursive_post_code == dclcpp::ErrorCode::InvalidState);
    dclcpp::value_or_throw(post_h->close());

    // 3. Concurrent mutation from another thread -> ErrorCode::Busy
    std::mutex m;
    std::condition_variable cv;
    bool in_cb = false;
    bool release_cb = false;
    auto conc_h = dclcpp::value_or_throw(node->add_on_set_parameters_callback(
        [&](const std::vector<dclcpp::Parameter>&) -> dclcpp::SetParameterResult {
            std::unique_lock<std::mutex> lk(m);
            in_cb = true;
            cv.notify_all();
            cv.wait(lk, [&] { return release_cb; });
            return {true, ""};
        }));

    std::thread t1([&]() {
        auto r = node->set_parameters_atomically(
            {dclcpp::Parameter{"x", dmw::ParameterValue::make_integer(4)}});
        assert(r && r.value().successful);
    });
    {
        std::unique_lock<std::mutex> lk(m);
        cv.wait(lk, [&] { return in_cb; });
    }
    auto busy_res = node->set_parameters_atomically(
        {dclcpp::Parameter{"x", dmw::ParameterValue::make_integer(5)}});
    assert(!busy_res && busy_res.error().code() == dclcpp::ErrorCode::Busy);
    {
        std::lock_guard<std::mutex> lk(m);
        release_cb = true;
        cv.notify_all();
    }
    t1.join();
    dclcpp::value_or_throw(conc_h->close());
    dclcpp::value_or_throw(ctx->shutdown());
}

void test_application_contracts(std::uint32_t domain_id) {
    // 1. Invalid ROS_DOMAIN_ID -> InvalidArgument
    ::setenv("ROS_DOMAIN_ID", "999", 1);
    auto bad_env = dclcpp::init(0, nullptr);
    assert(!bad_env && bad_env.error().code() == dclcpp::ErrorCode::InvalidArgument);

    ::setenv("ROS_DOMAIN_ID", "not_a_num", 1);
    auto bad_env2 = dclcpp::init(0, nullptr);
    assert(!bad_env2 && bad_env2.error().code() == dclcpp::ErrorCode::InvalidArgument);

    // 2. Ambiguous arguments (both options.runtime.arguments and argc > 1) -> InvalidArgument
    {
        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = domain_id;
        opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
        opts.runtime.arguments =
            dclcpp::value_or_throw(dclcpp::parse_arguments({"--ros-args", "-r", "a:=b"}));
        char arg0[] = "prog";
        char arg1[] = "--ros-args";
        char arg2[] = "-r";
        char arg3[] = "c:=d";
        char* argv[] = {arg0, arg1, arg2, arg3, nullptr};
        auto amb = dclcpp::init(4, argv, opts);
        assert(!amb && amb.error().code() == dclcpp::ErrorCode::InvalidArgument);
    }

    // 3. Valid ROS_DOMAIN_ID -> init creates default Context + default Executor,
    //    and create_node auto-attaches Node immediately (Service call_async works without manual add_node!)
    const std::string dom_str = std::to_string(domain_id);
    ::setenv("ROS_DOMAIN_ID", dom_str.c_str(), 1);
    dclcpp::value_or_throw(dclcpp::init(0, nullptr));
    assert(dclcpp::ok());

    auto app_node = dclcpp::value_or_throw(dclcpp::create_node("app_auto_node"));
    auto srv = dclcpp::value_or_throw(app_node->create_service<std_srvs::srv::SetBool>(
        "/app_toggle", [](const std_srvs::srv::SetBool::Request& req) {
            std_srvs::srv::SetBool::Response resp{};
            resp.success = req.data;
            resp.message = req.data ? "on" : "off";
            return resp;
        }));
    auto cli = dclcpp::value_or_throw(app_node->create_client<std_srvs::srv::SetBool>("/app_toggle"));
    const auto to = dclcpp::WaitTimeout::finite(std::chrono::seconds(5)).value();
    assert(dclcpp::value_or_throw(cli->wait_for_service(to)));

    // Calling call_async BEFORE any dclcpp::spin*() proves create_node already attached to default Executor!
    std_srvs::srv::SetBool::Request req{};
    req.data = true;
    auto fut = dclcpp::value_or_throw(cli->call_async(req, to));
    assert(dclcpp::value_or_throw(dclcpp::spin_until_future_complete(app_node, fut, to)));
    auto resp = dclcpp::value_or_throw(fut.get());
    assert(resp->success && resp->message == "on");

    dclcpp::value_or_throw(cli->close());
    dclcpp::value_or_throw(srv->close());
    dclcpp::value_or_throw(dclcpp::shutdown());
    assert(!dclcpp::ok());
}

void test_official_action_provider(std::uint32_t domain_id) {
    // Verify official example_interfaces_dcl ActionTypeSupport<Fibonacci> & interface registry
    auto ifaces = dclcpp::value_or_throw(dclcpp::list_interfaces());
    assert(!ifaces.empty());
    auto fib_info = dclcpp::value_or_throw(
        dclcpp::describe_interface("example_interfaces/action/Fibonacci"));
    assert(fib_info.provider_id == "example_interfaces_dcl");
    assert(fib_info.schema_digest.has_value() && fib_info.schema_digest->size() == 64U);

    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = domain_id;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::ROS2;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node("action_prov_node"));
    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec->add_node(node));

    using Fib = example_interfaces::action::Fibonacci;
    dclcpp::ActionServerCallbacks<Fib> cbs;
    cbs.goal = [](const dmw::GoalId&, std::shared_ptr<const Fib::Goal>) {
        return dclcpp::GoalResponse::AcceptAndExecute;
    };
    cbs.cancel = [](std::shared_ptr<dclcpp::ServerGoalHandle<Fib>>) {
        return dclcpp::CancelResponse::Accept;
    };
    cbs.accepted = [](std::shared_ptr<dclcpp::ServerGoalHandle<Fib>> gh) {
        Fib::Feedback fb{};
        fb.sequence = {0, 1};
        (void)gh->publish_feedback(fb);
        Fib::Result res{};
        res.sequence = {0, 1, 1, 2, 3};
        (void)gh->succeed(res);
    };

    auto srv = dclcpp::value_or_throw(node->create_action_server<Fib>("/c2_fib", std::move(cbs)));
    auto cli = dclcpp::value_or_throw(node->create_action_client<Fib>("/c2_fib"));
    const auto to = dclcpp::WaitTimeout::finite(std::chrono::seconds(5)).value();
    assert(dclcpp::value_or_throw(cli->wait_for_server(to)));

    Fib::Goal goal{};
    goal.order = 4;
    auto gh_fut = dclcpp::value_or_throw(cli->send_goal_async(goal, {}, to));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(gh_fut, to)));
    auto gh = *dclcpp::value_or_throw(gh_fut.get());
    assert(gh.accepted());
    auto res_fut = dclcpp::value_or_throw(gh.get_result_async(to));
    assert(dclcpp::value_or_throw(exec->spin_until_future_complete(res_fut, to)));
    auto wrapped = dclcpp::value_or_throw(res_fut.get());
    assert(wrapped->state == dmw::GoalState::Succeeded);
    assert(wrapped->result->sequence.size() == 5U && wrapped->result->sequence.back() == 3);

    dclcpp::value_or_throw(cli->close());
    dclcpp::value_or_throw(srv->close());
    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());
}

void test_cancel_slot_returns_after_native_close_with_retained_facade(std::uint32_t domain) {
    dclcpp::ContextOptions options;
    options.runtime.domain_id = domain;
    options.max_pending_operations = 10;
    options.max_pending_operations_per_entity = 6;
    options.reserved_control_operations = 4;
    options.reserved_cancel_operations = 1;
    options.max_pending_payload_bytes = 512;
    options.reserved_control_payload_bytes = 256;
    options.max_sample_bytes = 128;
    options.max_control_sample_bytes = 64;
    auto context = dclcpp::value_or_throw(dclcpp::Context::create(options));
    dclcpp::NodeOptions node_options;
    node_options.enable_parameter_services = node_options.enable_parameter_events = false;
    node_options.runtime.node_name = "cancel_slot_return";
    auto node = dclcpp::value_or_throw(context->create_node(node_options));
    using Action = example_interfaces::action::Fibonacci;
    dclcpp::ActionServerCallbacks<Action> callbacks;
    callbacks.goal = [](const auto&, auto) { return dclcpp::GoalResponse::Reject; };
    callbacks.cancel = [](auto) { return dclcpp::CancelResponse::Reject; };
    callbacks.accepted = [](auto) {};
    dmw::ActionServerOptions server_options;
    server_options.max_goal_records = 1;
    auto first = dclcpp::value_or_throw(node->create_action_server<Action>("/first_slot", callbacks, server_options));
    auto full = node->create_action_server<Action>("/second_slot", callbacks, server_options);
    assert(!full && full.error().code() == dclcpp::ErrorCode::ResourceExhausted);
    dclcpp::value_or_throw(first->close());
    assert(first->is_closed());
    // Retaining the closed public facade cannot pin its internal Cancel slot.
    auto next = dclcpp::value_or_throw(node->create_action_server<Action>("/second_slot", callbacks, server_options));
    dclcpp::value_or_throw(next->close());
    dclcpp::value_or_throw(context->shutdown());
}

}  // namespace

int main() {
    const std::uint32_t base = static_cast<std::uint32_t>(140 + (::getpid() % 30));
    test_remote_parameters_and_events(base);
    test_parameter_mutation_coordinator(base + 1);
    test_application_contracts(base + 2);
    test_official_action_provider(base + 3);
    test_cancel_slot_returns_after_native_close_with_retained_facade(base + 4);
    std::cout << "dclcpp_contract_closure_test PASSED\n";
    return 0;
}
