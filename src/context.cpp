#include "utils.hpp"
#include "context.hpp"

#include "callback_scope.hpp"
#include "executor.hpp"
#include "node.hpp"
#include "topic.hpp"
#include "type.hpp"

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/topic/Topic.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace dds {

namespace {

class XmlProfileState {
public:
    void load(const std::string& path, const std::string& content) {
        std::lock_guard<std::mutex> lock(mu_);
        if (loaded_) {
            if (canonical_path_ != path || content_ != content) {
                throw dclcpp::Error(
                    dclcpp::ErrorCode::BadParameter,
                    "XML profile conflicts with already loaded process profile");
            }
            return;
        }
        const auto rc = eprosima::fastdds::dds::DomainParticipantFactory::get_instance()
                            ->load_XML_profiles_file(path);
        if (rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
            throw dclcpp::Error(
                Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(rc())),
                "fastdds failed to load XML profile");
        }
        loaded_ = true;
        canonical_path_ = path;
        content_ = content;
    }

private:
    std::mutex mu_;
    bool loaded_ = false;
    std::string canonical_path_;
    std::string content_;
};

XmlProfileState& xml_state() {
    static XmlProfileState state;
    return state;
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter, "cannot read XML profile file: " + path.string());
    }
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void prepare_xml(const ContextConfig& options) {
    if (options.xml_path.empty()) return;
    std::error_code ec;
    auto canonical = std::filesystem::canonical(options.xml_path, ec);
    if (ec) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter, "invalid XML profile path: " + options.xml_path);
    }
    const std::string path = canonical.string();
    const std::string content = read_file(canonical);
    xml_state().load(path, content);
}

}  // namespace

void Context::validate_timeout(dclcpp::Duration timeout, bool allow_zero) {
    if (timeout < dclcpp::Duration::zero() ||
        (!allow_zero && timeout == dclcpp::Duration::zero())) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "invalid timeout duration");
    }
}

std::chrono::steady_clock::time_point Context::deadline_after(dclcpp::Duration duration) noexcept {
    const auto current = std::chrono::steady_clock::now();
    const auto max_remaining = std::chrono::steady_clock::time_point::max() - current;
    const auto capped =
        std::min(duration, std::chrono::duration_cast<dclcpp::Duration>(max_remaining));
    return current + capped;
}

Context::~Context() { shutdown(true); }

std::shared_ptr<Context> Context::create(const ContextConfig& options) {
    if (options.domain_id && *options.domain_id > 232) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter, "domain_id out of supported range 0..232");
    }
    prepare_xml(options);
    std::shared_ptr<Context> ctx(new Context());
    auto* factory = eprosima::fastdds::dds::DomainParticipantFactory::get_instance();
    eprosima::fastdds::dds::DomainParticipant* participant = nullptr;
    if (!options.participant_profile.empty()) {
        if (options.domain_id) {
            participant = factory->create_participant_with_profile(
                static_cast<eprosima::fastdds::dds::DomainId_t>(*options.domain_id),
                options.participant_profile);
        } else {
            participant = factory->create_participant_with_profile(options.participant_profile);
        }
    } else {
        const uint32_t domain = options.domain_id.value_or(0);
        participant = factory->create_participant(
            domain, eprosima::fastdds::dds::DomainParticipantQos(
                        eprosima::fastdds::dds::PARTICIPANT_QOS_DEFAULT));
    }
    if (!participant) {
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "fastdds create_participant failed");
    }
    ctx->participant_ = participant;
    ctx->publisher_ = participant->create_publisher(eprosima::fastdds::dds::PUBLISHER_QOS_DEFAULT);
    if (!ctx->publisher_) {
        factory->delete_participant(participant);
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "fastdds create_publisher failed");
    }
    ctx->subscriber_ =
        participant->create_subscriber(eprosima::fastdds::dds::SUBSCRIBER_QOS_DEFAULT);
    if (!ctx->subscriber_) {
        participant->delete_publisher(ctx->publisher_);
        factory->delete_participant(participant);
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "fastdds create_subscriber failed");
    }
    ctx->type_manager_ = std::make_unique<TypeManager>(ctx->participant_);
    ctx->topic_manager_ = std::make_unique<TopicManager>(ctx->participant_);
    return ctx;
}

