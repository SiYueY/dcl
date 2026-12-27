#pragma once

#include "context.hpp"
#include "waitable.hpp"

#include <fastdds/dds/core/condition/WaitSet.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace dds {

class Node;
class Topic;
class Type;
class Executor;

class Server : public Waitable, public std::enable_shared_from_this<Server> {
public:
    ~Server() noexcept;
    static std::shared_ptr<Server> create(
        const std::shared_ptr<Context>& ctx, const std::shared_ptr<Node>& node,
        const std::string& request_topic, const std::string& response_topic, const dclcpp::QoS& qos,
        const dclcpp::MessageTypeDescriptor& request_type,
        const dclcpp::MessageTypeDescriptor& response_type,
        std::function<void(const void*, void*)> handler);

    std::string get_request_topic_name() const;
    std::string get_response_topic_name() const;
    void close();
    bool is_closed() const noexcept;

    const std::string& name() const noexcept { return name_; }
    const std::shared_ptr<Node>& node() const noexcept { return node_; }

    bool is_usable() const noexcept override;
    void add_to_wait_set(eprosima::fastdds::dds::WaitSet& waitset) const override;
    bool is_ready() const noexcept override;
    bool execute() override;
    std::shared_ptr<Waitable> waitable();

private:
    void defer_close(const std::shared_ptr<Context>& ctx);
    Server(
        std::weak_ptr<Context> context, std::shared_ptr<Node> node, std::string name,
        std::shared_ptr<Type> request_type, std::shared_ptr<Type> response_type,
        std::shared_ptr<Topic> request_topic, std::shared_ptr<Topic> response_topic,
        eprosima::fastdds::dds::DataReader* request_reader,
        eprosima::fastdds::dds::DataWriter* response_writer,
        std::function<void(const void*, void*)> handler);

    std::weak_ptr<Context> context_;
    std::shared_ptr<Node> node_;
    std::string name_;
    std::shared_ptr<Type> request_type_;
    std::shared_ptr<Type> response_type_;
    std::shared_ptr<Topic> request_topic_;
    std::shared_ptr<Topic> response_topic_;
    eprosima::fastdds::dds::DataReader* request_reader_ = nullptr;
    eprosima::fastdds::dds::DataWriter* response_writer_ = nullptr;
    std::function<void(const void*, void*)> handler_;
    mutable std::mutex mu_;
    bool closed_ = false;
};

}  // namespace dds
