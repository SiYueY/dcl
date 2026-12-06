#include "impl/graph_metadata.hpp"
#include "impl/graph_metadata_codec.hpp"
#include "impl/graph_names.hpp"

#include "impl/retained_listener.hpp"
#include "impl/native_endpoint_cleanup.hpp"
#include "impl/native_endpoint_creation.hpp"
#include "impl/process_lifetime.hpp"

#include <algorithm>
#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <utility>

#include <fastdds/dds/core/policy/QosPolicies.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/publisher/DataWriterListener.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/DataReaderListener.hpp>
#include <fastdds/dds/subscriber/SampleInfo.hpp>
#include <fastdds/dds/topic/TopicDataType.hpp>
#include <fastdds/rtps/common/InstanceHandle.h>

#include "dmw/fastdds/message_type.hpp"
#include "impl/context.hpp"
#include "impl/discovery_graph.hpp"
#include "impl/identity.hpp"
#include "impl/return_code.hpp"

namespace dmw::impl {

namespace {

/// Set while one thread folds a remote snapshot into the DiscoveryGraph.
thread_local bool g_remote_update_in_progress = false;

class RemoteUpdateScope {
public:
    RemoteUpdateScope() noexcept : previous_(std::exchange(g_remote_update_in_progress, true)) {}
    ~RemoteUpdateScope() noexcept { g_remote_update_in_progress = previous_; }

private:
    const bool previous_;
};

}  // namespace

bool graph_metadata_remote_update_in_progress() noexcept { return g_remote_update_in_progress; }

namespace {

constexpr std::uint32_t kMetadataPayloadSize = 65536U;
constexpr std::uint32_t kGraphMetadataWriterDepth = 1U;

/// Wire-compatible `rmw_dds_common::msg::ParticipantEntitiesInfo` binding.
class ParticipantEntitiesInfoType final : public eprosima::fastdds::dds::TopicDataType {
public:
    explicit ParticipantEntitiesInfoType(std::size_t limit) : limit_(limit) {
        m_typeSize = kMetadataPayloadSize;
        m_isGetKeyDefined = false;
        setName(kGraphMetadataTypeName);
        auto_fill_type_object(false);
        auto_fill_type_information(false);
    }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        return encode_graph_metadata(
            *static_cast<RmwParticipantEntitiesInfo*>(data), *payload, limit_);
    }

    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        return decode_graph_metadata(
            *payload, *static_cast<RmwParticipantEntitiesInfo*>(data), limit_);
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        return
            [data] { return graph_metadata_size(*static_cast<RmwParticipantEntitiesInfo*>(data)); };
    }

    void* createData() override { return new RmwParticipantEntitiesInfo(); }

    void deleteData(void* data) override { delete static_cast<RmwParticipantEntitiesInfo*>(data); }

    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }

private:
    const std::size_t limit_;
};

}  // namespace

