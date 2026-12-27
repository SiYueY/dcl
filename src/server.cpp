#include "utils.hpp"
#include "server.hpp"

#include "callback_scope.hpp"
#include "logger.hpp"
#include "node.hpp"
#include "topic.hpp"
#include "type.hpp"

#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/SampleInfo.hpp>
#include <fastrtps/rtps/common/WriteParams.h>

#include <exception>
#include <memory>
#include <mutex>
#include <utility>

namespace dds {

Server::Server(
    std::weak_ptr<Context> context, std::shared_ptr<Node> node, std::string name,
    std::shared_ptr<Type> request_type, std::shared_ptr<Type> response_type,
    std::shared_ptr<Topic> request_topic, std::shared_ptr<Topic> response_topic,
    eprosima::fastdds::dds::DataReader* request_reader,
    eprosima::fastdds::dds::DataWriter* response_writer,
    std::function<void(const void*, void*)> handler)
: context_(std::move(context)),
  node_(std::move(node)),
  name_(std::move(name)),
  request_type_(std::move(request_type)),
  response_type_(std::move(response_type)),
  request_topic_(std::move(request_topic)),
  response_topic_(std::move(response_topic)),
  request_reader_(request_reader),
  response_writer_(response_writer),
  handler_(std::move(handler)) {}

std::shared_ptr<Server> Server::create(
    const std::shared_ptr<Context>& ctx, const std::shared_ptr<Node>& node,
    const std::string& request_topic, const std::string& response_topic, const dclcpp::QoS& qos,
    const dclcpp::MessageTypeDescriptor& request_type,
    const dclcpp::MessageTypeDescriptor& response_type,
    std::function<void(const void*, void*)> handler) {
    MaintenanceScope scope(ctx, "Node::create_server", request_topic);
    if (!node || !node->is_usable()) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "node is closed");
    }
    if (!handler) throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "handler is required");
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
    if (!resolved.reliable() || resolved.transient_local()) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::InconsistentPolicy, "server requires RELIABLE + VOLATILE QoS");
    }
    auto req_type = ctx->register_type(request_type, "Node::create_server", request_topic);
    auto rep_type = ctx->register_type(response_type, "Node::create_server", request_topic);
    auto req_topic =
        ctx->get_or_create_topic(request_topic, req_type, "Node::create_server", request_topic);
    auto rep_topic =
        ctx->get_or_create_topic(response_topic, rep_type, "Node::create_server", request_topic);
    eprosima::fastdds::dds::DataReader* reader = ctx->create_datareader(req_topic, resolved);
    if (!reader) {
        if (req_topic->reference_count() == 0) (void)ctx->release_topic(req_topic);
        if (rep_topic->reference_count() == 0) (void)ctx->release_topic(rep_topic);
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "fastdds create request reader failed");
    }
    eprosima::fastdds::dds::DataWriter* writer = ctx->create_datawriter(rep_topic, resolved);
    if (!writer) {
        (void)ctx->delete_datareader(reader);
        if (req_topic->reference_count() == 0) (void)ctx->release_topic(req_topic);
        if (rep_topic->reference_count() == 0) (void)ctx->release_topic(rep_topic);
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "fastdds create response writer failed");
    }
    auto server = std::shared_ptr<Server>(new Server(
        ctx, node, request_topic + " <- " + response_topic, req_type, rep_type, req_topic,
        rep_topic, reader, writer, std::move(handler)));
    req_topic->retain();
    rep_topic->retain();
    node->add_server(server);
    return server;
}

void Server::close() {
    auto ctx = context_.lock();
    if (!ctx) {
        std::lock_guard<std::mutex> lock(mu_);
        closed_ = true;
        return;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) return;
    bool failed = false;
    if (request_reader_) {
        if (ctx->delete_datareader(request_reader_)) {
            request_reader_ = nullptr;
        } else {
            failed = true;
        }
    }
    if (response_writer_) {
        if (ctx->delete_datawriter(response_writer_)) {
            response_writer_ = nullptr;
        } else {
            failed = true;
        }
    }
    if (!request_reader_ && request_topic_) {
        if (ctx->release_topic(request_topic_))
            request_topic_.reset();
        else
            failed = true;
    }
    if (!response_writer_ && response_topic_) {
        if (ctx->release_topic(response_topic_))
            response_topic_.reset();
        else
            failed = true;
    }
    closed_ = true;
    if (node_) node_->remove_server(this);
    if (failed) throw dclcpp::Error(dclcpp::ErrorCode::CleanupFailed, "server cleanup failed");
}

