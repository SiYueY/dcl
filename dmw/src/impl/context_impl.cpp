#include "impl/context_impl.hpp"
#include "impl/message_type_access.hpp"

#include <cassert>
#include <memory>
#include <limits>
#include <string>
#include <utility>
#include <unordered_set>

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/domain/qos/DomainParticipantQos.hpp>
#include <fastdds/rtps/attributes/HistoryAttributes.h>
#include <fastdds/dds/topic/Topic.hpp>
#include <fastdds/dds/topic/TypeSupport.hpp>

#include "dmw/error.hpp"
#include "dmw/fastdds/message_type.hpp"
#include "impl/context.hpp"
#include "impl/extension_runtime.hpp"
#include "impl/generic_sample_access.hpp"
#include "impl/history_limits.hpp"
#include "impl/identity.hpp"
#include "impl/process_lifetime.hpp"
#include "impl/return_code.hpp"
#include "impl/clock_impl.hpp"
#include "impl/guard_condition_impl.hpp"
#include "impl/name.hpp"
#include "impl/native_deployment.hpp"
#include "impl/remap.hpp"
#include "impl/node_impl.hpp"
#include "impl/parameter_store.hpp"
#include "impl/runtime_type_access.hpp"
#include "impl/type_identity.hpp"
#include "impl/native_profile.hpp"
#include "impl/timer_impl.hpp"
#include "impl/realtime_monitor.hpp"

namespace dmw {

namespace {

class ParticipantCreationGuard {
public:
    ParticipantCreationGuard(
        eprosima::fastdds::dds::DomainParticipantFactory* factory,
        eprosima::fastdds::dds::DomainParticipant* participant,
        std::unique_ptr<impl::DiscoveryListener>& listener,
        impl::ProcessLifetime::RootReservation& reservation) noexcept
    : factory_(factory),
      participant_(participant),
      listener_(&listener),
      reservation_(&reservation) {}

    ~ParticipantCreationGuard() noexcept {
        if (participant_ == nullptr) return;

        bool listener_detached = false;
        try {
            listener_detached = participant_->set_listener(nullptr) ==
                                eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
            if (listener_detached && listener_ != nullptr && *listener_) {
                (*listener_)->close_and_drain();
            }
        } catch (...) {
            listener_detached = false;
        }

        if (!listener_detached) {
            // An unconfirmed detach can leave callbacks entering the listener.
            // Retain its participant and backing without attempting native
            // deletion, just as the normal Context teardown does.
            if (listener_ != nullptr) {
                impl::ProcessLifetime::instance().retain_participant(
                    std::move(*reservation_), participant_, std::move(*listener_));
            } else {
                impl::ProcessLifetime::instance().retain_participant(
                    std::move(*reservation_), participant_);
            }
            return;
        }

        bool deleted = false;
        try {
            const auto contained = participant_->delete_contained_entities();
            const auto participant =
                contained == eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK
                    ? factory_->delete_participant(participant_)
                    : contained;
            deleted = participant == eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
        } catch (...) {
            deleted = false;
        }
        if (!deleted) {
            impl::ProcessLifetime::instance().retain_participant(
                std::move(*reservation_), participant_);
        }
    }

    ParticipantCreationGuard(const ParticipantCreationGuard&) = delete;
    ParticipantCreationGuard& operator=(const ParticipantCreationGuard&) = delete;

