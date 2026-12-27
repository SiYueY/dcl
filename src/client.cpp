#include "utils.hpp"
#include "client.hpp"

#include "callback_scope.hpp"
#include "executor.hpp"
#include "logger.hpp"
#include "node.hpp"
#include "topic.hpp"
#include "type.hpp"

#include <fastdds/dds/core/status/PublicationMatchedStatus.hpp>
#include <fastrtps/rtps/common/WriteParams.h>
#include <fastdds/dds/core/status/SubscriptionMatchedStatus.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/SampleInfo.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace dds {

Client::Client(
    std::weak_ptr<Context> context, std::shared_ptr<Node> node, std::string name,
    std::shared_ptr<Type> response_type, std::shared_ptr<Topic> request_topic,
    std::shared_ptr<Topic> response_topic, eprosima::fastdds::dds::DataWriter* request_writer,
    eprosima::fastdds::dds::DataReader* response_reader,
    std::function<std::shared_ptr<void>(const void*)> response_copy, std::size_t pending_max,
    dclcpp::Duration default_timeout)
: context_(std::move(context)),
  node_(std::move(node)),
  name_(std::move(name)),
  response_type_(std::move(response_type)),
  request_topic_(std::move(request_topic)),
  response_topic_(std::move(response_topic)),
  request_writer_(request_writer),
  response_reader_(response_reader),
  response_copy_(std::move(response_copy)),
  pending_max_(pending_max),
  default_timeout_(default_timeout) {}

std::shared_ptr<Client> Client::create(
    const std::shared_ptr<Context>& ctx, const std::shared_ptr<Node>& node,
    const std::string& request_topic, const std::string& response_topic, const dclcpp::QoS& qos,
    std::size_t pending, dclcpp::Duration default_timeout,
    const dclcpp::MessageTypeDescriptor& request_type,
    const dclcpp::MessageTypeDescriptor& response_type,
    std::function<std::shared_ptr<void>(const void*)> response_copy) {
    MaintenanceScope scope(ctx, "Node::create_client", request_topic);
    if (!node || !node->is_usable()) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "node is closed");
    }
    if (!Topic::is_valid_topic_name(request_topic)) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "invalid DDS topic name");
    }
    if (!Topic::is_valid_topic_name(response_topic)) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "invalid DDS topic name");
    }
    if (request_topic == response_topic) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter, "request and response topics must differ");
    }
    const auto resolved = QosProfile::from_qos(qos);
    if (pending == 0) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "pending must be positive");
    }
    if (default_timeout <= dclcpp::Duration::zero()) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "default_timeout must be positive");
    }
    const std::size_t pending_max = pending;
    const dclcpp::Duration effective_default_timeout = default_timeout;
    auto req_type = ctx->register_type(request_type, "Node::create_client", request_topic);
    auto rep_type = ctx->register_type(response_type, "Node::create_client", request_topic);
    auto req_topic =
        ctx->get_or_create_topic(request_topic, req_type, "Node::create_client", request_topic);
    auto rep_topic =
        ctx->get_or_create_topic(response_topic, rep_type, "Node::create_client", request_topic);
    eprosima::fastdds::dds::DataWriter* request_writer =
        ctx->create_datawriter(req_topic, resolved);
    if (!request_writer) {
        if (req_topic->reference_count() == 0) (void)ctx->release_topic(req_topic);
        if (rep_topic->reference_count() == 0) (void)ctx->release_topic(rep_topic);
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "fastdds create request writer failed");
    }
    eprosima::fastdds::dds::DataReader* response_reader =
        ctx->create_datareader(rep_topic, resolved);
    if (!response_reader) {
        (void)ctx->delete_datawriter(request_writer);
        if (req_topic->reference_count() == 0) (void)ctx->release_topic(req_topic);
        if (rep_topic->reference_count() == 0) (void)ctx->release_topic(rep_topic);
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "fastdds create response reader failed");
    }
    auto client = std::shared_ptr<Client>(new Client(
        ctx, node, request_topic + " -> " + response_topic, rep_type, req_topic, rep_topic,
        request_writer, response_reader, std::move(response_copy), pending_max,
        effective_default_timeout));
    req_topic->retain();
    rep_topic->retain();
    node->add_client(client);
    return client;
}

