#pragma once

#include "context.hpp"

#include <dclcpp/dds.hpp>

#include <fastdds/dds/core/condition/WaitSet.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace dds {

class Node;
class Topic;

class Publisher {
public:
    ~Publisher() noexcept;
    static std::shared_ptr<Publisher> create(
        const std::shared_ptr<Context>& ctx, const std::shared_ptr<Node>& node,
        const std::string& name, const dclcpp::QoS& qos, const dclcpp::MessageTypeDescriptor& type);

    bool publish(const void* value);
    std::size_t get_subscriber_count() const;
    dclcpp::QoS get_qos() const;
    std::string get_topic_name() const;
    void close();
    bool is_closed() const noexcept;

    const std::string& name() const noexcept { return name_; }
    const std::shared_ptr<Node>& node() const noexcept { return node_; }

private:
    void defer_close(const std::shared_ptr<Context>& ctx);
    Publisher(
        std::weak_ptr<Context> context, std::shared_ptr<Node> node, std::string name,
        std::shared_ptr<Topic> topic, eprosima::fastdds::dds::DataWriter* writer,
        dclcpp::QoS actual_qos);

    std::weak_ptr<Context> context_;
    std::shared_ptr<Node> node_;
    std::string name_;
    std::shared_ptr<Topic> topic_;
    eprosima::fastdds::dds::DataWriter* writer_ = nullptr;
    dclcpp::QoS actual_qos_;
    mutable std::mutex mu_;
    bool closed_ = false;
};

}  // namespace dds