    void release() noexcept {
        participant_ = nullptr;
        listener_ = nullptr;
    }

private:
    eprosima::fastdds::dds::DomainParticipantFactory* factory_;
    eprosima::fastdds::dds::DomainParticipant* participant_;
    std::unique_ptr<impl::DiscoveryListener>* listener_;
    impl::ProcessLifetime::RootReservation* reservation_;
};

}  // namespace

namespace impl {

Context::Context(
    eprosima::fastdds::dds::DomainParticipantFactory* factory,
    eprosima::fastdds::dds::DomainParticipant* participant,
    eprosima::fastdds::dds::Publisher* publisher, eprosima::fastdds::dds::Subscriber* subscriber,
    std::uint32_t domain_id, RuntimeMode runtime_mode)
: Context(
      factory, participant, publisher, subscriber, domain_id, runtime_mode,
      eprosima::fastdds::dds::DATAWRITER_QOS_DEFAULT,
      eprosima::fastdds::dds::DATAREADER_QOS_DEFAULT) {}

Context::Context(
    eprosima::fastdds::dds::DomainParticipantFactory* factory,
    eprosima::fastdds::dds::DomainParticipant* participant,
    eprosima::fastdds::dds::Publisher* publisher, eprosima::fastdds::dds::Subscriber* subscriber,
    std::uint32_t domain_id, RuntimeMode runtime_mode,
    eprosima::fastdds::dds::DataWriterQos writer_qos_baseline,
    eprosima::fastdds::dds::DataReaderQos reader_qos_baseline)
: Context(
      factory, participant, publisher, subscriber, domain_id, runtime_mode,
      std::move(writer_qos_baseline), std::move(reader_qos_baseline),
      std::make_shared<DiscoveryGraph>()) {}

Context::Context(
    eprosima::fastdds::dds::DomainParticipantFactory* factory,
    eprosima::fastdds::dds::DomainParticipant* participant,
    eprosima::fastdds::dds::Publisher* publisher, eprosima::fastdds::dds::Subscriber* subscriber,
    std::uint32_t domain_id, RuntimeMode runtime_mode,
    eprosima::fastdds::dds::DataWriterQos writer_qos_baseline,
    eprosima::fastdds::dds::DataReaderQos reader_qos_baseline,
    std::shared_ptr<DiscoveryGraph> discovery_graph, std::shared_ptr<ContextOutcome> outcome,
    EffectiveDeployment deployment, std::shared_ptr<ExtensionRuntime> extension_runtime,
    std::shared_ptr<TypeRegistry> type_registry,
    std::shared_ptr<TypeIdentityRelations> identity_relations,
    std::shared_ptr<ObservabilityRuntime> observability_runtime)
: factory_(factory),
  participant_(participant),
  publisher_(publisher),
  subscriber_(subscriber),
  domain_id_(domain_id),
  runtime_mode_(runtime_mode),
  deployment_(std::move(deployment)),
  writer_qos_baseline_(std::move(writer_qos_baseline)),
  reader_qos_baseline_(std::move(reader_qos_baseline)),
  identity_relations_(
      identity_relations ? std::move(identity_relations)
                         : std::make_shared<TypeIdentityRelations>()),
  extension_runtime_(
      extension_runtime ? std::move(extension_runtime)
                        : std::make_shared<ExtensionRuntime>(ExtensionResourcePolicy{})),
  type_registry_(std::move(type_registry)),
  observability_runtime_(std::move(observability_runtime)),
  discovery_graph_(std::move(discovery_graph)),
  outcome_(outcome ? std::move(outcome) : std::make_shared<ContextOutcome>()) {
    if (!type_registry_) {
        static std::atomic<std::uint64_t> next_fallback_context_id{1000000ULL};
        type_registry_ = std::make_shared<TypeRegistry>(
            next_fallback_context_id.fetch_add(1, std::memory_order_acq_rel), extension_runtime_,
            std::make_shared<TypeIdentityRelations>());
    }
    if (!observability_runtime_) {
        observability_runtime_ = std::make_shared<ObservabilityRuntime>(
            0, ObservabilityOptions{}, runtime_mode_, extension_runtime_, discovery_graph_);
    }
    if (native_profile_enabled())
        history_payload_budget_ = std::make_shared<HistoryPayloadBudget>(
            deployment_.native_limits.max_context_history_payload_bytes);
}

Context::~Context() noexcept {
    shutdown();
    finalize_native();
}

void Context::destroy(Context* context) noexcept {
    if (context == nullptr) return;
    context->shutdown();
    context->finalize_native();
    if (!context->outcome_->has_fault()) delete context;
}

void Context::finalize_native() noexcept {
    std::lock_guard teardown_lock(teardown_mutex_);
    if (observability_runtime_) observability_runtime_->stop_and_drain();
    // Metadata cleanup can itself report a native fault. Its root transfer
    // uses native_root_mutex_, independently of this finalization owner.
    close_graph_metadata_transport();
    std::lock_guard root_lock(native_root_mutex_);
    if (native_finalized_) return;
    native_finalized_ = true;
    if (participant_ != nullptr) {
        // The graph metadata transport must stop publishing and drain its
        // reader listener before any contained entity is deleted.
        if (outcome_->has_fault()) {
            ProcessLifetime::instance().retain_participant(
                std::move(root_reservation_), participant_, std::move(participant_listener_), this);
            participant_ = nullptr;
            publisher_ = nullptr;
            subscriber_ = nullptr;
            return;
        }
        bool listener_safe_to_destroy = participant_listener_ == nullptr;
        if (participant_listener_) {
            try {
                listener_safe_to_destroy = participant_->set_listener(nullptr) ==
                                           eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
            } catch (...) {
                listener_safe_to_destroy = false;
            }
            if (listener_safe_to_destroy) participant_listener_->close_and_drain();
        }
        if (!listener_safe_to_destroy) {
            // An unconfirmed detach leaves Fast DDS free to enter the
            // listener.  Do not attempt contained-entity or participant
            // deletion in that context: retain both at the process barrier.
            ProcessLifetime::instance().retain_participant(
                std::move(root_reservation_), participant_, std::move(participant_listener_), this);
            participant_ = nullptr;
            publisher_ = nullptr;
            subscriber_ = nullptr;
            return;
        }
        bool deleted = false;
        try {
            const auto contained = participant_->delete_contained_entities();
            if (contained == eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                deleted = factory_->delete_participant(participant_) ==
                          eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
            }
        } catch (...) {
        }
        if (!deleted) {
            ProcessLifetime::instance().retain_participant(
                std::move(root_reservation_), participant_, std::move(participant_listener_), this);
        } else {
            participant_listener_.reset();
        }
        participant_ = nullptr;
        publisher_ = nullptr;
        subscriber_ = nullptr;
    }
    if (!outcome_->has_fault()) {
        root_reservation_ = {};
        outcome_->destroyed();
    }
}

Result<void> Context::install_graph_metadata_transport() {
    if (runtime_mode_ != RuntimeMode::ROS2) return Result<void>::success();
    const auto operation = try_acquire_operation();
    if (!operation) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto transport = GraphMetadataTransport::create(*this, discovery_graph_);
    if (!transport) {
        return Result<void>::failure(std::move(transport.error()));
    }
    graph_metadata_ = std::move(transport.value());
    // Every committed local graph change republishes the complete participant
    // snapshot; the payload is self-contained, so no delta replay is needed.
    const std::weak_ptr<GraphMetadataTransport> weak_transport = graph_metadata_;
    graph_metadata_subscription_ = discovery_graph_->subscribe([weak_transport](std::uint64_t) {
        // A remote snapshot only changes remote state, so it must not
        // trigger a republish of our own snapshot (and must never publish
        // from the Fast DDS listener thread).
        if (graph_metadata_remote_update_in_progress()) return;
        if (const auto transport = weak_transport.lock()) {
            transport->publish_local_snapshot();
        }
    });
    if (!graph_metadata_subscription_) {
        close_graph_metadata_transport();
        return Result<void>::failure(Error(
            ErrorCode::ResourceExhausted, "DiscoveryGraph rejected the metadata subscription"));
    }
    graph_metadata_->publish_local_snapshot();
    return Result<void>::success();
}

void Context::close_graph_metadata_transport() noexcept {
    graph_metadata_subscription_.close_and_drain();
    if (graph_metadata_) graph_metadata_->close();
    graph_metadata_.reset();
}

eprosima::fastdds::dds::DomainParticipant* Context::participant() const noexcept {
    return participant_;
}

eprosima::fastdds::dds::Publisher* Context::publisher() const noexcept { return publisher_; }

eprosima::fastdds::dds::Subscriber* Context::subscriber() const noexcept { return subscriber_; }

std::uint32_t Context::domain_id() const noexcept { return domain_id_; }

RuntimeMode Context::runtime_mode() const noexcept { return runtime_mode_; }

const eprosima::fastdds::dds::DataWriterQos& Context::writer_qos_baseline() const noexcept {
    return writer_qos_baseline_;
}

const eprosima::fastdds::dds::DataReaderQos& Context::reader_qos_baseline() const noexcept {
    return reader_qos_baseline_;
}

Topic::~Topic() noexcept { reset(); }

TypeRegistration::~TypeRegistration() noexcept { reset(); }

TypeRegistration::TypeRegistration(TypeRegistration&& other) noexcept
: context_(std::exchange(other.context_, nullptr)), type_name_(std::move(other.type_name_)) {}

TypeRegistration& TypeRegistration::operator=(TypeRegistration&& other) noexcept {
    if (this != &other) {
        reset();
        context_ = std::exchange(other.context_, nullptr);
        type_name_ = std::move(other.type_name_);
    }
    return *this;
}

void TypeRegistration::reset() noexcept {
    if (context_ != nullptr) {
        context_->release_type(std::move(type_name_));
        context_ = nullptr;
    }
}

void TypeRegistration::disarm() noexcept {
    context_ = nullptr;
    type_name_.clear();
}

Topic::Topic(Topic&& other) noexcept
: context_(std::exchange(other.context_, nullptr)),
  topic_(std::exchange(other.topic_, nullptr)),
  topic_name_(std::move(other.topic_name_)),
  type_registration_(std::move(other.type_registration_)) {}

Topic& Topic::operator=(Topic&& other) noexcept {
    if (this != &other) {
        reset();
        context_ = std::exchange(other.context_, nullptr);
        topic_ = std::exchange(other.topic_, nullptr);
        topic_name_ = std::move(other.topic_name_);
        type_registration_ = std::move(other.type_registration_);
    }
    return *this;
}

void Topic::reset() noexcept {
    if (context_ != nullptr) {
        const bool topic_deleted = context_->release_topic(std::move(topic_name_));
        context_ = nullptr;
        topic_ = nullptr;
        if (!topic_deleted) {
            // An unresolved DDS Topic may still refer to its TypeSupport.
            // Keep the registry reference as a deliberate safety retention.
            type_registration_.disarm();
        }
    }
    type_registration_.reset();
}

bool Context::is_shutdown() const noexcept {
    return shutdown_.load(std::memory_order_acquire) || outcome_->has_fault();
}

bool Context::is_shutdown_complete() const noexcept {
    return shutdown_complete_.load(std::memory_order_acquire);
}

Context::OperationGuard::~OperationGuard() noexcept {
    if (context_ != nullptr) {
        context_->retire_operation();
    }
}

Context::OperationGuard::OperationGuard(OperationGuard&& other) noexcept
: context_(std::exchange(other.context_, nullptr)) {}

Context::OperationGuard& Context::OperationGuard::operator=(OperationGuard&& other) noexcept {
    if (this != &other) {
        if (context_ != nullptr) {
            context_->retire_operation();
        }
        context_ = std::exchange(other.context_, nullptr);
    }
    return *this;
}

Result<eprosima::fastdds::dds::DataWriterQos> Context::writer_qos(
    const MessageType& type, const Qos& requested) const {
    auto qos = to_writer_qos(requested, runtime_mode_, writer_qos_baseline_);
    if (!qos) return qos;
    // A generated getKey callback alone does not establish the effective
    // recursive key profile. S2-10 must qualify it before native publication.
    if (dmw::impl::MessageTypeAccess::codec(type)->m_isGetKeyDefined)
        return decltype(qos)::failure(
            Error(ErrorCode::Unsupported, "Native keyed publication has not been qualified"));
    auto result = apply_history_count_limits(
        qos.value(), deployment_.native_limits,
        dmw::impl::MessageTypeAccess::codec(type)->m_isGetKeyDefined,
        requested.max_blocking_time());
    if (!result) return decltype(qos)::failure(std::move(result.error()));
    if (native_profile_enabled()) {
        qos.value().endpoint().history_memory_policy =
            eprosima::fastrtps::rtps::DYNAMIC_RESERVE_MEMORY_MODE;
        qos.value().data_sharing().off();
        qos.value().publish_mode().kind = eprosima::fastdds::dds::SYNCHRONOUS_PUBLISH_MODE;
    }
    return qos;
}

Result<eprosima::fastdds::dds::DataReaderQos> Context::reader_qos(
    const MessageType& type, const Qos& requested) const {
    auto qos = to_reader_qos(requested, runtime_mode_, reader_qos_baseline_);
    if (!qos) return qos;
    // Native keyed history recovery still requires its controlled dependency
    // qualification. Do not enable receive merely because a codec has getKey.
    if (dmw::impl::MessageTypeAccess::codec(type)->m_isGetKeyDefined)
        return decltype(qos)::failure(
            Error(ErrorCode::Unsupported, "Native keyed receive has not been qualified"));
    auto result = apply_history_count_limits(
        qos.value(), deployment_.native_limits,
        dmw::impl::MessageTypeAccess::codec(type)->m_isGetKeyDefined,
        requested.max_blocking_time());
    if (!result) return decltype(qos)::failure(std::move(result.error()));
    if (native_profile_enabled()) {
        qos.value().endpoint().history_memory_policy =
            eprosima::fastrtps::rtps::DYNAMIC_RESERVE_MEMORY_MODE;
        qos.value().data_sharing().off();
    }
    return qos;
}

Result<eprosima::fastdds::dds::DataWriterQos> Context::generic_writer_qos(
    const RuntimeType& type, const Qos& requested) const {
    const auto& model = detail::RuntimeTypeAccess::model(type);
    if (!model) {
        return Result<eprosima::fastdds::dds::DataWriterQos>::failure(
            Error(ErrorCode::InvalidArgument, "RuntimeType model is unavailable"));
    }
    auto qos = to_writer_qos(requested, runtime_mode_, writer_qos_baseline_);
    if (!qos) return qos;
    if (model->has_key_members()) {
        return decltype(qos)::failure(
            Error(ErrorCode::Unsupported, "Native keyed publication has not been qualified"));
    }
    auto result = apply_history_count_limits(
        qos.value(), deployment_.native_limits, false, requested.max_blocking_time());
    if (!result) return decltype(qos)::failure(std::move(result.error()));
    if (native_profile_enabled()) {
        qos.value().endpoint().history_memory_policy =
            eprosima::fastrtps::rtps::DYNAMIC_RESERVE_MEMORY_MODE;
        qos.value().data_sharing().off();
        qos.value().publish_mode().kind = eprosima::fastdds::dds::SYNCHRONOUS_PUBLISH_MODE;
    }
    return qos;
}

Result<eprosima::fastdds::dds::DataReaderQos> Context::generic_reader_qos(
    const RuntimeType& type, const Qos& requested) const {
    const auto& model = detail::RuntimeTypeAccess::model(type);
    if (!model) {
        return Result<eprosima::fastdds::dds::DataReaderQos>::failure(
            Error(ErrorCode::InvalidArgument, "RuntimeType model is unavailable"));
    }
    auto qos = to_reader_qos(requested, runtime_mode_, reader_qos_baseline_);
    if (!qos) return qos;
    if (model->has_key_members()) {
        return decltype(qos)::failure(
            Error(ErrorCode::Unsupported, "Native keyed receive has not been qualified"));
    }
    auto result = apply_history_count_limits(
        qos.value(), deployment_.native_limits, false, requested.max_blocking_time());
    if (!result) return decltype(qos)::failure(std::move(result.error()));
    if (native_profile_enabled()) {
        qos.value().endpoint().history_memory_policy =
            eprosima::fastrtps::rtps::DYNAMIC_RESERVE_MEMORY_MODE;
        qos.value().data_sharing().off();
    }
    return qos;
}

Context::OperationGuard Context::try_acquire_operation() noexcept {
    std::lock_guard lock(operation_mutex_);
    if (is_shutdown()) {
        return OperationGuard{};
    }
    ++active_operations_;
    return OperationGuard(this);
}

bool Context::try_commit_creation(const OperationGuard& creation) noexcept {
    std::lock_guard lock(operation_mutex_);
    return creation.context_ == this && !is_shutdown();
}

Context::OperationGuard Context::acquire_cleanup() noexcept {
    std::lock_guard lock(operation_mutex_);
    ++active_operations_;
    return OperationGuard(this);
}

EntityReservation::~EntityReservation() noexcept { reset(); }

EntityReservation& EntityReservation::operator=(EntityReservation&& other) noexcept {
    if (this != &other) {
        reset();
        context_ = std::exchange(other.context_, nullptr);
        kind_ = other.kind_;
        count_ = other.count_;
    }
    return *this;
}

void EntityReservation::reset() noexcept {
    if (context_) {
        context_->release_entities(kind_, count_);
        context_ = nullptr;
    }
}

Result<EntityReservation> Context::reserve_entities(EntityKind kind, std::size_t count) {
    std::lock_guard lock(operation_mutex_);
    if (is_shutdown()) {
        return Result<EntityReservation>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    if (count == 0 || (kind != EntityKind::Node && kind != EntityKind::Endpoint)) {
        return Result<EntityReservation>::failure(
            Error(ErrorCode::InvalidArgument, "Invalid entity reservation"));
    }
    auto& used = kind == EntityKind::Node ? reserved_nodes_ : reserved_endpoints_;
    const auto limit = kind == EntityKind::Node ? deployment_.native_limits.max_nodes
                                                : deployment_.native_limits.max_endpoints;
    if (count > limit - used) {
        return Result<EntityReservation>::failure(
            Error(ErrorCode::ResourceExhausted, "Context entity quota is exhausted"));
    }
    used += count;
    return Result<EntityReservation>::success(EntityReservation(*this, kind, count));
}

void Context::release_entities(EntityKind kind, std::size_t count) noexcept {
    std::lock_guard lock(operation_mutex_);
    // A failed release transfers the native root to its safety owner. Its
    // native entities remain charged instead of making capacity reusable.
    if (outcome_->has_fault()) return;
    auto& used = kind == EntityKind::Node ? reserved_nodes_ : reserved_endpoints_;
    assert(used >= count);
    used -= count;
}

void Context::complete_shutdown_if_drained() noexcept {
    // The caller holds operation_mutex_. Notifications and admitted operations
    // must both settle before a logical terminal becomes observable.
    if (shutdown_notifications_complete_ && active_operations_ == 0) {
        outcome_->complete_shutdown();
        shutdown_complete_.store(true, std::memory_order_release);
        operation_cv_.notify_all();
    }
}

void Context::retire_operation() noexcept {
    std::lock_guard lock(operation_mutex_);
    --active_operations_;
    complete_shutdown_if_drained();
}

void Context::request_shutdown() noexcept {
    {
        std::lock_guard lock(operation_mutex_);
        if (shutdown_started_) return;
        shutdown_started_ = true;
        shutdown_.store(true, std::memory_order_release);
        outcome_->begin_shutdown();
    }
    if (type_registry_) type_registry_->shutdown();
    if (observability_runtime_) observability_runtime_->stop_and_drain();

    decltype(shutdown_children_) children;
    {
        std::lock_guard lock(shutdown_children_mutex_);
        shutdown_execution_state_ = ShutdownExecutionState::RequestingChildren;
        for (const auto& entry : shutdown_children_) {
            entry.second->requested = true;
        }
        children.swap(shutdown_children_);
    }
    // A child acknowledges the shutdown request by returning from its
    // callback.  Holding a shared record means concurrent unregistration
    // cannot cancel a request already committed to this shutdown attempt.
    for (const auto& entry : children) {
        const auto& child = entry.second;
        try {
            child->callback();
        } catch (...) {
            // Shutdown is noexcept. A best-effort notification must not prevent
            // later waitables from observing the terminal Context context.
        }
        {
            std::lock_guard lock(shutdown_children_mutex_);
            child->acknowledged = true;
        }
    }
    {
        std::lock_guard lock(shutdown_children_mutex_);
        shutdown_execution_state_ = ShutdownExecutionState::Draining;
        shutdown_execution_state_ = ShutdownExecutionState::Complete;
    }
    std::lock_guard lock(operation_mutex_);
    shutdown_notifications_complete_ = true;
    complete_shutdown_if_drained();
}

void Context::shutdown() noexcept {
    request_shutdown();
    std::unique_lock lock(operation_mutex_);
    operation_cv_.wait(lock, [this] { return is_shutdown_complete(); });
    lock.unlock();
    if (graph_metadata_) graph_metadata_->stop_publisher();
    std::shared_ptr<RealtimeMonitor> monitor;
    {
        std::lock_guard monitor_lock(realtime_monitor_mutex_);
        monitor = realtime_monitor_;
    }
    if (monitor) monitor->stop();
}

Result<std::shared_ptr<RealtimeMonitor>> Context::realtime_monitor() {
    std::lock_guard lock(realtime_monitor_mutex_);
    if (is_shutdown())
        return Result<std::shared_ptr<RealtimeMonitor>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    if (!realtime_monitor_) {
        auto created = RealtimeMonitor::create();
        if (!created) return created;
        realtime_monitor_ = std::move(created.value());
    }
    return Result<std::shared_ptr<RealtimeMonitor>>::success(realtime_monitor_);
}

void Context::record_native_fault() noexcept {
    {
        // Fault closure and factory publication share the admission domain.
        std::lock_guard lock(operation_mutex_);
        const bool pending_work = active_operations_ != 0;
        outcome_->record_fault(pending_work);
        if (pending_work) shutdown_complete_.store(false, std::memory_order_release);
        shutdown_.store(true, std::memory_order_release);
    }
    // Serialize the root transfer against explicit finalization. The transfer
    // owns no native calls and uses only bookkeeping reserved before creation.
    {
        std::lock_guard root_lock(native_root_mutex_);
        if (root_reservation_ && participant_ != nullptr) {
            ProcessLifetime::instance().retain_participant(
                std::move(root_reservation_), participant_, std::move(participant_listener_), this);
            native_finalized_ = true;
        }
    }
    request_shutdown();
}

std::uint64_t Context::register_shutdown_callback(std::function<void()> callback) {
    std::lock_guard lock(shutdown_children_mutex_);
    if (is_shutdown() || next_shutdown_callback_id_ == 0) {
        return 0;
    }
    const auto id = next_shutdown_callback_id_++;
    shutdown_children_.emplace(id, std::make_shared<ShutdownChild>(std::move(callback)));
    return id;
}

void Context::unregister_shutdown_callback(std::uint64_t id) noexcept {
    if (id == 0) {
        return;
    }
    std::lock_guard lock(shutdown_children_mutex_);
    shutdown_children_.erase(id);
}

Result<TypeRegistration> Context::acquire_type(const MessageType& type) {
    if (type_registry_) type_registry_->observe_static_type(type);
    const std::string type_name(type.type_name());
    const auto pubsub_type = dmw::fastdds::MessageTypeAdapter::pubsub_type(type);
    eprosima::fastdds::dds::TypeSupport native_support;
    {
        std::unique_lock lock(type_registry_mutex_);
        while (true) {
            if (!identity_relations_->consistent(type.identity()))
                return Result<TypeRegistration>::failure(
                    Error(ErrorCode::TypeMismatch, "Complete/Minimal identity pair conflicts"));
            const auto type_it = registered_types_.find(type_name);
            if (type_it == registered_types_.end()) {
                registered_types_.emplace(
                    type_name,
                    RegisteredType(
                        type, pubsub_type, deployment_.native_limits.max_serialized_bytes,
                        identity_relations_));
                native_support = registered_types_.at(type_name).native_support;
                break;
            }
            const auto match = identity_relations_->compare(
                *type_it->second.identity_facts, type.identity(), type.identity());
            if (match == TypeIdentityMatch::Different) {
                return Result<TypeRegistration>::failure(
                    Error(ErrorCode::TypeMismatch, "DDS wire type name has a different structure"));
            }
            if (type_it->second.is_generic) {
                if (match != TypeIdentityMatch::Same) {
                    return Result<TypeRegistration>::failure(Error(
                        ErrorCode::TypeMismatch,
                        "Typed endpoint cannot share generic type without provable identity match"));
                }
            } else if (
                (!type_it->second.pubsub_type || *type_it->second.pubsub_type != pubsub_type) &&
                match != TypeIdentityMatch::Same) {
                return Result<TypeRegistration>::failure(
                    Error(ErrorCode::TypeMismatch, "DDS wire type name has a different binding"));
            }
            const auto& existing = type_it->second.native_support;
            const auto& incoming = dmw::impl::MessageTypeAccess::codec(type);
            if (existing->m_isGetKeyDefined != incoming->m_isGetKeyDefined)
                return Result<TypeRegistration>::failure(
                    Error(ErrorCode::TypeMismatch, "DDS type key profile differs"));
            if (!type_it->second.is_generic &&
                (incoming->m_typeSize > existing->m_typeSize ||
                 incoming->is_bounded() != existing->is_bounded()))
                return Result<TypeRegistration>::failure(Error(
                    ErrorCode::Unsupported, "Provider exceeds the registered capacity contract"));
            if (type_it->second.phase == RegistryEntryPhase::Active) {
                if (!identity_relations_->learn(*type_it->second.identity_facts, type.identity()))
                    return Result<TypeRegistration>::failure(
                        Error(ErrorCode::TypeMismatch, "Complete/Minimal identity pair conflicts"));
                ++type_it->second.endpoint_reference_count;
                return Result<TypeRegistration>::success(TypeRegistration(this, type_name));
            }
            if (type_it->second.phase == RegistryEntryPhase::Orphaned) {
                return Result<TypeRegistration>::failure(
                    Error(ErrorCode::DDSError, "DDS type registration context is indeterminate"));
            }
            type_registry_cv_.wait(lock);
        }
    }

    eprosima::fastrtps::types::ReturnCode_t result;
    try {
        result = participant_->register_type(native_support);
    } catch (...) {
        {
            std::lock_guard lock(type_registry_mutex_);
            const auto type_it = registered_types_.find(type_name);
            if (type_it != registered_types_.end()) {
                type_it->second.phase = RegistryEntryPhase::Orphaned;
            }
        }
        type_registry_cv_.notify_all();
        record_native_fault();
        throw;
    }

    {
        std::lock_guard lock(type_registry_mutex_);
        const auto type_it = registered_types_.find(type_name);
        if (result == eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
            type_it->second.phase = RegistryEntryPhase::Active;
            type_it->second.endpoint_reference_count = 1;
        } else {
            registered_types_.erase(type_it);
        }
    }
    type_registry_cv_.notify_all();
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<TypeRegistration>::failure(
            to_error(result, "Fast DDS failed to register the message type"));
    }
    return Result<TypeRegistration>::success(TypeRegistration(this, type_name));
}

Result<TypeRegistration> Context::acquire_generic_type(const RuntimeType& type) {
    const auto& id = type.identity();
    if (!id.valid() || id.level() == TypeIdentityLevel::NameOnly) {
        return Result<TypeRegistration>::failure(Error(
            ErrorCode::InvalidArgument,
            "Generic endpoint requires a resolved non-NameOnly TypeIdentity"));
    }
    const auto& model = detail::RuntimeTypeAccess::model(type);
    if (!model) {
        return Result<TypeRegistration>::failure(
            Error(ErrorCode::InvalidArgument, "RuntimeType model is unavailable"));
    }
    const std::string type_name(id.wire_type_name());
    eprosima::fastdds::dds::TypeSupport native_support;
    {
        std::unique_lock lock(type_registry_mutex_);
        while (true) {
            if (!identity_relations_->consistent(id)) {
                return Result<TypeRegistration>::failure(
                    Error(ErrorCode::TypeMismatch, "Complete/Minimal identity pair conflicts"));
            }
            const auto type_it = registered_types_.find(type_name);
            if (type_it == registered_types_.end()) {
                registered_types_.emplace(
                    type_name,
                    RegisteredType(
                        type, deployment_.native_limits.max_serialized_bytes, identity_relations_));
                native_support = registered_types_.at(type_name).native_support;
                break;
            }
            const auto match =
                identity_relations_->compare(*type_it->second.identity_facts, id, id);
            if (match != TypeIdentityMatch::Same) {
                return Result<TypeRegistration>::failure(
                    Error(ErrorCode::TypeMismatch, "DDS wire type name has a different structure"));
            }
            if (type_it->second.native_support->m_isGetKeyDefined != model->has_key_members()) {
                return Result<TypeRegistration>::failure(
                    Error(ErrorCode::TypeMismatch, "DDS type key profile differs"));
            }
            if (type_it->second.phase == RegistryEntryPhase::Active) {
                if (!identity_relations_->learn(*type_it->second.identity_facts, id)) {
                    return Result<TypeRegistration>::failure(
                        Error(ErrorCode::TypeMismatch, "Complete/Minimal identity pair conflicts"));
                }
                ++type_it->second.endpoint_reference_count;
                return Result<TypeRegistration>::success(TypeRegistration(this, type_name));
            }
            if (type_it->second.phase == RegistryEntryPhase::Orphaned) {
                return Result<TypeRegistration>::failure(
                    Error(ErrorCode::DDSError, "DDS type registration context is indeterminate"));
            }
            type_registry_cv_.wait(lock);
        }
    }

    eprosima::fastrtps::types::ReturnCode_t result;
    try {
        result = participant_->register_type(native_support);
    } catch (...) {
        {
            std::lock_guard lock(type_registry_mutex_);
            const auto type_it = registered_types_.find(type_name);
            if (type_it != registered_types_.end()) {
                type_it->second.phase = RegistryEntryPhase::Orphaned;
            }
        }
        type_registry_cv_.notify_all();
        record_native_fault();
        throw;
    }

    {
        std::lock_guard lock(type_registry_mutex_);
        const auto type_it = registered_types_.find(type_name);
        if (result == eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
            type_it->second.phase = RegistryEntryPhase::Active;
            type_it->second.endpoint_reference_count = 1;
        } else {
            registered_types_.erase(type_it);
        }
    }
    type_registry_cv_.notify_all();
    if (result != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<TypeRegistration>::failure(
            to_error(result, "Fast DDS failed to register the generic type"));
    }
    return Result<TypeRegistration>::success(TypeRegistration(this, type_name));
}

Result<Topic> Context::acquire_topic(
    const MessageType& type, const std::string& dds_topic_name, const Qos&) {
    const std::string type_name(type.type_name());
    auto type_registration = acquire_type(type);
    if (!type_registration) return Result<Topic>::failure(std::move(type_registration.error()));
    return acquire_topic_with_registration(
        std::move(type_registration.value()), type_name, dds_topic_name);
}

Result<Topic> Context::acquire_generic_topic(
    const RuntimeType& type, const std::string& dds_topic_name, const Qos&) {
    const std::string type_name(type.identity().wire_type_name());
    auto type_registration = acquire_generic_type(type);
    if (!type_registration) return Result<Topic>::failure(std::move(type_registration.error()));
    return acquire_topic_with_registration(
        std::move(type_registration.value()), type_name, dds_topic_name);
}

Result<Topic> Context::acquire_topic_with_registration(
    TypeRegistration type_registration, const std::string& type_name,
    const std::string& dds_topic_name) {
    bool create_topic = false;
    {
        std::unique_lock lock(topic_registry_mutex_);
        while (true) {
            if (topic_registry_degraded_) {
                return Result<Topic>::failure(
                    Error(ErrorCode::DDSError, "DDS topic registry is degraded"));
            }
            const auto topic_it = topics_.find(dds_topic_name);
            if (topic_it == topics_.end()) {
                topics_.emplace(dds_topic_name, RegisteredTopic(type_name));
                create_topic = true;
                break;
            }
            if (topic_it->second.wire_type_name != type_name) {
                return Result<Topic>::failure(
                    Error(ErrorCode::TypeMismatch, "DDS topic already has a different wire type"));
            }
            if (topic_it->second.phase == RegistryEntryPhase::Active) {
                ++topic_it->second.endpoint_reference_count;
                return Result<Topic>::success(Topic(
                    this, topic_it->second.topic, dds_topic_name, std::move(type_registration)));
            }
            if (topic_it->second.phase == RegistryEntryPhase::Orphaned) {
                return Result<Topic>::failure(
                    Error(ErrorCode::DDSError, "DDS topic creation context is indeterminate"));
            }
            topic_registry_cv_.wait(lock);
        }
    }

    if (create_topic) {
        eprosima::fastdds::dds::Topic* topic = nullptr;
        try {
            topic = participant_->create_topic(
                dds_topic_name, type_name, eprosima::fastdds::dds::TOPIC_QOS_DEFAULT);
        } catch (...) {
            {
                std::lock_guard lock(topic_registry_mutex_);
                const auto topic_it = topics_.find(dds_topic_name);
                if (topic_it != topics_.end()) {
                    topic_it->second.phase = RegistryEntryPhase::Orphaned;
                }
            }
            topic_registry_cv_.notify_all();
            // A throwing Fast DDS create call can leave an indeterminate DDS
            // side effect.  Retain its TypeSupport until Context teardown.
            type_registration.disarm();
            record_native_fault();
            throw;
        }

        {
            std::lock_guard lock(topic_registry_mutex_);
            const auto topic_it = topics_.find(dds_topic_name);
            if (topic == nullptr) {
                topics_.erase(topic_it);
            } else {
                topic_it->second.topic = topic;
                topic_it->second.phase = RegistryEntryPhase::Active;
                topic_it->second.endpoint_reference_count = 1;
            }
        }
        topic_registry_cv_.notify_all();
        if (topic == nullptr) {
            return Result<Topic>::failure(
                Error(ErrorCode::DDSError, "Fast DDS failed to create the topic"));
        }
        return Result<Topic>::success(
            Topic(this, topic, dds_topic_name, std::move(type_registration)));
    }

    return Result<Topic>::failure(
        Error(ErrorCode::DDSError, "DDS topic creation did not complete"));
}

bool Context::release_topic(std::string topic_name) noexcept {
    if (outcome_->has_fault()) return false;
    eprosima::fastdds::dds::Topic* topic = nullptr;
    {
        std::lock_guard lock(topic_registry_mutex_);
        const auto topic_it = topics_.find(topic_name);
        if (topic_it == topics_.end() || topic_it->second.endpoint_reference_count == 0) {
            return false;
        }
        --topic_it->second.endpoint_reference_count;
        if (topic_it->second.endpoint_reference_count != 0 ||
            topic_it->second.phase != RegistryEntryPhase::Active) {
            return topic_it->second.phase == RegistryEntryPhase::Active;
        }
        topic_it->second.phase = RegistryEntryPhase::Retiring;
        topic = topic_it->second.topic;
    }

    bool deleted = false;
    try {
        deleted = participant_->delete_topic(topic) ==
                  eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
    } catch (...) {
        deleted = false;
    }
    if (!deleted) {
        {
            std::lock_guard lock(topic_registry_mutex_);
            const auto topic_it = topics_.find(topic_name);
            if (topic_it != topics_.end()) {
                topic_it->second.phase = RegistryEntryPhase::Orphaned;
            }
        }
        topic_registry_cv_.notify_all();
        record_native_fault();
        return false;
    }

    {
        std::lock_guard lock(topic_registry_mutex_);
        const auto topic_it = topics_.find(topic_name);
        if (topic_it != topics_.end()) {
            topics_.erase(topic_it);
        }
    }
    topic_registry_cv_.notify_all();
    return true;
}

void Context::release_type(std::string type_name) noexcept {
    if (outcome_->has_fault()) return;
    bool unregister_type = false;
    {
        std::lock_guard lock(type_registry_mutex_);
        const auto type_it = registered_types_.find(type_name);
        if (type_it == registered_types_.end() || type_it->second.endpoint_reference_count == 0) {
            return;
        }
        --type_it->second.endpoint_reference_count;
        if (type_it->second.endpoint_reference_count != 0 ||
            type_it->second.phase != RegistryEntryPhase::Active) {
            return;
        }
        type_it->second.phase = RegistryEntryPhase::Retiring;
        unregister_type = true;
    }
    if (!unregister_type) return;

    bool unregistered = false;
    try {
        unregistered = participant_->unregister_type(type_name) ==
                       eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
    } catch (...) {
        unregistered = false;
    }
    {
        std::lock_guard lock(type_registry_mutex_);
        const auto type_it = registered_types_.find(type_name);
        if (type_it == registered_types_.end()) {
            return;
        }
        if (unregistered) {
            registered_types_.erase(type_it);
        } else {
            type_it->second.phase = RegistryEntryPhase::Orphaned;
        }
    }
    type_registry_cv_.notify_all();
    if (!unregistered) record_native_fault();
}

}  // namespace impl

Result<std::unique_ptr<Context>> Context::Impl::create(const ContextOptions& options) {
    if (impl::native_profile_enabled() && !impl::native_profile_available())
        return Result<std::unique_ptr<Context>>::failure(
            Error(ErrorCode::Unsupported, "Loaded Fast DDS lacks the required controlled profile"));
    if (options.runtime_mode != RuntimeMode::DDS && options.runtime_mode != RuntimeMode::ROS2) {
        return Result<std::unique_ptr<Context>>::failure(
            Error(ErrorCode::InvalidArgument, "Invalid RuntimeMode"));
    }
    auto ext_policy_valid = impl::validate_extension_resource_policy(options.extension_resources);
    if (!ext_policy_valid) {
        return Result<std::unique_ptr<Context>>::failure(std::move(ext_policy_valid.error()));
    }
    auto obs_valid = impl::validate_observability_options(options.observability);
    if (!obs_valid) {
        return Result<std::unique_ptr<Context>>::failure(std::move(obs_valid.error()));
    }
    auto reservation = impl::ProcessLifetime::instance().reserve_root();
    if (!reservation) {
        return Result<std::unique_ptr<Context>>::failure(
            Error(ErrorCode::ProtocolFault, "Native resource fault prevents new Context creation"));
    }
    auto deployment =
        impl::prepare_deployment(options.deployment, options.native_limits, options.runtime_mode);
    if (!deployment)
        return Result<std::unique_ptr<Context>>::failure(std::move(deployment.error()));
    if (impl::native_profile_enabled() &&
        options.native_limits.max_serialized_bytes > std::numeric_limits<std::uint32_t>::max() - 7U)
        return Result<std::unique_ptr<Context>>::failure(Error(
            ErrorCode::InvalidArgument, "Native fragment capacity cannot represent payload limit"));
    auto& qos = deployment.value().qos;
    if (!options.participant_name.empty()) {
        qos.name(options.participant_name);
    }
    qos.wire_protocol().builtin.typelookup_config.use_client = true;
    qos.wire_protocol().builtin.typelookup_config.use_server = true;
    impl::apply_local_statistics_qos(qos, options.observability);

    static std::atomic<std::uint64_t> next_context_id{1};
    const std::uint64_t context_id = next_context_id.fetch_add(1, std::memory_order_acq_rel);
    auto identity_relations = std::make_shared<impl::TypeIdentityRelations>();
    auto extension_runtime = std::make_shared<impl::ExtensionRuntime>(options.extension_resources);
    auto type_registry = std::make_shared<impl::TypeRegistry>(
        context_id, extension_runtime, std::make_shared<impl::TypeIdentityRelations>());
    const std::weak_ptr<impl::TypeRegistry> weak_type_registry = type_registry;

    auto discovery_graph = std::make_shared<impl::DiscoveryGraph>();
    auto observability_runtime = std::make_shared<impl::ObservabilityRuntime>(
        context_id, options.observability, options.runtime_mode, extension_runtime,
        discovery_graph);
    const std::weak_ptr<impl::ObservabilityRuntime> weak_observability = observability_runtime;
    auto participant_listener = std::make_unique<impl::DiscoveryListener>(
        discovery_graph,
        [weak_type_registry](
            const TypeIdentity& id, const eprosima::fastrtps::types::TypeInformation* info) {
            if (auto reg = weak_type_registry.lock()) {
                reg->observe_discovered_type(id, info);
            }
        },
        [weak_observability](
            const eprosima::fastrtps::rtps::GUID_t& guid,
            const eprosima::fastrtps::ResourceLimitedVector<eprosima::fastrtps::rtps::Locator_t>&
                default_unicast,
            const eprosima::fastrtps::ResourceLimitedVector<eprosima::fastrtps::rtps::Locator_t>&
                meta_unicast,
            bool removed) {
            if (auto obs = weak_observability.lock()) {
                std::vector<LocatorKey> locs;
                if (!removed) {
                    for (const auto& l : default_unicast) {
                        if (auto k = impl::locator_key_from_rtps(l)) locs.push_back(k.value());
                    }
                    for (const auto& l : meta_unicast) {
                        if (auto k = impl::locator_key_from_rtps(l)) locs.push_back(k.value());
                    }
                }
                obs->observe_participant_locators(impl::to_gid(guid), locs, removed);
            }
        });
    participant_listener->activate();

    eprosima::fastdds::dds::DomainParticipantFactory* factory;
    eprosima::fastdds::dds::DomainParticipant* participant;
    bool native_creation_started = false;
    try {
        // Fast DDS 2.6 loads factory defaults on first use without its own
        // load-once mutex. Serialize DCL factory configuration transactions.
        // This is independent of the process retention/admission mutex.
        static std::mutex factory_configuration_mutex;
        std::lock_guard lock(factory_configuration_mutex);
        factory = eprosima::fastdds::dds::DomainParticipantFactory::get_instance();
        native_creation_started = true;
        participant =
            factory->create_participant(options.domain_id, qos, participant_listener.get());
    } catch (...) {
        if (native_creation_started) {
            impl::ProcessLifetime::instance().retain_unknown_participant(
                std::move(reservation), std::move(participant_listener));
        }
        throw;
    }
    if (participant == nullptr) {
        return Result<std::unique_ptr<Context>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to create a DomainParticipant"));
    }
    ParticipantCreationGuard participant_guard(
        factory, participant, participant_listener, reservation);

    auto* publisher = participant->create_publisher(eprosima::fastdds::dds::PUBLISHER_QOS_DEFAULT);
    auto* subscriber =
        participant->create_subscriber(eprosima::fastdds::dds::SUBSCRIBER_QOS_DEFAULT);
    if (publisher == nullptr || subscriber == nullptr) {
        return Result<std::unique_ptr<Context>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to create a Context container"));
    }

    eprosima::fastdds::dds::DataWriterQos writer_qos_baseline;
    eprosima::fastdds::dds::DataReaderQos reader_qos_baseline;
    if (publisher->get_default_datawriter_qos(writer_qos_baseline) !=
            eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK ||
        subscriber->get_default_datareader_qos(reader_qos_baseline) !=
            eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        return Result<std::unique_ptr<Context>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to capture Context QoS baselines"));
    }

    auto prepared = std::unique_ptr<impl::Context, decltype(&impl::Context::destroy)>(
        new impl::Context(
            factory, participant, publisher, subscriber, options.domain_id, options.runtime_mode,
            std::move(writer_qos_baseline), std::move(reader_qos_baseline),
            std::move(discovery_graph), reservation.outcome(),
            std::move(deployment.value().effective), std::move(extension_runtime),
            std::move(type_registry), std::move(identity_relations), observability_runtime),
        &impl::Context::destroy);
    // The listener was installed atomically with participant creation.  Only
    // after Context allocation succeeds do we transfer callback ownership.
    prepared->adopt_discovery_listener(std::move(participant_listener));
    prepared->adopt_root_reservation(std::move(reservation));
    participant_guard.release();
    std::shared_ptr<impl::Context> context(std::move(prepared));
    auto metadata = context->install_graph_metadata_transport();
    if (!metadata) {
        return Result<std::unique_ptr<Context>>::failure(std::move(metadata.error()));
    }
    {
        std::vector<LocatorKey> local_locs;
        for (const auto& l : qos.wire_protocol().default_unicast_locator_list) {
            if (auto k = impl::locator_key_from_rtps(l)) local_locs.push_back(k.value());
        }
        for (const auto& l : qos.wire_protocol().builtin.metatrafficUnicastLocatorList) {
            if (auto k = impl::locator_key_from_rtps(l)) local_locs.push_back(k.value());
        }
        observability_runtime->start_collector(
            factory, options.domain_id, qos, impl::to_gid(participant->guid()), local_locs);
    }
    auto impl = std::make_unique<Impl>(context, options.arguments);
    auto facade = std::unique_ptr<Context>(new Context(std::move(impl)));
    if (!context->commit_root_creation()) {
        return Result<std::unique_ptr<Context>>::failure(
            Error(ErrorCode::ProtocolFault, "Native resource fault won Context publication"));
    }
    return Result<std::unique_ptr<Context>>::success(std::move(facade));
}

std::uint32_t Context::Impl::domain_id() const noexcept { return context_->domain_id(); }
RuntimeMode Context::Impl::runtime_mode() const noexcept { return context_->runtime_mode(); }
bool Context::Impl::is_shutdown() const noexcept { return context_->is_logically_terminal(); }
Result<void> Context::Impl::shutdown() {
    context_->shutdown();
    return context_->shutdown_result();
}

Result<void> Context::Impl::finalize() {
    auto outcome = context_->shutdown_result();
    if (!outcome) return outcome;
    if (!context_->is_shutdown_complete()) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidState, "Context is not logically shut down"));
    }
    if (context_.use_count() != 1) {
        return Result<void>::failure(
            Error(ErrorCode::Busy, "Context children or backing leases are still live"));
    }
    context_->finalize_native();
    return context_->shutdown_result();
}