bool Client::probe_service_ready([[maybe_unused]] const char* operation) const {
    auto ctx = context_.lock();
    if (!ctx) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
    OperationLease lease(ctx, operation, name_);
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || !request_writer_ || !response_reader_)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "client is closed");
    eprosima::fastdds::dds::PublicationMatchedStatus pub_status;
    eprosima::fastdds::dds::SubscriptionMatchedStatus sub_status;
    const auto rc1 = request_writer_->get_publication_matched_status(pub_status);
    if (rc1 != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK)
        throw dclcpp::Error(
            Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(rc1())),
            "get_publication_matched_status failed");
    const auto rc2 = response_reader_->get_subscription_matched_status(sub_status);
    if (rc2 != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK)
        throw dclcpp::Error(
            Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(rc2())),
            "get_subscription_matched_status failed");
    return pub_status.current_count > 0 && sub_status.current_count > 0;
}

bool Client::wait_for_service(dclcpp::Duration timeout) {
    auto ctx = context_.lock();
    if (!ctx) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
    Context::validate_timeout(timeout, true);
    if (in_callback()) {
        throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "wait_for_service from callback");
    }
    const auto deadline = Context::deadline_after(timeout);
    for (;;) {
        if (probe_service_ready("Client::wait_for_service")) return true;
        if (timeout == dclcpp::Duration::zero()) return false;
        const auto current = std::chrono::steady_clock::now();
        if (current >= deadline) return false;
        std::this_thread::sleep_for(
            std::min<dclcpp::Duration>(deadline - current, std::chrono::milliseconds(1)));
    }
}

bool Client::service_is_ready() const { return probe_service_ready("Client::service_is_ready"); }

std::string Client::get_request_topic_name() const {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || !request_topic_)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "client is closed");
    return request_topic_->name();
}

std::string Client::get_response_topic_name() const {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || !response_topic_)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "client is closed");
    return response_topic_->name();
}

std::shared_ptr<ResponseFutureState> Client::async_send_request(
    const void* value, std::optional<dclcpp::Duration> timeout) {
    auto ctx = context_.lock();
    if (!ctx) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
    std::shared_ptr<Node> node_ptr = node_;
    auto exec = node_ptr ? node_ptr->executor() : nullptr;
    if (!node_ptr || !exec) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::PreconditionNotMet, "client node is not attached to Executor");
    }
    if (exec->is_closed())
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "executor is closed");
    if (exec->is_stopped())
        throw dclcpp::Error(dclcpp::ErrorCode::NotEnabled, "executor is stopped");
    const dclcpp::Duration effective = timeout.value_or(default_timeout_);
    Context::validate_timeout(effective, false);
    OperationLease lease(ctx, "Client::async_send_request", name_);
    std::shared_ptr<ResponseFutureState> state;
    std::shared_ptr<PendingRequest> pending;
    {
        std::lock_guard<std::mutex> lock(pending_mu_);
        if (closed_ || !request_writer_ || !response_reader_)
            throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "client is closed");
        if (pending_.size() >= pending_max_)
            throw dclcpp::Error(dclcpp::ErrorCode::OutOfResources, "pending capacity exceeded");
        state = std::make_shared<ResponseFutureState>(
            shared_from_this(), name_, next_pending_id_++, Context::deadline_after(effective));
        pending = std::make_shared<PendingRequest>(
            state->pending_id(), state->deadline(), state, request_writer_->guid(),
            response_reader_->guid());
        pending_.push_back(pending);
        refresh_pending_count();
        eprosima::fastrtps::rtps::WriteParams params;
        params.related_sample_identity().writer_guid() = response_reader_->guid();
        const bool ok = request_writer_->write(const_cast<void*>(value), params);
        if (!ok) {
            auto it = std::find(pending_.begin(), pending_.end(), pending);
            if (it != pending_.end()) pending_.erase(it);
            refresh_pending_count();
            throw dclcpp::Error(dclcpp::ErrorCode::Error, "fastdds request write failed");
        }
        pending->commit(params.sample_identity());
    }
    exec->wake();
    return state;
}