/// Reader listener that folds one remote participant snapshot into the graph.
class GraphMetadataListener final : public eprosima::fastdds::dds::DataReaderListener,
                                    public RetainedListener {
public:
    GraphMetadataListener(
        std::weak_ptr<DiscoveryGraph> graph, eprosima::fastrtps::rtps::GuidPrefix_t local_prefix,
        std::function<void()> on_data, Context* owner) noexcept
    : graph_(std::move(graph)), local_prefix_(local_prefix), on_data_(std::move(on_data)), owner_(owner) {}

    void activate() noexcept { active_.store(true, std::memory_order_release); }

    void close_and_drain() noexcept {
        active_.store(false, std::memory_order_release);
        std::unique_lock lock(mutex_);
        accepting_ = false;
        cv_.wait(lock, [this] { return in_flight_ == 0; });
    }

    void on_data_available(eprosima::fastdds::dds::DataReader* reader) override {
        (void)reader;
        if (!enter_callback()) return;
        CallbackGuard guard(*this);
        const ContextCallbackGuard operation(owner_);
        if (!operation) return;
        if (!active_.load(std::memory_order_acquire)) return;
        try {
            if (on_data_) on_data_();
        } catch (...) {
            if (const auto graph = graph_.lock()) graph->unavailable();
        }
    }

    /// A TransientLocal peer snapshot is delivered as historical data when the
    /// writer matches, which does not raise DATA_AVAILABLE, so ingestion also
    /// runs on match.
    void on_subscription_matched(
        eprosima::fastdds::dds::DataReader* reader,
        const eprosima::fastdds::dds::SubscriptionMatchedStatus& status) override {
        if (status.current_count_change <= 0) return;
        if (!enter_callback()) return;
        CallbackGuard guard(*this);
        const ContextCallbackGuard operation(owner_);
        if (!operation) return;
        if (!active_.load(std::memory_order_acquire)) return;
        (void)reader;
        try {
            if (on_data_) on_data_();
        } catch (...) {
            if (const auto graph = graph_.lock()) graph->unavailable();
        }
    }

    /// Wait until every callback that entered before this call has returned.
    void wait_until_idle() noexcept {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [this] { return in_flight_ == 0; });
    }

    /// Drain the reader into the graph.  Serialized by the transport mutex.
    bool ingest(eprosima::fastdds::dds::DataReader* reader, const MessageType& type) {
        const auto graph = graph_.lock();
        if (!graph) return true;
        // One pass consumes at most the samples that are already unread, so a
        // sample that is reported but not consumed (for example a not-valid
        // instance sample on newer Fast DDS) can never spin this loop forever.
        // This mirrors the finite candidate budget of Subscriber::read.
        auto remaining = reader->get_unread_count();
        while (remaining-- != 0U) {
            RmwParticipantEntitiesInfo sample;
            eprosima::fastdds::dds::SampleInfo info;
            NativeSample tagged(type, NativeSample::Kind::TypedOutput, &sample);
            const auto taken = reader->take_next_sample(&tagged, &info);
            tagged.rethrow_allocation();
            if (taken == eprosima::fastrtps::types::ReturnCode_t::RETCODE_NO_DATA) return true;
            if (taken != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) return false;
            if (!info.valid_data) continue;
            if (!tagged.valid) return false;
            // Ignore our own publication: DMW never feeds its own snapshot back
            // into the graph as a remote update.
            const auto guid = rmw_gid_to_guid(sample.gid);
            if (std::equal(guid.begin(), guid.begin() + 12, local_prefix_.value)) {
                continue;
            }
            eprosima::fastrtps::rtps::GuidPrefix_t prefix{};
            std::copy_n(guid.begin(), 12, prefix.value);
            const auto participant = graph->participant(prefix);
            if (participant && participant->lifecycle == DiscoveryChange::Removed) {
                continue;
            }
            const auto expected_generation =
                participant ? std::optional<std::uint64_t>(participant->generation) : std::nullopt;
            std::vector<RemoteNodeRecord> nodes;
            nodes.reserve(sample.node_entities_info_seq.size());
            for (const auto& node : sample.node_entities_info_seq) {
                RemoteNodeRecord record;
                record.node_namespace = node.node_namespace;
                record.node_name = node.node_name;
                record.reader_gids.reserve(node.reader_gids.size());
                for (const auto& gid : node.reader_gids) {
                    record.reader_gids.push_back(rmw_gid_to_guid(gid));
                }
                record.writer_gids.reserve(node.writer_gids.size());
                for (const auto& gid : node.writer_gids) {
                    record.writer_gids.push_back(rmw_gid_to_guid(gid));
                }
                nodes.push_back(std::move(record));
            }
            const RemoteUpdateScope remote_update;
            graph->apply_remote_nodes(prefix, std::move(nodes), expected_generation);
        }
        return true;
    }

private:
    class CallbackGuard {
    public:
        explicit CallbackGuard(GraphMetadataListener& owner) noexcept : owner_(owner) {}
        ~CallbackGuard() { owner_.leave_callback(); }
        CallbackGuard(const CallbackGuard&) = delete;
        CallbackGuard& operator=(const CallbackGuard&) = delete;

    private:
        GraphMetadataListener& owner_;
    };

    bool enter_callback() noexcept {
        std::lock_guard lock(mutex_);
        if (!accepting_) return false;
        ++in_flight_;
        return true;
    }

    void leave_callback() noexcept {
        std::lock_guard lock(mutex_);
        if (in_flight_ != 0) --in_flight_;
        if (in_flight_ == 0) cv_.notify_all();
    }

    std::weak_ptr<DiscoveryGraph> graph_;
    eprosima::fastrtps::rtps::GuidPrefix_t local_prefix_;
    std::function<void()> on_data_;
    Context* owner_;
    std::atomic<bool> active_{false};
    std::mutex mutex_;
    std::condition_variable cv_;
    bool accepting_{true};
    std::size_t in_flight_{0};
};