std::shared_ptr<Node> Context::create_node(const std::string& name) {
    if (!Node::is_valid_node_name(name)) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "invalid node name");
    }
    MaintenanceScope scope(shared_from_this(), "Context::create_node", name);
    auto node = std::shared_ptr<Node>(new Node(shared_from_this(), name));
    {
        std::lock_guard<std::mutex> lock(mu_);
        nodes_.push_back(node);
    }
    return node;
}

void Context::remove_node(const Node* node) noexcept {
    try {
        std::lock_guard<std::mutex> lock(mu_);
        nodes_.erase(
            std::remove_if(
                nodes_.begin(), nodes_.end(),
                [node](const std::weak_ptr<Node>& item) {
                    auto locked = item.lock();
                    return !locked || locked.get() == node;
                }),
            nodes_.end());
    } catch (...) {
    }
}

bool Context::is_shutdown() const noexcept {
    try {
        std::lock_guard<std::mutex> lock(mu_);
        return closed_;
    } catch (...) {
        return true;
    }
}

void Context::shutdown(bool noexcept_mode) {
    try {
        if (in_callback()) {
            if (!noexcept_mode) {
                throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "shutdown from callback");
            }
            return;
        }
        {
            std::unique_lock<std::mutex> lock(mu_);
            if (closed_) return;
            if (maintenance_ || spin_owned_) {
                if (noexcept_mode) return;
                throw dclcpp::Error(
                    dclcpp::ErrorCode::PreconditionNotMet, "context is busy or spinning");
            }
            maintenance_ = true;
            cv_.wait(lock, [&] { return active_ops_ == 0; });
        }
        drain_cleanup();
        bool failed = false;
        if (executor_) executor_->shutdown_from_context();
        std::vector<std::shared_ptr<Node>> nodes_copy;
        for (auto& weak_node : nodes_) {
            if (auto node = weak_node.lock()) nodes_copy.push_back(std::move(node));
        }
        for (auto& node : nodes_copy) {
            if (auto exec = node->release_executor()) exec->forget_node(node);
            if (!node->shutdown_resources()) failed = true;
        }
        drain_cleanup();
        nodes_.erase(
            std::remove_if(
                nodes_.begin(), nodes_.end(),
                [](const std::weak_ptr<Node>& weak_node) {
                    auto node = weak_node.lock();
                    return !node || node->is_closed();
                }),
            nodes_.end());
        if (topic_manager_ && !topic_manager_->cleanup_unused()) failed = true;
        const bool topics_empty = !topic_manager_ || topic_manager_->empty();
        if (nodes_.empty() && topics_empty) {
            if (subscriber_ && participant_->delete_subscriber(subscriber_) !=
                                   eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                failed = true;
            } else if (subscriber_) {
                subscriber_ = nullptr;
            }
            if (!subscriber_ && publisher_ &&
                participant_->delete_publisher(publisher_) !=
                    eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                failed = true;
            } else if (!subscriber_ && publisher_) {
                publisher_ = nullptr;
            }
            if (!subscriber_ && !publisher_ && participant_) {
                if (eprosima::fastdds::dds::DomainParticipantFactory::get_instance()
                        ->delete_participant(participant_) !=
                    eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                    failed = true;
                } else {
                    participant_ = nullptr;
                    if (type_manager_) type_manager_->clear();
                    type_manager_.reset();
                    topic_manager_.reset();
                }
            }
        } else {
            failed = true;
        }
        drain_cleanup();
        {
            std::lock_guard<std::mutex> lock(mu_);
            maintenance_ = false;
            closed_ = true;
            cv_.notify_all();
        }
        if (failed && !noexcept_mode) {
            throw dclcpp::Error(dclcpp::ErrorCode::CleanupFailed, "context cleanup failed");
        }
    } catch (...) {
        if (!noexcept_mode) throw;
        std::lock_guard<std::mutex> lock(mu_);
        maintenance_ = false;
        cv_.notify_all();
    }
}

std::shared_ptr<Type> Context::register_type(
    const dclcpp::MessageTypeDescriptor& descriptor, [[maybe_unused]] const char* operation,
    [[maybe_unused]] const std::string& resource) {
    if (!type_manager_) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
    }
    return type_manager_->register_type(descriptor, operation, resource);
}

