// Standalone installed dclcpp consumer: links dclcpp::dclcpp only (ZERO Fast DDS headers).

#include <cassert>
#include <chrono>
#include <dclcpp/dclcpp.hpp>

int main() {
    dclcpp::ContextOptions opts;
    opts.runtime.domain_id = 195;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::DDS;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node("installed_cpp_consumer"));
    assert(node->fully_qualified_name() == "/installed_cpp_consumer");

    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec->add_node(node));

    bool fired = false;
    auto guard = dclcpp::value_or_throw(node->create_guard_condition([&]() { fired = true; }));
    dclcpp::value_or_throw(guard->trigger());
    auto spun = dclcpp::value_or_throw(
        exec->spin_once(dclcpp::WaitTimeout::finite(std::chrono::seconds(1)).value()));
    assert(spun && fired);

    auto diag = ctx->extension_diagnostics();
    assert(diag.metric_series_count == 0);

    dclcpp::value_or_throw(exec->shutdown());
    dclcpp::value_or_throw(ctx->shutdown());
    return 0;
}