Server::~Server() noexcept {
    if (closed_) return;
    auto ctx = context_.lock();
    if (!ctx) {
        closed_ = true;
        return;
    }
    try {
        MaintenanceScope scope(ctx, "Server::~Server", name_);
        close();
    } catch (const dclcpp::Error& e) {
        if (e.code() != dclcpp::ErrorCode::AlreadyDeleted) defer_close(ctx);
    } catch (...) {
        defer_close(ctx);
    }
}

void Server::defer_close(const std::shared_ptr<Context>& ctx) {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) return;
    auto reader = request_reader_;
    auto writer = response_writer_;
    auto req_topic = std::move(request_topic_);
    auto resp_topic = std::move(response_topic_);
    request_reader_ = nullptr;
    response_writer_ = nullptr;
    closed_ = true;
    if (!ctx) return;
    ctx->enqueue_cleanup([weak_ctx = context_, reader, writer, req_topic, resp_topic]() {
        if (auto context = weak_ctx.lock()) {
            if (reader) (void)context->delete_datareader(reader);
            if (writer) (void)context->delete_datawriter(writer);
            if (req_topic) (void)context->release_topic(req_topic);
            if (resp_topic) (void)context->release_topic(resp_topic);
        }
    });
}

std::string Server::get_request_topic_name() const {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || !request_topic_)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "server is closed");
    return request_topic_->name();
}

std::string Server::get_response_topic_name() const {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_ || !response_topic_)
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "server is closed");
    return response_topic_->name();
}

bool Server::is_closed() const noexcept {
    try {
        std::lock_guard<std::mutex> lock(mu_);
        return closed_;
    } catch (...) {
        return true;
    }
}

bool Server::is_usable() const noexcept { return !closed_ && request_reader_ != nullptr; }

void Server::add_to_wait_set(eprosima::fastdds::dds::WaitSet& waitset) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (request_reader_ && !closed_) {
        (void)waitset.attach_condition(request_reader_->get_statuscondition());
    }
}

bool Server::is_ready() const noexcept {
    if (!request_reader_) return false;
    if (request_reader_->get_statuscondition().get_trigger_value()) return true;
    try {
        return request_reader_->get_unread_count() > 0;
    } catch (...) {
        return false;
    }
}

bool Server::execute() {
    bool progress = false;
    if (!request_reader_ || !request_type_ || !response_type_) return false;
    SampleBuffer request(*request_type_);
    SampleBuffer response(*response_type_);
    if (!request || !response) {
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "createData failed");
    }
    for (int i = 0; i < 16; ++i) {
        eprosima::fastdds::dds::SampleInfo info;
        const auto rc = request_reader_->take_next_sample(request.get(), &info);
        if (rc == eprosima::fastrtps::types::ReturnCode_t::RETCODE_NO_DATA) break;
        if (rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
            throw dclcpp::Error(
                Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(rc())),
                "take_next_sample failed");
        }
        if (!info.valid_data) continue;
        progress = true;
        std::function<void(const void*, void*)> handler;
        {
            std::lock_guard<std::mutex> lock(mu_);
            handler = handler_;
        }
        bool ok = false;
        {
            CallbackScope scope;
            try {
                if (handler) handler(request.get(), response.get());
                ok = true;
            } catch (const std::exception& e) {
                Logger::warning("dclcpp", std::string("server handler exception: ") + e.what());
            } catch (...) {
                Logger::warning("dclcpp", "server handler exception: unknown exception");
            }
        }
        if (ok && response_writer_) {
            eprosima::fastrtps::rtps::WriteParams params;
            params.related_sample_identity() = info.sample_identity;
            if (info.related_sample_identity.writer_guid() !=
                eprosima::fastrtps::rtps::GUID_t::unknown()) {
                params.related_sample_identity().writer_guid() =
                    info.related_sample_identity.writer_guid();
            }
            if (!response_writer_->write(response.get(), params)) {
                Logger::warning("dclcpp", "server response write: fastdds write failed");
            }
        }
    }
    return progress;
}

std::shared_ptr<Waitable> Server::waitable() {
    if (!is_usable()) return {};
    return shared_from_this();
}

}  // namespace dds