void Client::terminalize_pending(
    dclcpp::RequestState status, dclcpp::ErrorCode code, const std::string& message) {
    std::lock_guard<std::mutex> lock(pending_mu_);
    for (auto& pending : pending_) {
        if (pending->future()) (void)pending->future()->try_terminalize(status, {}, code, message);
    }
    pending_.clear();
    refresh_pending_count();
}

std::optional<std::chrono::steady_clock::time_point> Client::sweep_deadlines(
    std::chrono::steady_clock::time_point now) {
    std::lock_guard<std::mutex> lock(pending_mu_);
    std::optional<std::chrono::steady_clock::time_point> next_deadline;
    for (auto it = pending_.begin(); it != pending_.end();) {
        auto& pending = *it;
        if (pending->future() && pending->future()->state() != dclcpp::RequestState::Pending) {
            it = pending_.erase(it);
            continue;
        }
        if (pending->deadline() <= now) {
            if (pending->future())
                (void)pending->future()->try_terminalize(
                    dclcpp::RequestState::TimedOut, {}, dclcpp::ErrorCode::Timeout,
                    "request timed out");
            it = pending_.erase(it);
            continue;
        }
        if (!next_deadline || pending->deadline() < *next_deadline) {
            next_deadline = pending->deadline();
        }
        ++it;
    }
    refresh_pending_count();
    return next_deadline;
}

bool Client::cancel_future(ResponseFutureState* future) {
    std::lock_guard<std::mutex> lock(pending_mu_);
    auto it = pending_.begin();
    for (; it != pending_.end(); ++it) {
        if ((*it)->future().get() == future) break;
    }
    if (it == pending_.end()) {
        return future->try_terminalize(
            dclcpp::RequestState::Cancelled, {}, dclcpp::ErrorCode::Cancelled, "request cancelled");
    }
    if (!future->try_terminalize(
            dclcpp::RequestState::Cancelled, {}, dclcpp::ErrorCode::Cancelled,
            "request cancelled")) {
        return false;
    }
    pending_.erase(it);
    refresh_pending_count();
    return true;
}

void Client::close() {
    auto ctx = context_.lock();
    if (!ctx) {
        std::lock_guard<std::mutex> lock(mu_);
        closed_ = true;
        return;
    }
    terminalize_pending(
        dclcpp::RequestState::Cancelled, dclcpp::ErrorCode::Cancelled, "client closed");
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) return;
    bool failed = false;
    if (request_writer_) {
        if (ctx->delete_datawriter(request_writer_)) {
            request_writer_ = nullptr;
        } else {
            failed = true;
        }
    }
    if (response_reader_) {
        if (ctx->delete_datareader(response_reader_)) {
            response_reader_ = nullptr;
        } else {
            failed = true;
        }
    }
    if (!request_writer_ && request_topic_) {
        if (ctx->release_topic(request_topic_))
            request_topic_.reset();
        else
            failed = true;
    }
    if (!response_reader_ && response_topic_) {
        if (ctx->release_topic(response_topic_))
            response_topic_.reset();
        else
            failed = true;
    }
    closed_ = true;
    if (node_) node_->remove_client(this);
    if (failed) throw dclcpp::Error(dclcpp::ErrorCode::CleanupFailed, "client cleanup failed");
}

Client::~Client() noexcept {
    if (closed_) return;
    terminalize_pending(
        dclcpp::RequestState::Cancelled, dclcpp::ErrorCode::Cancelled, "client closed");
    auto ctx = context_.lock();
    if (!ctx) {
        closed_ = true;
        return;
    }
    try {
        MaintenanceScope scope(ctx, "Client::~Client", name_);
        close();
    } catch (const dclcpp::Error& e) {
        if (e.code() != dclcpp::ErrorCode::AlreadyDeleted) defer_close(ctx);
    } catch (...) {
        defer_close(ctx);
    }
}