namespace {

/// Build the complete ParticipantEntitiesInfo snapshot for this participant.
RmwParticipantEntitiesInfo build_local_snapshot(
    const GraphView& view, const eprosima::fastrtps::rtps::GUID_t& participant_guid) {
    RmwParticipantEntitiesInfo info;
    const auto participant = to_gid(participant_guid);
    for (std::size_t index = 0; index < kDdsGuidSize && index < participant.data.size(); ++index) {
        info.gid.data[index] = participant.data[index];
    }
    info.node_entities_info_seq.reserve(view.local_nodes.size());
    for (const auto& node : view.local_nodes) {
        RmwNodeEntitiesInfo record;
        record.node_namespace = node.node_namespace;
        record.node_name = node.name;
        for (const auto& endpoint : view.local_endpoints) {
            if (endpoint.node_id != node.id) continue;
            if (endpoint.topic == kGraphMetadataTopicName ||
                is_internal_statistics_topic(endpoint.topic)) {
                continue;
            }
            const auto gid = to_gid(endpoint.guid);
            RmwGid wire_gid;
            for (std::size_t index = 0; index < kDdsGuidSize && index < gid.data.size(); ++index) {
                wire_gid.data[index] = gid.data[index];
            }
            if (endpoint.kind == EndpointKind::Reader) {
                record.reader_gids.push_back(wire_gid);
            } else {
                record.writer_gids.push_back(wire_gid);
            }
        }
        info.node_entities_info_seq.push_back(std::move(record));
    }
    return info;
}

}  // namespace

