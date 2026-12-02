#ifndef DMW_IMPL__FASTDDS__CONTEXT_HPP_
#define DMW_IMPL__FASTDDS__CONTEXT_HPP_

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <utility>

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/publisher/qos/DataWriterQos.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/subscriber/qos/DataReaderQos.hpp>

#include "dmw/extension_resource_policy.hpp"
#include "dmw/runtime_mode.hpp"
#include "dmw/message_type.hpp"
#include "dmw/qos.hpp"
#include "dmw/result.hpp"
#include "dmw/runtime_type.hpp"
#include "impl/lock_rank.hpp"
#include "impl/discovery_graph.hpp"
#include "impl/entity_reservation.hpp"
#include "impl/extension_runtime.hpp"
#include "impl/graph_metadata.hpp"
#include "impl/topic.hpp"
#include "impl/process_lifetime.hpp"
#include "impl/native_sample.hpp"
#include "impl/bounded_payload_pool.hpp"
#include "impl/observability_runtime.hpp"
#include "impl/type_registry.hpp"

namespace dmw {

namespace impl {

class RealtimeMonitor;

class Context {
public:
    class OperationGuard {
    public:
        OperationGuard() noexcept = default;
        ~OperationGuard() noexcept;

        OperationGuard(const OperationGuard&) = delete;
        OperationGuard& operator=(const OperationGuard&) = delete;

        OperationGuard(OperationGuard&& other) noexcept;
        OperationGuard& operator=(OperationGuard&& other) noexcept;

        explicit operator bool() const noexcept { return context_ != nullptr; }

    private:
        friend class Context;

        explicit OperationGuard(Context* context) noexcept : context_(context) {}

        Context* context_{nullptr};
    };

    Context(
        eprosima::fastdds::dds::DomainParticipantFactory* factory,
        eprosima::fastdds::dds::DomainParticipant* participant,
        eprosima::fastdds::dds::Publisher* publisher,
        eprosima::fastdds::dds::Subscriber* subscriber, std::uint32_t domain_id,
        RuntimeMode runtime_mode);
    Context(
        eprosima::fastdds::dds::DomainParticipantFactory* factory,
        eprosima::fastdds::dds::DomainParticipant* participant,
        eprosima::fastdds::dds::Publisher* publisher,
        eprosima::fastdds::dds::Subscriber* subscriber, std::uint32_t domain_id,
        RuntimeMode runtime_mode, eprosima::fastdds::dds::DataWriterQos writer_qos_baseline,
        eprosima::fastdds::dds::DataReaderQos reader_qos_baseline);
    Context(
        eprosima::fastdds::dds::DomainParticipantFactory* factory,
        eprosima::fastdds::dds::DomainParticipant* participant,
        eprosima::fastdds::dds::Publisher* publisher,
        eprosima::fastdds::dds::Subscriber* subscriber, std::uint32_t domain_id,
        RuntimeMode runtime_mode, eprosima::fastdds::dds::DataWriterQos writer_qos_baseline,
        eprosima::fastdds::dds::DataReaderQos reader_qos_baseline,
        std::shared_ptr<DiscoveryGraph> discovery_graph,
        std::shared_ptr<ContextOutcome> outcome = {}, EffectiveDeployment deployment = {},
        std::shared_ptr<ExtensionRuntime> extension_runtime = {},
        std::shared_ptr<TypeRegistry> type_registry = {},
        std::shared_ptr<TypeIdentityRelations> identity_relations = {},
        std::shared_ptr<ObservabilityRuntime> observability_runtime = {});
    ~Context() noexcept;
    Result<std::shared_ptr<RealtimeMonitor>> realtime_monitor();
    /// Shared-root deleter: native teardown precedes C++ backing destruction.
    /// Fault-retained backings are owned by the immortal root retention node.
    static void destroy(Context* context) noexcept;

    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    eprosima::fastdds::dds::DomainParticipant* participant() const noexcept;
    eprosima::fastdds::dds::Publisher* publisher() const noexcept;
    eprosima::fastdds::dds::Subscriber* subscriber() const noexcept;
    std::uint32_t domain_id() const noexcept;
    RuntimeMode runtime_mode() const noexcept;
    const EffectiveDeployment& effective_deployment() const noexcept { return deployment_; }
    const std::shared_ptr<HistoryPayloadBudget>& history_payload_budget() const noexcept {
        return history_payload_budget_;
    }

    const eprosima::fastdds::dds::DataWriterQos& writer_qos_baseline() const noexcept;
    const eprosima::fastdds::dds::DataReaderQos& reader_qos_baseline() const noexcept;
    Result<eprosima::fastdds::dds::DataWriterQos> writer_qos(
        const MessageType& type, const Qos& requested) const;
    Result<eprosima::fastdds::dds::DataReaderQos> reader_qos(
        const MessageType& type, const Qos& requested) const;
    Result<eprosima::fastdds::dds::DataWriterQos> generic_writer_qos(
        const RuntimeType& type, const Qos& requested) const;
    Result<eprosima::fastdds::dds::DataReaderQos> generic_reader_qos(
        const RuntimeType& type, const Qos& requested) const;