std::shared_ptr<Topic> Context::get_or_create_topic(
    const std::string& name, const std::shared_ptr<Type>& type,
    [[maybe_unused]] const char* operation, [[maybe_unused]] const std::string& resource) {
    if (!topic_manager_) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
    }
    return topic_manager_->get_or_create_topic(name, type, operation, resource);
}

bool Context::release_topic(const std::shared_ptr<Topic>& topic) noexcept {
    if (!topic_manager_) return true;
    return topic_manager_->release_topic(topic);
}

namespace {

template <class FastDdsQos>
void apply_qos_profile(const QosProfile& profile, FastDdsQos& qos) {
    qos.reliability().kind = profile.reliable()
                                 ? eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS
                                 : eprosima::fastdds::dds::BEST_EFFORT_RELIABILITY_QOS;
    qos.reliability().max_blocking_time = eprosima::fastrtps::Duration_t(
        static_cast<int32_t>(profile.max_blocking_time().count() / 1000000000LL),
        static_cast<uint32_t>(profile.max_blocking_time().count() % 1000000000LL));
    qos.durability().kind = profile.transient_local()
                                ? eprosima::fastdds::dds::TRANSIENT_LOCAL_DURABILITY_QOS
                                : eprosima::fastdds::dds::VOLATILE_DURABILITY_QOS;
    qos.history().kind = eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS;
    qos.history().depth = profile.depth();
    qos.resource_limits().max_samples = profile.max_samples();
    qos.resource_limits().max_instances = profile.max_instances();
    qos.resource_limits().max_samples_per_instance = profile.max_samples_per_instance();
    qos.data_sharing().off();
}

}  // namespace

eprosima::fastdds::dds::DataWriterQos Context::to_writer_qos(const QosProfile& profile) {
    eprosima::fastdds::dds::DataWriterQos qos;
    apply_qos_profile(profile, qos);
    return qos;
}

eprosima::fastdds::dds::DataReaderQos Context::to_reader_qos(const QosProfile& profile) {
    eprosima::fastdds::dds::DataReaderQos qos;
    apply_qos_profile(profile, qos);
    return qos;
}

eprosima::fastdds::dds::DataWriter* Context::create_datawriter(
    const std::shared_ptr<Topic>& topic, const QosProfile& qos) {
    if (!publisher_ || !topic) return nullptr;
    auto writer_qos = to_writer_qos(qos);
    return publisher_->create_datawriter(
        topic->topic_handle(), writer_qos, nullptr, eprosima::fastdds::dds::StatusMask::none());
}

bool Context::delete_datawriter(eprosima::fastdds::dds::DataWriter* writer) noexcept {
    try {
        if (!writer) return true;
        return publisher_ && publisher_->delete_datawriter(writer) ==
                                 eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
    } catch (...) {
        return false;
    }
}

eprosima::fastdds::dds::DataReader* Context::create_datareader(
    const std::shared_ptr<Topic>& topic, const QosProfile& qos) {
    if (!subscriber_ || !topic) return nullptr;
    auto reader_qos = to_reader_qos(qos);
    auto* reader = subscriber_->create_datareader(
        topic->topic_handle(), reader_qos, nullptr, eprosima::fastdds::dds::StatusMask::none());
    if (reader) {
        reader->get_statuscondition().set_enabled_statuses(
            eprosima::fastdds::dds::StatusMask::data_available());
    }
    return reader;
}

bool Context::delete_datareader(eprosima::fastdds::dds::DataReader* reader) noexcept {
    try {
        if (!reader) return true;
        return subscriber_ && subscriber_->delete_datareader(reader) ==
                                  eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
    } catch (...) {
        return false;
    }
}

void Context::enqueue_cleanup(std::function<void()> task) noexcept {
    try {
        std::lock_guard<std::mutex> lock(cleanup_mu_);
        cleanup_tasks_.push_back(std::move(task));
    } catch (...) {
    }
}

void Context::drain_cleanup() noexcept {
    try {
        std::vector<std::function<void()>> tasks;
        {
            std::lock_guard<std::mutex> lock(cleanup_mu_);
            tasks.swap(cleanup_tasks_);
        }
        for (auto& task : tasks) {
            try {
                if (task) task();
            } catch (...) {
            }
        }
    } catch (...) {
    }
}