Result<std::shared_ptr<GraphMetadataTransport>> GraphMetadataTransport::create(
    Context& context, const std::shared_ptr<DiscoveryGraph>& graph) {
    auto entities = context.reserve_entities(EntityKind::Endpoint, 2);
    if (!entities) {
        return Result<std::shared_ptr<GraphMetadataTransport>>::failure(
            std::move(entities.error()));
    }

    const auto metadata_limit = std::min(
        context.effective_deployment().native_limits.max_metadata_bytes,
        context.effective_deployment().native_limits.max_serialized_bytes);
    eprosima::fastdds::dds::TypeSupport support(new ParticipantEntitiesInfoType(metadata_limit));
    auto metadata_type = dmw::fastdds::MessageTypeAdapter::create(
        std::move(support), std::type_index(typeid(ParticipantEntitiesInfoType)));
    if (!metadata_type) {
        return Result<std::shared_ptr<GraphMetadataTransport>>::failure(
            std::move(metadata_type.error()));
    }

    // Writer: KeepLast(1) / Reliable / TransientLocal.  Reader: KeepAll /
    // Reliable / TransientLocal, so a late joiner still receives the complete
    // current state of every participant.
    Qos writer_qos;
    auto keep_last = writer_qos.set_history({HistoryKind::KeepLast, kGraphMetadataWriterDepth});
    if (!keep_last) {
        return Result<std::shared_ptr<GraphMetadataTransport>>::failure(
            std::move(keep_last.error()));
    }
    (void)writer_qos.set_reliability(ReliabilityKind::Reliable);
    (void)writer_qos.set_durability(DurabilityKind::TransientLocal);
    Qos reader_qos;
    (void)reader_qos.set_history({HistoryKind::KeepAll, 0});
    (void)reader_qos.set_reliability(ReliabilityKind::Reliable);
    (void)reader_qos.set_durability(DurabilityKind::TransientLocal);

    auto transport = std::shared_ptr<GraphMetadataTransport>(new GraphMetadataTransport());
    transport->context_ = &context;
    struct CreationGuard {
        GraphMetadataTransport* transport;
        ~CreationGuard() noexcept {
            if (transport) transport->close();
        }
    } creation_guard{transport.get()};
    transport->graph_ = graph;
    transport->type_ = metadata_type.value();

    auto topic = context.acquire_topic(metadata_type.value(), kGraphMetadataTopicName, writer_qos);
    if (!topic) {
        return Result<std::shared_ptr<GraphMetadataTransport>>::failure(std::move(topic.error()));
    }
    transport->topic_ = std::move(topic.value());

    const auto participant_guid =
        eprosima::fastrtps::rtps::iHandle2GUID(context.participant()->get_instance_handle());
    const std::weak_ptr<GraphMetadataTransport> weak_transport = transport;
    transport->listener_ = std::make_unique<GraphMetadataListener>(
        graph, participant_guid.guidPrefix, [weak_transport] {
            if (const auto transport = weak_transport.lock()) transport->ingest_from_listener();
        }, &context);
    transport->listener_->activate();

    auto device_writer_qos = context.writer_qos(metadata_type.value(), writer_qos);
    if (!device_writer_qos) {
        return Result<std::shared_ptr<GraphMetadataTransport>>::failure(
            std::move(device_writer_qos.error()));
    }
    auto device_reader_qos = context.reader_qos(metadata_type.value(), reader_qos);
    if (!device_reader_qos) {
        return Result<std::shared_ptr<GraphMetadataTransport>>::failure(
            std::move(device_reader_qos.error()));
    }
    transport->local_participant_guid_ = participant_guid;

    auto* writer = create_native_endpoint(context, [&] {
        return context.publisher()->create_datawriter(transport->topic_.get(), device_writer_qos.value());
    });
    if (writer == nullptr) {
        return Result<std::shared_ptr<GraphMetadataTransport>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to create graph metadata writer"));
    }
    transport->writer_ = writer;
    auto* reader = create_native_endpoint(context, [&] {
        return context.subscriber()->create_datareader(
            transport->topic_.get(), device_reader_qos.value(), transport->listener_.get());
    }, [&]() noexcept {
        ProcessLifetime::instance().retain_reader_listener(std::move(transport->listener_));
    });
    if (reader == nullptr) {
        return Result<std::shared_ptr<GraphMetadataTransport>>::failure(
            Error(ErrorCode::DDSError, "Fast DDS failed to create graph metadata reader"));
    }
    transport->reader_ = reader;
    GraphMetadataTransport* raw_transport = transport.get();
    transport->publish_owner_ = std::make_unique<MetadataPublishOwner>(
        [raw_transport](std::uint64_t requested_revision) noexcept {
            return raw_transport->publish_snapshot_once(requested_revision);
        });
    auto started = transport->publish_owner_->start();
    if (!started) {
        return Result<std::shared_ptr<GraphMetadataTransport>>::failure(std::move(started.error()));
    }
    transport->entities_ = std::move(entities.value());
    creation_guard.transport = nullptr;
    return Result<std::shared_ptr<GraphMetadataTransport>>::success(std::move(transport));
}

GraphMetadataTransport::~GraphMetadataTransport() noexcept { close(); }

void GraphMetadataTransport::stop_publisher() noexcept {
    if (publish_owner_) publish_owner_->stop();
}

void GraphMetadataTransport::close() noexcept {
    std::lock_guard close_lock(close_mutex_);
    if (closed_.exchange(true, std::memory_order_acq_rel)) return;
    stop_publisher();
    if (context_ == nullptr) return;
    const auto cleanup = context_->acquire_cleanup();
    if (listener_) listener_->close_and_drain();
    {
        // Drain already admitted application-side work, then drop the business
        // locks before native deletion. New work observes closed_ under them.
        std::scoped_lock operations(publish_mutex_, ingest_mutex_);
    }
    if (!release_reader(*context_, reader_, [this] {
            if (listener_) listener_->close_and_drain();
        })) {
        ProcessLifetime::instance().retain_reader_listener(std::move(listener_));
    }
    reader_ = nullptr;
    (void)release_writer(*context_, writer_, [] {});
    writer_ = nullptr;
    listener_.reset();
    // Retire every borrowed Context handle before the Context can be deleted,
    // even if a shared wrapper remains alive after physical finalization.
    topic_ = {};
    entities_ = {};
}

