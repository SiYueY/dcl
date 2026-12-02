#include "internal.hpp"

#include <limits>
#include <utility>

namespace dclcpp {

Result<void> validate_context_options(const ContextOptions& o) {
    if (o.max_pending_operations == 0 || o.max_pending_payload_bytes == 0 ||
        o.max_sample_bytes == 0 || o.max_pending_operations_per_entity == 0 ||
        o.reserved_control_operations == 0 || o.reserved_cancel_operations == 0 ||
        o.max_goal_storage_bytes == 0 || o.max_goal_storage_bytes_per_server == 0 ||
        o.reserved_control_payload_bytes == 0 || o.max_control_sample_bytes == 0) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "All ContextOptions limits must be positive"));
    }
    if (o.reserved_cancel_operations >= o.reserved_control_operations) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "reserved_cancel_operations must be strictly less than reserved_control_operations"));
    }
    if (o.max_sample_bytes > o.max_pending_payload_bytes) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument, "max_sample_bytes exceeds max_pending_payload_bytes"));
    }
    if (o.max_goal_storage_bytes_per_server > o.max_goal_storage_bytes) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "max_goal_storage_bytes_per_server exceeds max_goal_storage_bytes"));
    }
    if (o.reserved_cancel_operations >
        std::numeric_limits<std::size_t>::max() / o.max_control_sample_bytes) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Cancel payload byte reservation overflows size_t"));
    }
    const std::size_t cancel_bytes = o.reserved_cancel_operations * o.max_control_sample_bytes;
    if (cancel_bytes > o.reserved_control_payload_bytes ||
        o.reserved_control_payload_bytes > o.max_pending_payload_bytes) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "Cancel/control payload reservation exceeds configured bounds"));
    }
    return Result<void>::success();
}

Result<void> validate_executor_options(const ExecutorOptions& o) {
    if (o.max_dispatch_per_spin == 0 || o.max_protocol_work == 0 ||
        o.reserved_goal_cancel_work == 0 || o.reserved_cancel_work == 0) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "All ExecutorOptions limits must be positive"));
    }
    if (o.reserved_cancel_work >= o.reserved_goal_cancel_work) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "reserved_cancel_work must be strictly less than reserved_goal_cancel_work"));
    }
    if (o.reserved_goal_cancel_work > o.max_protocol_work) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "reserved_goal_cancel_work must not exceed max_protocol_work"));
    }
    return Result<void>::success();
}

Context::Backing::~Backing() noexcept {
    try {
        (void)shutdown(WaitTimeout::infinite());
    } catch (...) {
    }
}

std::uint64_t Context::Backing::register_entity(const std::shared_ptr<EntityBacking>& backing) {
    std::lock_guard<std::mutex> lock(mutex);
    const std::uint64_t id = next_entity_id++;
    backing->entity_id = id;
    entities.push_back(backing);
    return id;
}

void Context::Backing::register_executor(const std::shared_ptr<ExecutorBacking>& exec) {
    std::lock_guard<std::mutex> lock(mutex);
    executors.push_back(exec);
}

Result<void> Context::Backing::request_shutdown() {
    std::vector<std::shared_ptr<ExecutorBacking>> live_execs;
    {
        std::lock_guard<std::mutex> lock(mutex);
        shutdown_requested = true;
        for (auto& w : executors) {
            if (auto e = w.lock()) live_execs.push_back(std::move(e));
        }
    }
    if (dmw_context) {
        (void)dmw_context->interrupt_type_resolutions();
    }
    for (auto& e : live_execs) {
        (void)e->request_shutdown();
    }
    return Result<void>::success();
}

