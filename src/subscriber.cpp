#include "utils.hpp"
#include "subscriber.hpp"

#include "callback_scope.hpp"
#include "logger.hpp"
#include "node.hpp"
#include "qos_profile.hpp"
#include "topic.hpp"
#include "type.hpp"

#include <fastdds/dds/core/status/SubscriptionMatchedStatus.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/SampleInfo.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <memory>
#include <mutex>
#include <utility>

namespace dds {

namespace {}  // namespace

Subscriber::Subscriber(
    std::weak_ptr<Context> context, std::shared_ptr<Node> node, std::string name,
    std::shared_ptr<Type> type, std::shared_ptr<Topic> topic,
    eprosima::fastdds::dds::DataReader* reader, std::function<void(const void*)> callback,
    dclcpp::QoS actual_qos)
: context_(std::move(context)),
  node_(std::move(node)),
  name_(std::move(name)),
  type_(std::move(type)),
  topic_(std::move(topic)),
  reader_(reader),
  callback_(std::move(callback)),
  actual_qos_(actual_qos) {}

std::shared_ptr<Subscriber> Subscriber::create(
    const std::shared_ptr<Context>& ctx, const std::shared_ptr<Node>& node, const std::string& name,
    const dclcpp::QoS& qos, const dclcpp::MessageTypeDescriptor& type,
    std::function<void(const void*)> callback) {
    MaintenanceScope scope(ctx, "Node::create_subscriber", name);
    if (!node || !node->is_usable()) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "node is closed");
    }
    if (!Topic::is_valid_topic_name(name)) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "invalid DDS topic name");
    }
    const auto resolved = QosProfile::from_qos(qos);
    auto type_entry = ctx->register_type(type, "Node::create_subscriber", name);
    if (type_entry->keyed() && (qos.max_instances == 0 || qos.max_samples == 0)) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter,
            "keyed type requires explicit instances.max and samples.max");
    }
    auto topic_entry = ctx->get_or_create_topic(name, type_entry, "Node::create_subscriber", name);
    eprosima::fastdds::dds::DataReader* reader = ctx->create_datareader(topic_entry, resolved);
    if (!reader) {
        if (topic_entry->reference_count() == 0) (void)ctx->release_topic(topic_entry);
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "fastdds create_datareader failed");
    }
    auto sub = std::shared_ptr<Subscriber>(new Subscriber(
        ctx, node, name, type_entry, topic_entry, reader, std::move(callback), resolved.to_qos()));
    topic_entry->retain();
    node->add_subscriber(sub);
    return sub;
}

std::size_t Subscriber::get_publisher_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || !reader_)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "subscriber is closed");
    eprosima::fastdds::dds::SubscriptionMatchedStatus status;
    const auto rc = reader_->get_subscription_matched_status(status);
    if (rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK)
        throw dclcpp::Error(
            Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(rc())),
            "matched status failed");
    return static_cast<std::size_t>(status.current_count);
}

dclcpp::QoS Subscriber::get_qos() const {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || !reader_)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "subscriber is closed");
    return actual_qos_;
}

std::string Subscriber::get_topic_name() const {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || !reader_)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "subscriber is closed");
    return name_;
}

void Subscriber::close() {
    auto ctx = context_.lock();
    if (!ctx) {
        std::lock_guard<std::mutex> lock(mu_);
        closed_ = true;
        return;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) return;
    bool failed = false;
    if (reader_) {
        if (ctx->delete_datareader(reader_)) {
            reader_ = nullptr;
        } else {
            failed = true;
        }
    }
    if (!reader_ && topic_) {
        if (ctx->release_topic(topic_))
            topic_.reset();
        else
            failed = true;
    }
    closed_ = true;
    if (node_) node_->remove_subscriber(this);
    if (failed) throw dclcpp::Error(dclcpp::ErrorCode::CleanupFailed, "subscriber cleanup failed");
}

Subscriber::~Subscriber() noexcept {
    if (closed_) return;
    auto ctx = context_.lock();
    if (!ctx) {
        closed_ = true;
        return;
    }
    try {
        MaintenanceScope scope(ctx, "Subscriber::~Subscriber", name_);
        close();
    } catch (const dclcpp::Error& e) {
        if (e.code() != dclcpp::ErrorCode::AlreadyDeleted) defer_close(ctx);
    } catch (...) {
        defer_close(ctx);
    }
}