Result<std::unique_ptr<Node>> Context::Impl::create_node(const NodeOptions& options) {
    std::string node_name = options.node_name;
    std::string node_namespace = options.node_namespace;
    std::vector<RemapRule> remaps;
    std::vector<ParameterOverride> parameter_overrides;
    std::unordered_set<std::string> explicit_names;
    for (const auto& parameter : options.parameter_overrides) {
        auto valid = impl::validate_parameter_name(parameter.name);
        if (!valid) return Result<std::unique_ptr<Node>>::failure(std::move(valid.error()));
        if (!explicit_names.insert(parameter.name).second)
            return Result<std::unique_ptr<Node>>::failure(
                Error(ErrorCode::InvalidArgument, "Duplicate explicit parameter override"));
    }
    // Name remapping is local-first and first-match. Parameter overrides use
    // their separate global-then-local last-wins contract.
    remaps = options.arguments.remaps();
    if (options.use_global_arguments) {
        remaps.insert(remaps.end(), arguments_.remaps().begin(), arguments_.remaps().end());
        parameter_overrides = arguments_.parameter_overrides();
    }
    if (const auto mapped = impl::special_remap(remaps, node_name, true)) node_name = *mapped;
    if (const auto mapped = impl::special_remap(remaps, node_name, false)) node_namespace = *mapped;
    parameter_overrides.insert(
        parameter_overrides.end(), options.arguments.parameter_overrides().begin(),
        options.arguments.parameter_overrides().end());
    for (const auto& parameter : options.parameter_overrides)
        parameter_overrides.push_back({parameter.name, parameter.value, {}});
    if (!impl::valid_name_token(node_name)) {
        return Result<std::unique_ptr<Node>>::failure(
            Error(ErrorCode::InvalidName, "Node name contains unsupported syntax"));
    }
    auto normalized_namespace = impl::normalize_namespace(node_namespace);
    if (!normalized_namespace) {
        return Result<std::unique_ptr<Node>>::failure(std::move(normalized_namespace.error()));
    }
    if (normalized_namespace.value() != "/" &&
        !impl::valid_remap_name(normalized_namespace.value())) {
        return Result<std::unique_ptr<Node>>::failure(
            Error(ErrorCode::InvalidName, "Invalid Node namespace"));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<Node>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }

    auto entities = context_->reserve_entities(impl::EntityKind::Node, 1);
    if (!entities) return Result<std::unique_ptr<Node>>::failure(std::move(entities.error()));

    auto node_entities = std::make_shared<impl::EntityReservation>(std::move(entities.value()));
    auto node_impl = std::make_unique<Node::Impl>(
        context_, std::move(node_name), std::move(normalized_namespace.value()), std::move(remaps),
        std::move(parameter_overrides), options.allow_undeclared_parameters);
    node_impl->adopt_entity_reservation(std::move(node_entities));
    if (!node_impl->graph_registered()) {
        return Result<std::unique_ptr<Node>>::failure(
            Error(ErrorCode::DDSError, "Failed to register Node in the discovery graph"));
    }
    auto clock_initialized = node_impl->initialize_ros_clock();
    if (!clock_initialized) {
        return Result<std::unique_ptr<Node>>::failure(std::move(clock_initialized.error()));
    }
    auto builtin_params = node_impl->initialize_builtin_parameters();
    if (!builtin_params) {
        return Result<std::unique_ptr<Node>>::failure(std::move(builtin_params.error()));
    }
    return context_->publish_created(
        operation, std::unique_ptr<Node>(new Node(std::move(node_impl))));
}