void GraphMetadataTransport::publish_local_snapshot() noexcept {
    if (closed_.load(std::memory_order_acquire) || !graph_ || !publish_owner_) return;
    const auto local_rev = graph_->local_revision();
    const auto desired = local_rev == UINT64_MAX ? UINT64_MAX : local_rev + 1;
    publish_owner_->notify_revision(desired);
}

std::optional<std::uint64_t> GraphMetadataTransport::publish_snapshot_once(
    std::uint64_t requested_revision) noexcept {
    if (closed_.load(std::memory_order_acquire) || context_ == nullptr || context_->is_shutdown()) {
        return requested_revision;
    }
    const auto operation = context_->try_acquire_operation();
    if (!operation) return requested_revision;
    std::lock_guard lock(publish_mutex_);
    if (closed_.load(std::memory_order_acquire) || writer_ == nullptr || graph_ == nullptr) {
        return requested_revision;
    }
    try {
        const auto view = graph_->view();
        auto snapshot = build_local_snapshot(view, local_participant_guid_);
        const auto size = graph_metadata_size(snapshot);
        const auto& limits = context_->effective_deployment().native_limits;
        if (size > limits.max_metadata_bytes || size > limits.max_serialized_bytes) {
            return std::nullopt;
        }
        NativeSample sample(*type_, NativeSample::Kind::TypedInput, &snapshot, size);

        if (writer_->write(&sample, eprosima::fastdds::dds::HANDLE_NIL) !=
            eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
            return std::nullopt;
        }
        const auto actual_rev =
            view.local_revision == UINT64_MAX ? UINT64_MAX : view.local_revision + 1;
        return std::max(requested_revision, actual_rev);
    } catch (...) {
        // A metadata publish failure never rolls back committed local state.
        return std::nullopt;
    }
}

void GraphMetadataTransport::ingest_pending() noexcept {
    if (closed_.load(std::memory_order_acquire)) return;
    const auto operation = context_->try_acquire_operation();
    if (!operation) return;
    // Drain unconditionally: the listener flag is only a wake hint, and an
    // edge-triggered notification can be consumed before the sample lands.
    data_pending_.store(false, std::memory_order_release);
    std::lock_guard lock(ingest_mutex_);
    if (closed_.load(std::memory_order_acquire) || reader_ == nullptr || !listener_) return;
    try {
        // Fast DDS may invoke the listener before the reader notification path
        // has fully released its internal state.  Never take from the reader
        // concurrently with one of our own metadata callbacks.
        listener_->wait_until_idle();
        if (!listener_->ingest(reader_, *type_)) {
            ingest_degraded_.store(true, std::memory_order_release);
        }
    } catch (const std::exception& error) {
        std::cerr << "DIAG graph metadata ingest exception: " << error.what() << std::endl;
        ingest_degraded_.store(true, std::memory_order_release);
    } catch (...) {
        std::cerr << "DIAG graph metadata ingest unknown exception" << std::endl;
        ingest_degraded_.store(true, std::memory_order_release);
    }
}

void GraphMetadataTransport::observe_pending(const std::shared_ptr<LogicalWaitObserver>& observer) {
    if (!observer || closed_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(observer_mutex_);
    for (auto entry = pending_observers_.begin(); entry != pending_observers_.end();) {
        if (const auto current = entry->lock()) {
            if (current == observer) return;
            ++entry;
        } else {
            entry = pending_observers_.erase(entry);
        }
    }
    pending_observers_.push_back(observer);
}

void GraphMetadataTransport::ingest_from_listener() noexcept {
    if (closed_.load(std::memory_order_acquire)) return;
    // The Fast DDS callback thread only records that work is pending.  Taking
    // samples from inside the listener can block (the reader is being
    // notified), so draining happens on application threads instead.
    data_pending_.store(true, std::memory_order_release);

    // Metadata arrival is a dependency change, not yet a public graph change.
    // Wake internal availability waits without advancing GraphRevision.
    std::lock_guard lock(observer_mutex_);
    for (auto entry = pending_observers_.begin(); entry != pending_observers_.end();) {
        if (const auto observer = entry->lock()) {
            observer->wake();
            ++entry;
        } else {
            entry = pending_observers_.erase(entry);
        }
    }
}

}  // namespace dmw::impl
