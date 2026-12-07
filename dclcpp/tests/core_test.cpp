#include <dclcpp/dclcpp.hpp>

#include <cassert>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <unistd.h>
#include <vector>

int main() {
    const std::uint32_t domain_id = static_cast<std::uint32_t>(160 + (::getpid() % 40));

    // 1. DclException & value_or_throw
    {
        auto ok_res = dclcpp::Result<int>::success(42);
        assert(dclcpp::value_or_throw(std::move(ok_res)) == 42);
        dclcpp::value_or_throw(dclcpp::Result<void>::success());
        bool caught = false;
        try {
            (void)dclcpp::value_or_throw(
                dclcpp::Result<int>::failure(dclcpp::Error(dclcpp::ErrorCode::InvalidArgument, "bad")));
        } catch (const dclcpp::DclException& e) {
            caught = (e.error().code() == dclcpp::ErrorCode::InvalidArgument);
        }
        assert(caught);
    }

    // 2. ContextOptions validation
    {
        dclcpp::ContextOptions bad;
        bad.reserved_cancel_operations = bad.reserved_control_operations;
        auto r = dclcpp::Context::create(bad);
        assert(!r && r.error().code() == dclcpp::ErrorCode::InvalidArgument);

        dclcpp::ContextOptions bad2;
        bad2.max_sample_bytes = bad2.max_pending_payload_bytes + 1;
        auto r2 = dclcpp::Context::create(bad2);
        assert(!r2 && r2.error().code() == dclcpp::ErrorCode::InvalidArgument);

        const auto invalid = [](dclcpp::ContextOptions options) {
            auto result = dclcpp::Context::create(options);
            assert(!result && result.error().code() == dclcpp::ErrorCode::InvalidArgument);
        };
        auto limits = dclcpp::ContextOptions{};
        limits.reserved_control_operations = limits.max_pending_operations;
        invalid(limits);
        limits = {};
        limits.max_pending_operations_per_entity = limits.max_pending_operations + 1;
        invalid(limits);
        limits = {};
        limits.max_control_sample_bytes = limits.max_sample_bytes + 1;
        invalid(limits);
        limits = {};
        limits.reserved_control_payload_bytes = limits.max_pending_payload_bytes;
        invalid(limits);
        limits = {};
        --limits.reserved_control_payload_bytes;  // Must cover all control slots, not only Cancel.
        invalid(limits);
        limits = {};
        limits.max_pending_operations = std::numeric_limits<std::size_t>::max();
        limits.reserved_control_operations = std::numeric_limits<std::size_t>::max() / 2 + 1;
        limits.reserved_cancel_operations = 1;
        limits.max_sample_bytes = limits.max_control_sample_bytes = 2;
        limits.max_pending_payload_bytes = std::numeric_limits<std::size_t>::max();
        limits.reserved_control_payload_bytes = limits.max_pending_payload_bytes - 1;
        invalid(limits);  // Checked multiplication before any native Context is created.
    }

    {
        auto context = dclcpp::value_or_throw(dclcpp::Context::create());
        dclcpp::ExecutorOptions options;
        options.reserved_goal_cancel_work = options.max_protocol_work;
        auto invalid = dclcpp::SingleThreadedExecutor::create(context, options);
        assert(!invalid && invalid.error().code() == dclcpp::ErrorCode::InvalidArgument);
        dclcpp::value_or_throw(context->shutdown());
    }

    // 3. Context / Node / Clock / Logger / Parameter / Graph queries
    {
        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = domain_id;
        opts.runtime.runtime_mode = dclcpp::RuntimeMode::ROS2;
        auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
        assert(!ctx->is_shutdown());
        assert(ctx->effective_deployment().has_value());

        auto node = dclcpp::value_or_throw(ctx->create_node("core_node", "/demo"));
        assert(node->name() == "core_node");
        assert(node->node_namespace() == "/demo");
        assert(node->fully_qualified_name() == "/demo/core_node");

        auto logger = node->get_logger();
        assert(logger.name() == "/demo/core_node");
        logger.set_level(dclcpp::LogLevel::Warning);
        logger.debug("suppressed");

        // Typed Parameter convenience + callbacks
        auto p_int = node->declare_parameter("rate", 50);
        assert(p_int && p_int.value().value.as_integer() == 50);
        auto got_int = node->get_parameter<int>("rate");
        assert(got_int && got_int.value() == 50);
        auto bad_type = node->get_parameter<std::string>("rate");
        assert(!bad_type && bad_type.error().code() == dclcpp::ErrorCode::TypeMismatch);

        bool post_fired = false;
        auto post_h = dclcpp::value_or_throw(node->add_post_set_parameters_callback(
            [&](const dclcpp::ParameterChangeSet& cs) {
                if (!cs.changed_parameters.empty()) post_fired = true;
            }));
        auto on_h = dclcpp::value_or_throw(node->add_on_set_parameters_callback(
            [](const std::vector<dclcpp::Parameter>& ps) -> dclcpp::SetParameterResult {
                for (const auto& p : ps) {
                    if (p.name == "rate" && p.value.as_integer() < 0) {
                        return {false, "negative rate forbidden"};
                    }
                }
                return {true, ""};
            }));

        auto rej = node->set_parameters_atomically(
            {dclcpp::Parameter{"rate", dmw::ParameterValue::make_integer(-5)}});
        assert(rej && !rej.value().successful);
        assert(node->get_parameter<int>("rate").value() == 50);

        auto acc = node->set_parameters_atomically(
            {dclcpp::Parameter{"rate", dmw::ParameterValue::make_integer(100)}});
        assert(acc && acc.value().successful);
        assert(post_fired);
        assert(node->get_parameter<int>("rate").value() == 100);
        assert(on_h->close().has_value());
        assert(post_h->close().has_value());

        // Parameter file format & load round-trip
        auto yaml = dclcpp::value_or_throw(dclcpp::format_parameter_file(
            "/demo/core_node", {dclcpp::Parameter{"rate", dmw::ParameterValue::make_integer(100)},
                                dclcpp::Parameter{"flag", dmw::ParameterValue::make_bool(true)},
                                dclcpp::Parameter{"label", dmw::ParameterValue::make_string("hi")}}));
        const std::string tmp_path = "/tmp/dclcpp_core_params_" + std::to_string(::getpid()) + ".yaml";
        {
            std::ofstream ofs(tmp_path);
            ofs << yaml;
        }
        auto loaded = dclcpp::value_or_throw(dclcpp::load_parameter_file(tmp_path, "/demo/core_node"));
        std::remove(tmp_path.c_str());
        assert(loaded.size() == 3U);
        assert(loaded[0].name == "rate" && loaded[0].value.as_integer() == 100);
        assert(loaded[1].name == "flag" && loaded[1].value.as_bool() == true);
        assert(loaded[2].name == "label" && loaded[2].value.as_string() == "hi");

        // Graph queries
        auto nodes = dclcpp::value_or_throw(node->get_node_names_and_namespaces());
        bool found_self = false;
        for (const auto& [n, ns] : nodes) {
            if (n == "core_node" && ns == "/demo") found_self = true;
        }
        assert(found_self);

        // Entity close & wait_closed
        assert(node->close().has_value());
        assert(node->wait_closed(dclcpp::WaitTimeout::finite(std::chrono::seconds(2)).value()).has_value());
        assert(node->is_closed());
        assert(!node->get_parameter("rate").has_value());

        assert(ctx->shutdown().has_value());
        assert(ctx->is_shutdown());
    }

    // 4. Global application convenience API
    {
        dclcpp::ContextOptions opts;
        opts.runtime.domain_id = domain_id + 1;
        opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
        auto parsed = dclcpp::parse_arguments({"--ros-args", "-r", "a:=b"});
        assert(parsed.has_value());
        assert(!dclcpp::ok());
        assert(dclcpp::init(0, nullptr, opts).has_value());
        assert(dclcpp::ok());
        auto app_node = dclcpp::value_or_throw(dclcpp::create_node("app_node"));
        assert(app_node->name() == "app_node");
        assert(dclcpp::spin_once(app_node, dclcpp::WaitTimeout::poll()).has_value());
        assert(dclcpp::shutdown().has_value());
        assert(!dclcpp::ok());
    }

    std::cout << "dclcpp_core_test PASSED\n";
    return 0;
}