Result<std::unique_ptr<Clock>> Context::Impl::create_clock(ClockType type) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<Clock>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto clock_impl = std::make_unique<Clock::Impl>(context_, type);
    auto initialized = clock_impl->state()->initialize_realtime_monitor();
    if (!initialized)
        return Result<std::unique_ptr<Clock>>::failure(std::move(initialized.error()));
    return context_->publish_created(
        operation, std::unique_ptr<Clock>(new Clock(std::move(clock_impl))));
}

Result<std::unique_ptr<Timer>> Context::Impl::create_timer(
    Clock& clock, const TimerOptions& options) {
    if (options.period < std::chrono::nanoseconds::zero()) {
        return Result<std::unique_ptr<Timer>>::failure(
            Error(ErrorCode::InvalidArgument, "Timer period must not be negative"));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<Timer>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto clock_state = clock.impl_->state();
    if (clock_state->context() != context_) {
        return Result<std::unique_ptr<Timer>>::failure(
            Error(ErrorCode::InvalidArgument, "Clock belongs to another Context"));
    }
    auto timer_impl = std::make_unique<Timer::Impl>(
        context_, std::move(clock_state), options.period, options.autostart);
    auto initialized = timer_impl->initialize();
    if (!initialized)
        return Result<std::unique_ptr<Timer>>::failure(std::move(initialized.error()));
    return context_->publish_created(
        operation, std::unique_ptr<Timer>(new Timer(std::move(timer_impl))));
}

Result<std::unique_ptr<GuardCondition>> Context::Impl::create_guard_condition(
    const GuardConditionOptions&) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<std::unique_ptr<GuardCondition>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto guard_impl = std::make_unique<GuardCondition::Impl>(context_);
    return context_->publish_created(
        operation, std::unique_ptr<GuardCondition>(new GuardCondition(std::move(guard_impl))));
}