Result<void> Context::Backing::shutdown(WaitTimeout timeout) {
    if (ActiveSpinScope::is_in_context_spin(this)) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidState,
            "Cannot call Context::shutdown inside an active spin owner of the same Context"));
    }
    const auto has_deadline = (timeout.kind() == WaitTimeout::Kind::Finite);
    const auto deadline =
        has_deadline ? (std::chrono::steady_clock::now() + timeout.duration())
                     : std::chrono::steady_clock::time_point::max();

    auto remaining_timeout = [&]() -> WaitTimeout {
        if (timeout.kind() == WaitTimeout::Kind::Infinite) return WaitTimeout::infinite();
        if (timeout.kind() == WaitTimeout::Kind::Poll) return WaitTimeout::poll();
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return WaitTimeout::poll();
        auto ft = WaitTimeout::finite(
            std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now));
        return ft ? ft.value() : WaitTimeout::poll();
    };

    (void)request_shutdown();

    std::vector<std::shared_ptr<ExecutorBacking>> live_execs;
    std::vector<std::shared_ptr<EntityBacking>> live_entities;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (shutdown_complete) {
            if (first_error) return Result<void>::failure(*first_error);
            return Result<void>::success();
        }
        for (auto& w : executors) {
            if (auto e = w.lock()) live_execs.push_back(std::move(e));
        }
        for (auto& w : entities) {
            if (auto e = w.lock()) live_entities.push_back(std::move(e));
        }
    }

    std::optional<Error> recorded_error;
    for (auto& e : live_execs) {
        auto r = e->shutdown(remaining_timeout());
        if (!r) {
            if (r.error().code() == ErrorCode::Timeout) return r;
            if (!recorded_error) recorded_error = r.error();
        }
    }

    // Close children in reverse registration order (endpoints before nodes/clocks).
    for (auto it = live_entities.rbegin(); it != live_entities.rend(); ++it) {
        (void)(*it)->close();
        auto w = (*it)->wait_closed(remaining_timeout());
        if (!w) {
            if (w.error().code() == ErrorCode::Timeout) return w;
            if (!recorded_error) recorded_error = w.error();
        }
    }
    live_entities.clear();
    live_execs.clear();

    if (dmw_context) {
        auto s = dmw_context->shutdown();
        if (!s && !recorded_error) recorded_error = s.error();
        auto f = dmw_context->finalize();
        if (!f && f.error().code() != ErrorCode::Busy && !recorded_error) {
            recorded_error = f.error();
        }
    }

    {
        std::lock_guard<std::mutex> lock(mutex);
        if (recorded_error && !first_error) first_error = recorded_error;
        shutdown_complete = true;
        entities.clear();
        executors.clear();
    }
    cv.notify_all();
    if (recorded_error) return Result<void>::failure(*recorded_error);
    return Result<void>::success();
}

bool Context::Backing::is_shutdown() const noexcept {
    std::lock_guard<std::mutex> lock(mutex);
    return shutdown_requested || (dmw_context && dmw_context->is_shutdown());
}

dmw::ShutdownInfo Context::Backing::shutdown_info() const {
    if (dmw_context) return dmw_context->shutdown_info();
    return dmw::ShutdownInfo{dmw::ShutdownState::Destroyed, std::nullopt, 0};
}

Result<std::shared_ptr<Context>> Context::create(const ContextOptions& options) {
    auto valid = validate_context_options(options);
    if (!valid) return Result<std::shared_ptr<Context>>::failure(std::move(valid.error()));
    auto dmw_ctx = dmw::Context::create(options.runtime);
    if (!dmw_ctx) return Result<std::shared_ptr<Context>>::failure(std::move(dmw_ctx.error()));
    auto backing = std::make_shared<Backing>(options, std::move(dmw_ctx.value()));
    return Result<std::shared_ptr<Context>>::success(ContextAccess::make(std::move(backing)));
}

Context::~Context() noexcept {
    if (backing_) {
        try {
            (void)backing_->request_shutdown();
        } catch (...) {
        }
    }
}

Result<std::shared_ptr<Node>> Context::create_node(std::string_view name, std::string_view ns) {
    NodeOptions opts;
    opts.runtime.node_name = std::string(name);
    opts.runtime.node_namespace = std::string(ns);
    return create_node(opts);
}

