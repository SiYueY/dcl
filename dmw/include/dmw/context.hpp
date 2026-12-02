#ifndef DMW_CONTEXT_HPP_
#define DMW_CONTEXT_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dmw/runtime_mode.hpp"
#include "dmw/arguments.hpp"
#include "dmw/byte_view.hpp"
#include "dmw/clock.hpp"
#include "dmw/deployment_options.hpp"
#include "dmw/extension_diagnostics.hpp"
#include "dmw/extension_resource_policy.hpp"
#include "dmw/graph.hpp"
#include "dmw/graph_event.hpp"
#include "dmw/guard_condition.hpp"
#include "dmw/node.hpp"
#include "dmw/observability.hpp"
#include "dmw/owned_payload.hpp"
#include "dmw/result.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/serialized_sample.hpp"
#include "dmw/timer.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/type_archive.hpp"
#include "dmw/type_identity.hpp"
#include "dmw/visibility_control.hpp"
#include "dmw/wait_set.hpp"
#include "dmw/wait_timeout.hpp"

namespace dmw {

enum class ShutdownState { Active, ShuttingDown, Shutdown, Destroyed, FaultRetained };

struct ShutdownInfo {
    ShutdownState state;
    std::optional<Error> first_error;
    std::size_t retained_native_roots;
};

struct ContextOptions {
    std::uint32_t domain_id{0};
    std::string participant_name;
    RuntimeMode runtime_mode{RuntimeMode::DDS};
    Arguments arguments;
    DeploymentOptions deployment;
    NativeResourceLimits native_limits;
    ExtensionResourcePolicy extension_resources;
    ObservabilityOptions observability;
};

/// Root of one DMW runtime and exactly one DDS domain participant.
class DMW_PUBLIC Context {
public:
    /// Transactionally create an active Context with an immutable runtime mode.
    static Result<std::unique_ptr<Context>> create(const ContextOptions& options);

    ~Context() noexcept;

    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) = delete;
    Context& operator=(Context&&) = delete;

    std::uint32_t domain_id() const noexcept;
    /// Immutable RuntimeMode chosen at creation.
    RuntimeMode runtime_mode() const noexcept;
    Result<EffectiveDeployment> effective_deployment() const;
    bool is_shutdown() const noexcept;

    /// Irreversibly transition the runtime from Active to Shutdown.
    Result<void> shutdown();
    ShutdownInfo shutdown_info() const;
    /// Release native resources after logical shutdown; live children yield Busy.
    Result<void> finalize();

    /// Create a child only while the Context is active.
    Result<std::unique_ptr<Node>> create_node(const NodeOptions& options);

    /// Create a Clock bound to this Context.
    Result<std::unique_ptr<Clock>> create_clock(ClockType type);

    /// Create a Timer bound to a Clock of this Context.
    Result<std::unique_ptr<Timer>> create_timer(Clock& clock, const TimerOptions& options = {});

    /// Create a level-triggered graph change notification.
    Result<std::unique_ptr<GraphEvent>> create_graph_event();

    /// Monotonic revision of the public-observable graph state.
    Result<GraphRevision> graph_revision() const;

    /// One internally consistent snapshot of the whole graph.
    Result<GraphSnapshot> graph_snapshot() const;

    Result<std::unique_ptr<WaitSet>> create_wait_set(const WaitSetOptions& options = {});

    Result<std::unique_ptr<GuardCondition>> create_guard_condition(
        const GuardConditionOptions& options = {});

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

    // Provider-only sample ABI: input/output point to exact native binding type.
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
    class Impl;

    explicit Context(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> impl_;
};

}  // namespace dmw

#endif  // DMW_CONTEXT_HPP_