Result<TypeResolutionToken> Context::Impl::prepare_type_resolution() const {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<TypeResolutionToken>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return context_->type_registry()->prepare_resolution();
}

Result<RuntimeType> Context::Impl::resolve_runtime_type(
    const TypeIdentity& identity, WaitTimeout timeout) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<RuntimeType>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto token = context_->type_registry()->prepare_resolution();
    if (!token) return Result<RuntimeType>::failure(std::move(token.error()));
    return context_->type_registry()->resolve_runtime_type(
        context_->participant(), identity, timeout, &token.value());
}

Result<RuntimeType> Context::Impl::resolve_runtime_type(
    const TypeIdentity& identity, WaitTimeout timeout, const TypeResolutionToken& token) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<RuntimeType>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return context_->type_registry()->resolve_runtime_type(
        context_->participant(), identity, timeout, &token);
}

Result<RuntimeType> Context::Impl::resolve_topic_type(
    std::string_view topic_name, WaitTimeout timeout) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<RuntimeType>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto token = context_->type_registry()->prepare_resolution();
    if (!token) return Result<RuntimeType>::failure(std::move(token.error()));
    return context_->type_registry()->resolve_topic_type(
        *context_->discovery_graph(), context_->runtime_mode(), context_->participant(),
        topic_name, timeout, &token.value());
}

