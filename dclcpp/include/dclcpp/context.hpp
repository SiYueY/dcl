#pragma once
#include <dclcpp/visibility_control.hpp>
#include <dclcpp/node.hpp>

namespace dclcpp {
class DCLCPP_PUBLIC Context {
public:
    static Result<std::shared_ptr<Context>> create(const ContextOptions& = {});
    Result<std::shared_ptr<Node>> create_node(const NodeOptions&);
    Result<std::shared_ptr<Node>> create_node(std::string_view name, std::string_view node_namespace = "/");
    Result<void> request_shutdown();
    Result<void> shutdown(WaitTimeout = WaitTimeout::infinite());
    bool is_shutdown() const noexcept;
    dmw::ShutdownInfo shutdown_info() const;
    Result<dmw::GraphSnapshot> graph_snapshot() const;
    Result<dmw::EffectiveDeployment> effective_deployment() const;


Result<std::shared_ptr<Clock>> create_clock(dmw::ClockType);
// Context facade：直接委托 DMW common semantic
Result<RuntimeType> resolve_runtime_type(
    const TypeIdentity&, WaitTimeout);

Result<RuntimeType> resolve_topic_type(
    std::string_view topic_name, WaitTimeout);

Result<RuntimeType> import_type_archive(
    const TypeArchive&);

Result<StatisticsSnapshot> query_statistics(
    const MetricQuery&) const;


Result<OwnedPayload> make_owned_payload(ByteView);
Result<std::vector<MetricTarget>> metric_targets(MetricKind) const;
ExtensionDiagnostics extension_diagnostics() const noexcept;
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) = delete;
    Context& operator=(Context&&) = delete;

    ~Context() noexcept;
private:
    Context() = default;
    template<class M> friend Result<dmw::SerializedSample>
        serialize_message(Context&, const dmw::TopicIdentity&, const M&);
    template<class M> friend Result<std::shared_ptr<const M>>
        deserialize_message(Context&, const dmw::SerializedSample&);
    template<class M> friend Result<std::shared_ptr<const M>>
        deserialize_message(Context&, const dmw::TopicIdentity&, dmw::ByteView, std::string_view);

    friend class Node;
    friend struct ContextAccess;
    struct Backing;
    std::shared_ptr<Backing> backing_;
};
}
