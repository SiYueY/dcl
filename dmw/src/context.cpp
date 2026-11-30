#include "dmw/context.hpp"

#include <utility>

#include "impl/context_impl.hpp"
#include "impl/guard_condition_impl.hpp"
#include "impl/node_impl.hpp"
#include "impl/wait_set_impl.hpp"

namespace dmw {

Result<EffectiveDeployment> Context::effective_deployment() const {
    return impl_->effective_deployment();
}

Result<std::unique_ptr<Context>> Context::create(const ContextOptions& options) {
    return Impl::create(options);
}

Context::Context(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

Context::~Context() noexcept {
    if (impl_) impl_->shutdown_noexcept();
}

std::uint32_t Context::domain_id() const noexcept { return impl_->domain_id(); }

RuntimeMode Context::runtime_mode() const noexcept { return impl_->runtime_mode(); }

bool Context::is_shutdown() const noexcept { return impl_->is_shutdown(); }

Result<void> Context::shutdown() { return impl_->shutdown(); }

ShutdownInfo Context::shutdown_info() const { return impl_->shutdown_info(); }

Result<void> Context::finalize() { return impl_->finalize(); }

Result<std::unique_ptr<Node>> Context::create_node(const NodeOptions& options) {
    return impl_->create_node(options);
}

Result<std::unique_ptr<Clock>> Context::create_clock(ClockType type) {
    return impl_->create_clock(type);
}

Result<std::unique_ptr<Timer>> Context::create_timer(Clock& clock, const TimerOptions& options) {
    return impl_->create_timer(clock, options);
}

Result<std::unique_ptr<GuardCondition>> Context::create_guard_condition(
    const GuardConditionOptions& options) {
    return impl_->create_guard_condition(options);
}

}  // namespace dmw