Result<RuntimeType> Context::Impl::resolve_topic_type(
    std::string_view topic_name, WaitTimeout timeout, const TypeResolutionToken& token) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<RuntimeType>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return context_->type_registry()->resolve_topic_type(
        *context_->discovery_graph(), context_->runtime_mode(), context_->participant(),
        topic_name, timeout, &token);
}

Result<void> Context::Impl::interrupt_type_resolution(const TypeResolutionToken& token) {
    return context_->type_registry()->interrupt_resolution(token);
}

Result<void> Context::Impl::interrupt_type_resolutions() {
    context_->type_registry()->interrupt_all();
    return Result<void>::success();
}

Result<RuntimeType> Context::Impl::import_type_archive(const TypeArchive& archive) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<RuntimeType>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return context_->type_registry()->import_type_archive(archive);
}

Result<SerializedSample> Context::Impl::serialize_message(
    const MessageType& type, const TopicIdentity& topic, const void* message) {
    if (message == nullptr) {
        return Result<SerializedSample>::failure(
            Error(ErrorCode::InvalidArgument, "Message pointer must not be null"));
    }
    if (topic.topic_name.empty() || topic.wire_type_name != type.type_name()) {
        return Result<SerializedSample>::failure(Error(
            ErrorCode::TypeMismatch, "TopicIdentity does not match MessageType wire type name"));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<SerializedSample>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    context_->type_registry()->observe_static_type(type);

    const auto& codec = impl::MessageTypeAccess::codec(type);
    const std::size_t max_bytes =
        std::min<std::size_t>(
            context_->effective_deployment().native_limits.max_serialized_bytes,
            context_->extension_runtime()->policy().max_generic_payload_bytes);
    std::uint32_t size = 0;
    try {
        size = codec->getSerializedSizeProvider(const_cast<void*>(message))();
    } catch (const std::bad_alloc&) {
        throw;
    } catch (...) {
        return Result<SerializedSample>::failure(
            Error(ErrorCode::ProtocolFault, "MessageType size calculation failed"));
    }
    if (size < 4) {
        return Result<SerializedSample>::failure(
            Error(ErrorCode::ProtocolFault, "Serialized message size is smaller than CDR header"));
    }
    if (size > max_bytes) {
        return Result<SerializedSample>::failure(
            Error(ErrorCode::ResourceExhausted, "Serialized message exceeds payload budget"));
    }

    std::vector<std::uint8_t> buffer(size);
    eprosima::fastrtps::rtps::SerializedPayload_t payload;
    payload.data = buffer.data();
    payload.max_size = size;
    payload.length = 0;
    bool ok = false;
    try {
        ok = codec->serialize(const_cast<void*>(message), &payload);
    } catch (const std::bad_alloc&) {
        payload.data = nullptr;
        throw;
    } catch (...) {
        ok = false;
    }
    const std::uint32_t written = payload.length;
    payload.data = nullptr;
    if (!ok || written < 4 || written > size) {
        return Result<SerializedSample>::failure(
            Error(ErrorCode::ProtocolFault, "MessageType serialization failed"));
    }
    buffer.resize(written);

    auto owned = detail::OwnedPayloadAccess::create_from_vector(
        std::move(buffer), context_->extension_runtime()->payload_pool());
    if (!owned) return Result<SerializedSample>::failure(std::move(owned.error()));

    std::optional<std::string> digest;
    if (const auto d = type.schema_digest()) {
        digest = std::string(*d);
    }
    const bool static_bridge_only = (type.identity().level() == TypeIdentityLevel::NameOnly);
    return Result<SerializedSample>::success(detail::SerializedSampleAccess::create(
        SampleKind::Data, type.identity(), topic, std::move(owned.value()), MessageInfo{},
        detail::GenericInstanceKeyAccess::create_empty_identity(), std::move(digest),
        static_bridge_only));
}

Result<void> Context::Impl::deserialize_message(
    const MessageType& type, const SerializedSample& sample, void* destination) {
    if (destination == nullptr) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Destination pointer must not be null"));
    }
    if (!sample.valid() || sample.kind() != SampleKind::Data) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "SerializedSample must be valid with SampleKind::Data"));
    }
    if (sample.topic().wire_type_name != type.type_name()) {
        return Result<void>::failure(Error(
            ErrorCode::TypeMismatch, "Sample wire type name does not match MessageType"));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    const auto facts = context_->identity_relations()->retain(type.identity());
    const auto match =
        context_->identity_relations()->compare(*facts, sample.type(), sample.type());
    if (match == TypeIdentityMatch::Different) {
        return Result<void>::failure(
            Error(ErrorCode::TypeMismatch, "Sample TypeIdentity conflicts with MessageType"));
    }
    if (match == TypeIdentityMatch::Unknown) {
        const auto expected_digest = type.schema_digest();
        const auto sample_digest = sample.provider_schema_digest();
        if (!expected_digest || !sample_digest || *expected_digest != *sample_digest) {
            return Result<void>::failure(Error(
                ErrorCode::TypeMismatch,
                "Cannot prove compatibility between sample and MessageType"));
        }
    } else if (type.schema_digest() && sample.provider_schema_digest() &&
               *type.schema_digest() != *sample.provider_schema_digest()) {
        return Result<void>::failure(
            Error(ErrorCode::TypeMismatch, "Sample provider schema digest disagrees with MessageType"));
    }

    const auto bytes = sample.payload().bytes();
    if (!bytes.valid() || bytes.size() < 4) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "SerializedSample payload is invalid"));
    }
    if (bytes.size() > context_->effective_deployment().native_limits.max_serialized_bytes) {
        return Result<void>::failure(
            Error(ErrorCode::ResourceExhausted, "Sample payload exceeds native payload limit"));
    }
    const auto& codec = impl::MessageTypeAccess::codec(type);
    eprosima::fastrtps::rtps::SerializedPayload_t payload;
    payload.data = const_cast<eprosima::fastrtps::rtps::octet*>(bytes.data());
    payload.length = static_cast<std::uint32_t>(bytes.size());
    payload.max_size = static_cast<std::uint32_t>(bytes.size());
    payload.encapsulation =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes.data()[0]) << 8U) |
                                   bytes.data()[1]);
    bool ok = false;
    try {
        ok = codec->deserialize(&payload, destination);
    } catch (const std::bad_alloc&) {
        payload.data = nullptr;
        throw;
    } catch (...) {
        ok = false;
    }
    payload.data = nullptr;
    if (!ok) {
        return Result<void>::failure(
            Error(ErrorCode::ProtocolFault, "MessageType deserialization failed"));
    }
    return Result<void>::success();
}

