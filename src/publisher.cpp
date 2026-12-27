#include "utils.hpp"
#include "publisher.hpp"

#include "callback_scope.hpp"
#include "node.hpp"
#include "qos_profile.hpp"
#include "topic.hpp"
#include "type.hpp"

#include <fastdds/dds/core/status/PublicationMatchedStatus.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>

#include <exception>
#include <memory>
#include <mutex>
#include <utility>

namespace dds {

namespace {
void validate_keyed(
    const std::shared_ptr<Type>& type, const dclcpp::QoS& qos, [[maybe_unused]] const char* op,
    [[maybe_unused]] const std::string& resource) {
    if (type && type->keyed() && (qos.max_instances == 0 || qos.max_samples == 0)) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter,
            "keyed type requires explicit instances.max and samples.max");
    }
}

}  // namespace

Publisher::Publisher(
    std::weak_ptr<Context> context, std::shared_ptr<Node> node, std::string name,
    std::shared_ptr<Topic> topic, eprosima::fastdds::dds::DataWriter* writer,
    dclcpp::QoS actual_qos)
: context_(std::move(context)),
  node_(std::move(node)),
  name_(std::move(name)),
  topic_(std::move(topic)),
  writer_(writer),
  actual_qos_(actual_qos) {}

std::shared_ptr<Publisher> Publisher::create(
    const std::shared_ptr<Context>& ctx, const std::shared_ptr<Node>& node, const std::string& name,
    const dclcpp::QoS& qos, const dclcpp::MessageTypeDescriptor& type) {
    MaintenanceScope scope(ctx, "Node::create_publisher", name);
    if (!node || !node->is_usable()) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "node is closed");
    }
    if (!Topic::is_valid_topic_name(name)) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "invalid DDS topic name");
    }
    const auto resolved = QosProfile::from_qos(qos);
    auto type_entry = ctx->register_type(type, "Node::create_publisher", name);
    validate_keyed(type_entry, qos, "Node::create_publisher", name);
    auto topic_entry = ctx->get_or_create_topic(name, type_entry, "Node::create_publisher", name);
    eprosima::fastdds::dds::DataWriter* writer = ctx->create_datawriter(topic_entry, resolved);
    if (!writer) {
        if (topic_entry->reference_count() == 0) (void)ctx->release_topic(topic_entry);
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "fastdds create_datawriter failed");
    }
    auto pub = std::shared_ptr<Publisher>(
        new Publisher(ctx, node, name, topic_entry, writer, resolved.to_qos()));
    topic_entry->retain();
    node->add_publisher(pub);
    return pub;
}

bool Publisher::publish(const void* value) {
    auto ctx = context_.lock();
    if (!ctx) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
    OperationLease lease(ctx, "Publisher::publish", name_);
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || !writer_)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "publisher is closed");
    if (!value) throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "null value");
    return writer_->write(const_cast<void*>(value));
}

std::size_t Publisher::get_subscriber_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || !writer_)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "publisher is closed");
    eprosima::fastdds::dds::PublicationMatchedStatus status;
    const auto rc = writer_->get_publication_matched_status(status);
    if (rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK)
        throw dclcpp::Error(
            Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(rc())),
            "matched status failed");
    return static_cast<std::size_t>(status.current_count);
}

dclcpp::QoS Publisher::get_qos() const {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || !writer_)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "publisher is closed");
    return actual_qos_;
}

std::string Publisher::get_topic_name() const {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || !writer_)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "publisher is closed");
    return name_;
}

void Publisher::close() {
    auto ctx = context_.lock();
    if (!ctx) {
        std::lock_guard<std::mutex> lock(mu_);
        closed_ = true;
        return;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) return;
    bool failed = false;
    if (writer_) {
        if (ctx->delete_datawriter(writer_)) {
            writer_ = nullptr;
        } else {
            failed = true;
        }
    }
    if (!writer_ && topic_) {
        if (ctx->release_topic(topic_))
            topic_.reset();
        else
            failed = true;
    }
    closed_ = true;
    if (node_) node_->remove_publisher(this);
    if (failed) throw dclcpp::Error(dclcpp::ErrorCode::CleanupFailed, "publisher cleanup failed");
}

Publisher::~Publisher() noexcept {
    if (closed_) return;
    auto ctx = context_.lock();
    if (!ctx) {
        closed_ = true;
        return;
    }
    try {
        MaintenanceScope scope(ctx, "Publisher::~Publisher", name_);
        close();
    } catch (const dclcpp::Error& e) {
        if (e.code() != dclcpp::ErrorCode::AlreadyDeleted) defer_close(ctx);
    } catch (...) {
        defer_close(ctx);
    }
}

void Publisher::defer_close(const std::shared_ptr<Context>& ctx) {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) return;
    auto writer = writer_;
    auto topic = std::move(topic_);
    writer_ = nullptr;
    closed_ = true;
    if (!ctx) return;
    ctx->enqueue_cleanup([weak_ctx = context_, writer, topic]() {
        if (auto context = weak_ctx.lock()) {
            if (writer) (void)context->delete_datawriter(writer);
            if (topic) (void)context->release_topic(topic);
        }
    });
}

bool Publisher::is_closed() const noexcept {
    try {
        std::lock_guard<std::mutex> lock(mu_);
        return closed_;
    } catch (...) {
        return true;
    }
}

}  // namespace dds