Result<void> Context::request_shutdown() {
    if (!backing_) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Context has no backing"));
    }
    return backing_->request_shutdown();
}

Result<void> Context::shutdown(WaitTimeout timeout) {
    if (!backing_) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Context has no backing"));
    }
    return backing_->shutdown(timeout);
}

bool Context::is_shutdown() const noexcept {
    return !backing_ || backing_->is_shutdown();
}

dmw::ShutdownInfo Context::shutdown_info() const {
    if (!backing_) return dmw::ShutdownInfo{dmw::ShutdownState::Destroyed, std::nullopt, 0};
    return backing_->shutdown_info();
}

Result<dmw::GraphSnapshot> Context::graph_snapshot() const {
    if (!backing_ || !backing_->dmw_context) {
        return Result<dmw::GraphSnapshot>::failure(
            Error(ErrorCode::InvalidState, "Context has no backing"));
    }
    return backing_->dmw_context->graph_snapshot();
}

Result<dmw::EffectiveDeployment> Context::effective_deployment() const {
    if (!backing_ || !backing_->dmw_context) {
        return Result<dmw::EffectiveDeployment>::failure(
            Error(ErrorCode::InvalidState, "Context has no backing"));
    }
    return backing_->dmw_context->effective_deployment();
}

Result<RuntimeType> Context::resolve_runtime_type(const TypeIdentity& id, WaitTimeout timeout) {
    if (!backing_ || !backing_->dmw_context) {
        return Result<RuntimeType>::failure(
            Error(ErrorCode::InvalidState, "Context has no backing"));
    }
    return backing_->dmw_context->resolve_runtime_type(id, timeout);
}

Result<RuntimeType> Context::resolve_topic_type(std::string_view topic_name, WaitTimeout timeout) {
    if (!backing_ || !backing_->dmw_context) {
        return Result<RuntimeType>::failure(
            Error(ErrorCode::InvalidState, "Context has no backing"));
    }
    return backing_->dmw_context->resolve_topic_type(topic_name, timeout);
}

Result<RuntimeType> Context::import_type_archive(const TypeArchive& archive) {
    if (!backing_ || !backing_->dmw_context) {
        return Result<RuntimeType>::failure(
            Error(ErrorCode::InvalidState, "Context has no backing"));
    }
    return backing_->dmw_context->import_type_archive(archive);
}

Result<StatisticsSnapshot> Context::query_statistics(const MetricQuery& query) const {
    if (!backing_ || !backing_->dmw_context) {
        return Result<StatisticsSnapshot>::failure(
            Error(ErrorCode::InvalidState, "Context has no backing"));
    }
    return backing_->dmw_context->query_statistics(query);
}

Result<OwnedPayload> Context::make_owned_payload(ByteView bytes) {
    if (!backing_ || !backing_->dmw_context) {
        return Result<OwnedPayload>::failure(
            Error(ErrorCode::InvalidState, "Context has no backing"));
    }
    return backing_->dmw_context->make_owned_payload(bytes);
}

Result<std::vector<MetricTarget>> Context::metric_targets(MetricKind kind) const {
    if (!backing_ || !backing_->dmw_context) {
        return Result<std::vector<MetricTarget>>::failure(
            Error(ErrorCode::InvalidState, "Context has no backing"));
    }
    return backing_->dmw_context->metric_targets(kind);
}

ExtensionDiagnostics Context::extension_diagnostics() const noexcept {
    if (!backing_ || !backing_->dmw_context) return ExtensionDiagnostics{};
    return backing_->dmw_context->extension_diagnostics();
}

namespace api_private {

dmw::Context* context_dmw(Context& context) noexcept {
    auto b = ContextAccess::get(context);
    return (b && b->dmw_context) ? b->dmw_context.get() : nullptr;
}

}  // namespace api_private

}  // namespace dclcpp