    const std::shared_ptr<ExtensionRuntime>& extension_runtime() const noexcept {
        return extension_runtime_;
    }
    const std::shared_ptr<TypeRegistry>& type_registry() const noexcept { return type_registry_; }
    const std::shared_ptr<TypeIdentityRelations>& identity_relations() const noexcept {
        return identity_relations_;
    }
    const std::shared_ptr<ObservabilityRuntime>& observability_runtime() const noexcept {
        return observability_runtime_;
    }
    /// Internal admission/interrupt state, including the draining interval.
    bool is_shutdown() const noexcept;
    /// Logical terminal is published only after admitted work has drained.
    bool is_shutdown_complete() const noexcept;
    bool is_logically_terminal() const noexcept { return outcome_->is_terminal(); }

    ShutdownInfo shutdown_info() const { return outcome_->snapshot(); }

    Result<void> shutdown_result() const { return outcome_->result(); }

    void finalize_native() noexcept;
    /// Called without ordinary DMW locks after an unconfirmed native release.
    /// Transfers the preallocated root and requests shutdown without waiting
    /// for the calling operation to retire.
    void record_native_fault() noexcept;
    bool has_native_fault() const noexcept { return outcome_->has_fault(); }
    OperationGuard try_acquire_operation() noexcept;
    /// Cleanup remains permitted after admission closes. The owner keeps this
    /// lease through member teardown so a newly observed fault cannot publish
    /// its logical terminal before safety ownership has settled.
    OperationGuard acquire_cleanup() noexcept;
    Result<EntityReservation> reserve_entities(EntityKind kind, std::size_t count);
    /// Commit a fully prepared facade against the same admission domain as
    /// shutdown. Rejected facades roll back while the caller's lease is live.
    template <class T>
    Result<std::unique_ptr<T>> publish_created(
        const OperationGuard& creation, std::unique_ptr<T> facade) {
        if (!try_commit_creation(creation)) {
            return Result<std::unique_ptr<T>>::failure(
                Error(ErrorCode::ContextShutdown, "Context closed before factory publication"));
        }
        return Result<std::unique_ptr<T>>::success(std::move(facade));
    }

    void shutdown() noexcept;
    std::uint64_t register_shutdown_callback(std::function<void()> callback);
    void unregister_shutdown_callback(std::uint64_t id) noexcept;
    void adopt_discovery_listener(std::unique_ptr<DiscoveryListener> listener) noexcept {
        participant_listener_ = std::move(listener);
    }

    void adopt_root_reservation(ProcessLifetime::RootReservation reservation) noexcept {
        root_reservation_ = std::move(reservation);
    }

    bool commit_root_creation() const noexcept { return root_reservation_.commit(); }

    std::shared_ptr<DiscoveryGraph> discovery_graph() const noexcept { return discovery_graph_; }

    /// Create the ROS 2 graph metadata transport; no-op in DDS mode.
    Result<void> install_graph_metadata_transport();
    const std::shared_ptr<GraphMetadataTransport>& graph_metadata() const noexcept {
        return graph_metadata_;
    }
    /// Unsubscribe and release the metadata transport before entity teardown.
    void close_graph_metadata_transport() noexcept;

    Result<Topic> acquire_topic(
        const MessageType& type, const std::string& dds_topic_name, const Qos& qos);
    Result<Topic> acquire_generic_topic(
        const RuntimeType& type, const std::string& dds_topic_name, const Qos& qos);

private:
    friend class Topic;
    friend class TypeRegistration;
    friend class EntityReservation;
    void release_entities(EntityKind kind, std::size_t count) noexcept;
    bool try_commit_creation(const OperationGuard& creation) noexcept;
    void request_shutdown() noexcept;
    void retire_operation() noexcept;
    void complete_shutdown_if_drained() noexcept;
    enum class ShutdownExecutionState { Running, RequestingChildren, Draining, Complete };
    enum class RegistryEntryPhase { Creating, Active, Retiring, Orphaned };

    struct ShutdownChild {
        explicit ShutdownChild(std::function<void()> value) : callback(std::move(value)) {}
        std::function<void()> callback;
        bool requested{false};
        bool acknowledged{false};
    };

    struct RegisteredType {
        RegisteredType(
            MessageType descriptor, std::type_index identity, std::size_t max_payload,
            const std::shared_ptr<TypeIdentityRelations>& relations)
        : type(std::move(descriptor)),
          pubsub_type(identity),
          identity_facts(relations->retain(type->identity())),
          native_support(make_native_type_support(*type, max_payload, relations, identity_facts)),
          is_generic(false) {}