Result<void> Context::Impl::deserialize_message(
    const MessageType& type, const TopicIdentity& topic, ByteView cdr,
    std::string_view recorded_schema_digest, void* destination) {
    if (destination == nullptr) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Destination pointer must not be null"));
    }
    if (topic.topic_name.empty() || topic.wire_type_name != type.type_name()) {
        return Result<void>::failure(Error(
            ErrorCode::TypeMismatch, "TopicIdentity does not match MessageType wire type name"));
    }
    if (!cdr.valid() || cdr.size() < 4) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "CDR payload is empty or truncated"));
    }
    const auto expected_digest = type.schema_digest();
    if (recorded_schema_digest.empty() || !expected_digest ||
        *expected_digest != recorded_schema_digest) {
        return Result<void>::failure(Error(
            ErrorCode::TypeMismatch,
            "Recorded schema digest does not match MessageType schema_digest"));
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    if (cdr.size() > context_->effective_deployment().native_limits.max_serialized_bytes) {
        return Result<void>::failure(
            Error(ErrorCode::ResourceExhausted, "CDR payload exceeds native payload limit"));
    }
    const auto& codec = impl::MessageTypeAccess::codec(type);
    eprosima::fastrtps::rtps::SerializedPayload_t payload;
    payload.data = const_cast<eprosima::fastrtps::rtps::octet*>(cdr.data());
    payload.length = static_cast<std::uint32_t>(cdr.size());
    payload.max_size = static_cast<std::uint32_t>(cdr.size());
    payload.encapsulation =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(cdr.data()[0]) << 8U) |
                                   cdr.data()[1]);
    bool ok = false;
    try {
        ok = codec->deserialize(&payload, destination);
    } catch (const std::bad_alloc&) {
        payload.data = nullptr;
        throw;
    } catch (...) {
        ok = false;
    }
    payload.data = nullptr;
    if (!ok) {
        return Result<void>::failure(
            Error(ErrorCode::ProtocolFault, "MessageType deserialization failed"));
    }
    return Result<void>::success();
}

Result<OwnedPayload> Context::Impl::make_owned_payload(ByteView serialized_payload) {
    const auto operation = context_->try_acquire_operation();
    if (!operation) {
        return Result<OwnedPayload>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    return detail::OwnedPayloadAccess::create(
        serialized_payload, context_->extension_runtime()->payload_pool());
}

Result<std::vector<MetricTarget>> Context::Impl::metric_targets(MetricKind kind) const {
    return context_->observability_runtime()->metric_targets(kind);
}

Result<StatisticsSnapshot> Context::Impl::query_statistics(const MetricQuery& query) const {
    return context_->observability_runtime()->query_statistics(query);
}

ExtensionDiagnostics Context::Impl::extension_diagnostics() const noexcept {
    return context_->extension_runtime()->snapshot();
}

}  // namespace dmw