void Context::drain_cleanup_if_idle() noexcept {
    try {
        {
            std::lock_guard<std::mutex> lock(cleanup_mu_);
            if (cleanup_tasks_.empty()) return;
        }
        {
            std::unique_lock<std::mutex> lock(mu_);
            if (closed_ || maintenance_ || spin_owned_) return;
            maintenance_ = true;
            cv_.wait(lock, [&] { return active_ops_ == 0; });
        }
        drain_cleanup();
        {
            std::lock_guard<std::mutex> lock(mu_);
            maintenance_ = false;
            cv_.notify_all();
        }
    } catch (...) {
        try {
            std::lock_guard<std::mutex> lock(mu_);
            maintenance_ = false;
            cv_.notify_all();
        } catch (...) {
        }
    }
}

OperationLease::OperationLease(
    std::shared_ptr<Context> ctx, [[maybe_unused]] const char* operation,
    [[maybe_unused]] const std::string& resource)
: ctx_(std::move(ctx)) {
    if (!ctx_) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context unavailable");
    std::lock_guard<std::mutex> lock(ctx_->mu_);
    if (ctx_->closed_) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
    if (ctx_->maintenance_)
        throw dclcpp::Error(
            dclcpp::ErrorCode::PreconditionNotMet, "context maintenance in progress");
    ++ctx_->active_ops_;
    active_ = true;
}
OperationLease::OperationLease(OperationLease&& o) noexcept
: ctx_(std::move(o.ctx_)), active_(o.active_) {
    o.active_ = false;
}
OperationLease& OperationLease::operator=(OperationLease&& o) noexcept {
    if (this != &o) {
        release();
        ctx_ = std::move(o.ctx_);
        active_ = o.active_;
        o.active_ = false;
    }
    return *this;
}
OperationLease::~OperationLease() { release(); }
void OperationLease::release() noexcept {
    if (!active_ || !ctx_) {
        active_ = false;
        return;
    }
    try {
        std::lock_guard<std::mutex> lock(ctx_->mu_);
        if (ctx_->active_ops_ > 0) --ctx_->active_ops_;
        ctx_->cv_.notify_all();
    } catch (...) {
    }
    active_ = false;
}

MaintenanceScope::MaintenanceScope(
    std::shared_ptr<Context> ctx, [[maybe_unused]] const char* operation,
    [[maybe_unused]] const std::string& resource)
: ctx_(std::move(ctx)) {
    if (!ctx_) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context unavailable");
    if (in_callback())
        throw dclcpp::Error(
            dclcpp::ErrorCode::IllegalOperation, "topology operation from callback");
    std::unique_lock<std::mutex> lock(ctx_->mu_);
    if (ctx_->closed_) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
    if (ctx_->maintenance_ || ctx_->spin_owned_)
        throw dclcpp::Error(dclcpp::ErrorCode::PreconditionNotMet, "context topology busy");
    ctx_->maintenance_ = true;
    ctx_->cv_.wait(lock, [&] { return ctx_->active_ops_ == 0; });
    active_ = true;
    if (ctx_->executor_) ctx_->executor_->invalidate_schedule();
}
MaintenanceScope::MaintenanceScope(MaintenanceScope&& o) noexcept
: ctx_(std::move(o.ctx_)), active_(o.active_) {
    o.active_ = false;
}
MaintenanceScope& MaintenanceScope::operator=(MaintenanceScope&& o) noexcept {
    if (this != &o) {
        release();
        ctx_ = std::move(o.ctx_);
        active_ = o.active_;
        o.active_ = false;
    }
    return *this;
}
MaintenanceScope::~MaintenanceScope() { release(); }
void MaintenanceScope::release() noexcept {
    if (!active_ || !ctx_) {
        active_ = false;
        return;
    }
    try {
        ctx_->drain_cleanup();
        std::lock_guard<std::mutex> lock(ctx_->mu_);
        ctx_->maintenance_ = false;
        ctx_->cv_.notify_all();
    } catch (...) {
    }
    active_ = false;
}

}  // namespace dds