void Client::defer_close(const std::shared_ptr<Context>& ctx) {
    terminalize_pending(
        dclcpp::RequestState::Cancelled, dclcpp::ErrorCode::Cancelled, "client closed");
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) return;
    auto writer = request_writer_;
    auto reader = response_reader_;
    auto req_topic = std::move(request_topic_);
    auto resp_topic = std::move(response_topic_);
    request_writer_ = nullptr;
    response_reader_ = nullptr;
    closed_ = true;
    if (!ctx) return;
    ctx->enqueue_cleanup([weak_ctx = context_, writer, reader, req_topic, resp_topic]() {
        if (auto context = weak_ctx.lock()) {
            if (writer) (void)context->delete_datawriter(writer);
            if (reader) (void)context->delete_datareader(reader);
            if (req_topic) (void)context->release_topic(req_topic);
            if (resp_topic) (void)context->release_topic(resp_topic);
        }
    });
}

bool Client::is_closed() const noexcept {
    try {
        std::lock_guard<std::mutex> lock(mu_);
        return closed_;
    } catch (...) {
        return true;
    }
}

bool Client::is_usable() const noexcept { return !closed_ && response_reader_ != nullptr; }

void Client::add_to_wait_set(eprosima::fastdds::dds::WaitSet& waitset) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (response_reader_ && !closed_) {
        (void)waitset.attach_condition(response_reader_->get_statuscondition());
    }
}

bool Client::is_ready() const noexcept {
    if (!response_reader_) return false;
    if (response_reader_->get_statuscondition().get_trigger_value()) return true;
    try {
        return response_reader_->get_unread_count() > 0;
    } catch (...) {
        return false;
    }
}

bool Client::execute() {
    bool progress = false;
    if (!response_reader_ || !response_type_) return false;
    SampleBuffer sample(*response_type_);
    if (!sample) {
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "createData failed");
    }
    for (int i = 0; i < 16; ++i) {
        eprosima::fastdds::dds::SampleInfo info;
        const auto rc = response_reader_->take_next_sample(sample.get(), &info);
        if (rc == eprosima::fastrtps::types::ReturnCode_t::RETCODE_NO_DATA) break;
        if (rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
            throw dclcpp::Error(
                Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(rc())),
                "take_next_sample failed");
        }
        if (!info.valid_data) continue;
        std::shared_ptr<ResponseFutureState> matched;
        const auto& related = info.related_sample_identity;
        {
            std::lock_guard<std::mutex> lock(pending_mu_);
            for (auto& pending : pending_) {
                if (!pending->is_committed() || !pending->future() ||
                    pending->future()->state() != dclcpp::RequestState::Pending)
                    continue;
                if (pending->matches_response(related)) {
                    matched = pending->future();
                    break;
                }
            }
        }
        if (matched) {
            std::shared_ptr<void> copy;
            if (response_copy_) {
                try {
                    copy = response_copy_(sample.get());
                } catch (const std::exception& e) {
                    Logger::warning("dclcpp", std::string("response copy exception: ") + e.what());
                }
            }
            if (matched->try_terminalize(
                    dclcpp::RequestState::Succeeded, std::move(copy), dclcpp::ErrorCode::Error,
                    "")) {
                progress = true;
            }
            std::lock_guard<std::mutex> lock(pending_mu_);
            pending_.erase(
                std::remove_if(
                    pending_.begin(), pending_.end(),
                    [&](const std::shared_ptr<PendingRequest>& pending) {
                        return pending->future() == matched;
                    }),
                pending_.end());
            refresh_pending_count();
        }
    }
    return progress;
}

std::shared_ptr<Waitable> Client::waitable() {
    if (!is_usable()) return {};
    return shared_from_this();
}

}  // namespace dds
