#ifndef DMW_IMPL__CONTEXT_IMPL_HPP_
#define DMW_IMPL__CONTEXT_IMPL_HPP_

#include <memory>

#include "dmw/context.hpp"
#include "dmw/graph.hpp"
#include "dmw/graph_event.hpp"
#include "impl/context.hpp"

namespace dmw {

class Context::Impl {
public:
    Impl(std::shared_ptr<impl::Context> context, Arguments arguments) noexcept
    : context_(std::move(context)), arguments_(std::move(arguments)) {}

    static Result<std::unique_ptr<Context>> create(const ContextOptions& options);
    std::uint32_t domain_id() const noexcept;
    RuntimeMode runtime_mode() const noexcept;
    Result<EffectiveDeployment> effective_deployment() const {
        return Result<EffectiveDeployment>::success(context_->effective_deployment());
    }

    bool is_shutdown() const noexcept;
    Result<void> shutdown();
    void shutdown_noexcept() noexcept { context_->shutdown(); }

    ShutdownInfo shutdown_info() const { return context_->shutdown_info(); }

    Result<void> finalize();
    Result<std::unique_ptr<Node>> create_node(const NodeOptions& options);
    Result<std::unique_ptr<Clock>> create_clock(ClockType type);
    Result<std::unique_ptr<Timer>> create_timer(Clock& clock, const TimerOptions& options);
    Result<std::unique_ptr<GuardCondition>> create_guard_condition(
        const GuardConditionOptions& options);
    Result<std::unique_ptr<GraphEvent>> create_graph_event();
    Result<GraphRevision> graph_revision() const;
    Result<GraphSnapshot> graph_snapshot() const;
    Result<std::unique_ptr<WaitSet>> create_wait_set(const WaitSetOptions& options);

    Result<TypeResolutionToken> prepare_type_resolution() const;
    Result<RuntimeType> resolve_runtime_type(
        const TypeIdentity& identity, WaitTimeout timeout);
    Result<RuntimeType> resolve_runtime_type(
        const TypeIdentity& identity, WaitTimeout timeout,
        const TypeResolutionToken& token);
    Result<RuntimeType> resolve_topic_type(
        std::string_view topic_name, WaitTimeout timeout);
    Result<RuntimeType> resolve_topic_type(
        std::string_view topic_name, WaitTimeout timeout,
        const TypeResolutionToken& token);
    Result<void> interrupt_type_resolution(const TypeResolutionToken& token);
    Result<void> interrupt_type_resolutions();
    Result<RuntimeType> import_type_archive(const TypeArchive& archive);
    Result<SerializedSample> serialize_message(
        const MessageType& type, const TopicIdentity& topic, const void* message);
    Result<void> deserialize_message(
        const MessageType& type, const SerializedSample& sample, void* destination);
    Result<void> deserialize_message(
        const MessageType& type, const TopicIdentity& topic, ByteView cdr,
        std::string_view recorded_schema_digest, void* destination);
    Result<OwnedPayload> make_owned_payload(ByteView serialized_payload);
    Result<std::vector<MetricTarget>> metric_targets(MetricKind kind) const;
    Result<StatisticsSnapshot> query_statistics(const MetricQuery& query) const;
    ExtensionDiagnostics extension_diagnostics() const noexcept;

private:
    std::shared_ptr<impl::Context> context_;
    Arguments arguments_;
};

}  // namespace dmw

#endif  // DMW_IMPL__CONTEXT_IMPL_HPP_