        RegisteredType(
            const RuntimeType& runtime_type, std::size_t max_payload,
            const std::shared_ptr<TypeIdentityRelations>& relations)
        : type(std::nullopt),
          pubsub_type(std::nullopt),
          identity_facts(relations->retain(runtime_type.identity())),
          native_support(
              make_generic_type_support(runtime_type, max_payload, relations, identity_facts)),
          is_generic(true) {}

        std::optional<MessageType> type;
        std::optional<std::type_index> pubsub_type;
        std::shared_ptr<TypeIdentityRelations::Facts> identity_facts;
        eprosima::fastdds::dds::TypeSupport native_support;
        bool is_generic{false};
        RegistryEntryPhase phase{RegistryEntryPhase::Creating};
        std::size_t endpoint_reference_count{0};
    };

    struct RegisteredTopic {
        explicit RegisteredTopic(std::string type_name) : wire_type_name(std::move(type_name)) {}

        std::string wire_type_name;
        eprosima::fastdds::dds::Topic* topic{nullptr};
        RegistryEntryPhase phase{RegistryEntryPhase::Creating};
        std::size_t endpoint_reference_count{0};
    };

    Result<Topic> acquire_topic_with_registration(
        TypeRegistration type_registration, const std::string& type_name,
        const std::string& dds_topic_name);
    bool release_topic(std::string topic_name) noexcept;
    Result<TypeRegistration> acquire_type(const MessageType& type);
    Result<TypeRegistration> acquire_generic_type(const RuntimeType& type);
    void release_type(std::string type_name) noexcept;

    eprosima::fastdds::dds::DomainParticipantFactory* factory_;
    ProcessLifetime::RootReservation root_reservation_;
    eprosima::fastdds::dds::DomainParticipant* participant_;
    eprosima::fastdds::dds::Publisher* publisher_;
    eprosima::fastdds::dds::Subscriber* subscriber_;
    const std::uint32_t domain_id_;
    const RuntimeMode runtime_mode_;
    const EffectiveDeployment deployment_;
    std::shared_ptr<HistoryPayloadBudget> history_payload_budget_;
    const eprosima::fastdds::dds::DataWriterQos writer_qos_baseline_;
    const eprosima::fastdds::dds::DataReaderQos reader_qos_baseline_;
    std::atomic<bool> shutdown_{false};
    std::atomic<bool> shutdown_complete_{false};
    bool shutdown_started_{false};
    bool shutdown_notifications_complete_{false};
    std::mutex teardown_mutex_;
    std::mutex native_root_mutex_;
    bool native_finalized_{false};
    RankedMutex<LockRank::ContextRuntime> operation_mutex_;
    std::condition_variable_any operation_cv_;
    std::size_t active_operations_{0};
    std::size_t reserved_nodes_{0};
    std::size_t reserved_endpoints_{0};
    RankedMutex<LockRank::ChildRegistry> shutdown_children_mutex_;
    std::uint64_t next_shutdown_callback_id_{1};
    std::unordered_map<std::uint64_t, std::shared_ptr<ShutdownChild>> shutdown_children_;
    ShutdownExecutionState shutdown_execution_state_{ShutdownExecutionState::Running};
    RankedMutex<LockRank::TypeRegistry> type_registry_mutex_;
    std::condition_variable_any type_registry_cv_;
    RankedMutex<LockRank::TopicRegistry> topic_registry_mutex_;
    std::condition_variable_any topic_registry_cv_;
    bool topic_registry_degraded_{false};
    std::unordered_map<std::string, RegisteredType> registered_types_;
    std::shared_ptr<TypeIdentityRelations> identity_relations_{
        std::make_shared<TypeIdentityRelations>()};
    std::shared_ptr<ExtensionRuntime> extension_runtime_;
    std::shared_ptr<TypeRegistry> type_registry_;
    std::shared_ptr<ObservabilityRuntime> observability_runtime_;
    std::unordered_map<std::string, RegisteredTopic> topics_;
    std::shared_ptr<DiscoveryGraph> discovery_graph_{std::make_shared<DiscoveryGraph>()};
    std::mutex realtime_monitor_mutex_;
    std::shared_ptr<RealtimeMonitor> realtime_monitor_;
    std::shared_ptr<ContextOutcome> outcome_;
    std::unique_ptr<DiscoveryListener> participant_listener_;
    std::shared_ptr<GraphMetadataTransport> graph_metadata_;
    DiscoveryGraph::Subscription graph_metadata_subscription_;
};

}  // namespace impl
}  // namespace dmw

#endif  // DMW_IMPL__FASTDDS__CONTEXT_HPP_
