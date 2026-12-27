#pragma once

#include "context.hpp"
#include "request.hpp"
#include "response.hpp"
#include "waitable.hpp"

#include <fastdds/dds/core/condition/WaitSet.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dds {

class Node;
class Topic;
class Type;
class Executor;

class Client : public Waitable, public std::enable_shared_from_this<Client> {
public:
    ~Client() noexcept;
    static std::shared_ptr<Client> create(
        const std::shared_ptr<Context>& ctx, const std::shared_ptr<Node>& node,
        const std::string& request_topic, const std::string& response_topic, const dclcpp::QoS& qos,
        std::size_t pending, dclcpp::Duration default_timeout,
        const dclcpp::MessageTypeDescriptor& request_type,
        const dclcpp::MessageTypeDescriptor& response_type,
        std::function<std::shared_ptr<void>(const void*)> response_copy);

    bool wait_for_service(dclcpp::Duration timeout);
    bool service_is_ready() const;
    std::string get_request_topic_name() const;
    std::string get_response_topic_name() const;
    std::shared_ptr<ResponseFutureState> async_send_request(
        const void* value, std::optional<dclcpp::Duration> timeout);
    void close();
    bool is_closed() const noexcept;

    const std::string& name() const noexcept { return name_; }
    const std::shared_ptr<Node>& node() const noexcept { return node_; }

    bool is_usable() const noexcept override;
    bool has_pending() const noexcept {
        return pending_count_.load(std::memory_order_acquire) != 0;
    }
    void add_to_wait_set(eprosima::fastdds::dds::WaitSet& waitset) const override;
    bool is_ready() const noexcept override;
    bool execute() override;
    std::shared_ptr<Waitable> waitable();

private:
    friend class Executor;
    friend class ResponseFutureState;

    void defer_close(const std::shared_ptr<Context>& ctx);
    Client(
        std::weak_ptr<Context> context, std::shared_ptr<Node> node, std::string name,
        std::shared_ptr<Type> response_type, std::shared_ptr<Topic> request_topic,
        std::shared_ptr<Topic> response_topic, eprosima::fastdds::dds::DataWriter* request_writer,
        eprosima::fastdds::dds::DataReader* response_reader,
        std::function<std::shared_ptr<void>(const void*)> response_copy, std::size_t pending_max,
        dclcpp::Duration default_timeout);

    bool probe_service_ready([[maybe_unused]] const char* operation) const;
    void terminalize_pending(
        dclcpp::RequestState status, dclcpp::ErrorCode code, const std::string& message);
    std::optional<std::chrono::steady_clock::time_point> sweep_deadlines(
        std::chrono::steady_clock::time_point now);
    bool cancel_future(ResponseFutureState* future);
    void refresh_pending_count() noexcept {
        pending_count_.store(pending_.size(), std::memory_order_release);
    }

    std::weak_ptr<Context> context_;
    std::shared_ptr<Node> node_;
    std::string name_;
    std::shared_ptr<Type> response_type_;
    std::shared_ptr<Topic> request_topic_;
    std::shared_ptr<Topic> response_topic_;
    eprosima::fastdds::dds::DataWriter* request_writer_ = nullptr;
    eprosima::fastdds::dds::DataReader* response_reader_ = nullptr;
    std::function<std::shared_ptr<void>(const void*)> response_copy_;
    std::size_t pending_max_ = 64;
    dclcpp::Duration default_timeout_ = std::chrono::seconds(1);
    mutable std::mutex mu_;
    std::mutex pending_mu_;
    bool closed_ = false;
    uint64_t next_pending_id_ = 1;
    std::vector<std::shared_ptr<PendingRequest>> pending_;
    std::atomic<std::size_t> pending_count_{0};
};

}  // namespace dds
