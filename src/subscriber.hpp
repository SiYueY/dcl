#pragma once

#include "context.hpp"
#include "waitable.hpp"

#include <dclcpp/dds.hpp>

#include <fastdds/dds/core/condition/WaitSet.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace dds {

class Node;
class Topic;
class Type;

class Subscriber : public Waitable, public std::enable_shared_from_this<Subscriber> {
public:
    ~Subscriber() noexcept;
    static std::shared_ptr<Subscriber> create(
        const std::shared_ptr<Context>& ctx, const std::shared_ptr<Node>& node,
        const std::string& name, const dclcpp::QoS& qos, const dclcpp::MessageTypeDescriptor& type,
        std::function<void(const void*)> callback);

    std::size_t get_publisher_count() const;
    dclcpp::QoS get_qos() const;
    std::string get_topic_name() const;
    bool subscribe(void* message, dclcpp::Duration timeout);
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
    Subscriber(
        std::weak_ptr<Context> context, std::shared_ptr<Node> node, std::string name,
        std::shared_ptr<Type> type, std::shared_ptr<Topic> topic,
        eprosima::fastdds::dds::DataReader* reader, std::function<void(const void*)> callback,
        dclcpp::QoS actual_qos);

    std::weak_ptr<Context> context_;
    std::shared_ptr<Node> node_;
    std::string name_;
    std::shared_ptr<Type> type_;
    std::shared_ptr<Topic> topic_;
    eprosima::fastdds::dds::DataReader* reader_ = nullptr;
    const std::function<void(const void*)> callback_;
    dclcpp::QoS actual_qos_;
    mutable std::mutex mu_;
    bool closed_ = false;
};

}  // namespace dds