void Subscriber::defer_close(const std::shared_ptr<Context>& ctx) {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) return;
    auto reader = reader_;
    auto topic = std::move(topic_);
    reader_ = nullptr;
    closed_ = true;
    if (!ctx) return;
    ctx->enqueue_cleanup([weak_ctx = context_, reader, topic]() {
        if (auto context = weak_ctx.lock()) {
            if (reader) (void)context->delete_datareader(reader);
            if (topic) (void)context->release_topic(topic);
        }
    });
}

bool Subscriber::is_closed() const noexcept {
    try {
        std::lock_guard<std::mutex> lock(mu_);
        return closed_;
    } catch (...) {
        return true;
    }
}

bool Subscriber::is_usable() const noexcept { return !closed_ && reader_ != nullptr; }

void Subscriber::add_to_wait_set(eprosima::fastdds::dds::WaitSet& waitset) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (reader_ && !closed_) {
        (void)waitset.attach_condition(reader_->get_statuscondition());
    }
}

bool Subscriber::is_ready() const noexcept {
    try {
        if (!reader_ || closed_ || !callback_) return false;
        if (reader_->get_statuscondition().get_trigger_value()) return true;
        return reader_->get_unread_count() > 0;
    } catch (...) {
        return false;
    }
}

bool Subscriber::subscribe(void* message, dclcpp::Duration timeout) {
    if (!message) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "output message is null");
    }
    Context::validate_timeout(timeout, true);
    if (timeout > dclcpp::Duration::zero() && in_callback()) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::IllegalOperation, "blocking subscribe from callback");
    }
    if (callback_) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "subscriber uses callback dispatch");
    }
    auto ctx = context_.lock();
    if (!ctx) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
    }
    OperationLease lease(ctx, "Subscriber::subscribe", name_);
    eprosima::fastdds::dds::DataReader* reader = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (closed_ || !reader_) {
            throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "subscriber is closed");
        }
        reader = reader_;
    }
    auto take_one = [&]() -> bool {
        for (;;) {
            eprosima::fastdds::dds::SampleInfo info;
            const auto rc = reader->take_next_sample(message, &info);
            if (rc == eprosima::fastrtps::types::ReturnCode_t::RETCODE_NO_DATA) return false;
            if (rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                throw dclcpp::Error(
                    Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(rc())),
                    "take_next_sample failed");
            }
            if (info.valid_data) return true;
        }
    };
    if (timeout == dclcpp::Duration::zero()) return take_one();

    const auto deadline = Context::deadline_after(timeout);
    eprosima::fastdds::dds::WaitSet waitset;
    (void)waitset.attach_condition(reader->get_statuscondition());
    for (;;) {
        if (take_one()) return true;
        const auto current = std::chrono::steady_clock::now();
        if (current >= deadline) return false;
        const dclcpp::Duration slice =
            std::min<dclcpp::Duration>(deadline - current, std::chrono::milliseconds(100));
        eprosima::fastdds::dds::ConditionSeq active;
        const auto rc = waitset.wait(
            active, eprosima::fastrtps::Duration_t(0, static_cast<uint32_t>(slice.count())));
        if (rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK &&
            rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_TIMEOUT) {
            throw dclcpp::Error(
                Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(rc())),
                "WaitSet wait failed");
        }
    }
}

bool Subscriber::execute() {
    bool progress = false;
    if (callback_ && reader_ && type_) {
        SampleBuffer sample(*type_);
        if (!sample) {
            throw dclcpp::Error(dclcpp::ErrorCode::Error, "createData failed");
        }
        for (int i = 0; i < 16; ++i) {
            eprosima::fastdds::dds::SampleInfo info;
            const auto rc = reader_->take_next_sample(sample.get(), &info);
            if (rc == eprosima::fastrtps::types::ReturnCode_t::RETCODE_NO_DATA) break;
            if (rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                throw dclcpp::Error(
                    Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(rc())),
                    "take_next_sample failed");
            }
            if (!info.valid_data) continue;
            progress = true;
            CallbackScope scope;
            try {
                callback_(sample.get());
            } catch (const std::exception& e) {
                Logger::warning(
                    "dclcpp", std::string("subscriber callback exception: ") + e.what());
            } catch (...) {
                Logger::warning("dclcpp", "subscriber callback exception: unknown exception");
            }
        }
    }
    return progress;
}

std::shared_ptr<Waitable> Subscriber::waitable() {
    if (!is_usable() || !callback_) return {};
    return shared_from_this();
}
}  // namespace dds
