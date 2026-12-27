#pragma once

#include "qos_profile.hpp"

#include <dclcpp/dds.hpp>

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/publisher/qos/DataWriterQos.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/qos/DataReaderQos.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <optional>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace dds {

class Context;
class Node;
class Type;
class Topic;
class TypeManager;
class TopicManager;
class Executor;

struct ContextConfig {
    std::optional<std::uint32_t> domain_id;
    std::string xml_path;
    std::string participant_profile;
};

class Context : public std::enable_shared_from_this<Context> {
public:
    ~Context();
    static std::shared_ptr<Context> create(const ContextConfig& options);
    static void validate_timeout(dclcpp::Duration timeout, bool allow_zero);
    static std::chrono::steady_clock::time_point deadline_after(dclcpp::Duration duration) noexcept;
    void shutdown(bool noexcept_mode);
    bool is_shutdown() const noexcept;
    std::shared_ptr<Node> create_node(const std::string& name);
    void remove_node(const Node* node) noexcept;

    std::shared_ptr<Type> register_type(
        const dclcpp::MessageTypeDescriptor& type, [[maybe_unused]] const char* operation,
        [[maybe_unused]] const std::string& resource);
    std::shared_ptr<Topic> get_or_create_topic(
        const std::string& name, const std::shared_ptr<Type>& type,
        [[maybe_unused]] const char* operation, [[maybe_unused]] const std::string& resource);
    bool release_topic(const std::shared_ptr<Topic>& topic) noexcept;

    static eprosima::fastdds::dds::DataWriterQos to_writer_qos(const QosProfile& profile);
    static eprosima::fastdds::dds::DataReaderQos to_reader_qos(const QosProfile& profile);

    eprosima::fastdds::dds::DataWriter* create_datawriter(
        const std::shared_ptr<Topic>& topic, const QosProfile& qos);
    bool delete_datawriter(eprosima::fastdds::dds::DataWriter* writer) noexcept;
    eprosima::fastdds::dds::DataReader* create_datareader(
        const std::shared_ptr<Topic>& topic, const QosProfile& qos);
    bool delete_datareader(eprosima::fastdds::dds::DataReader* reader) noexcept;

    void enqueue_cleanup(std::function<void()> task) noexcept;
    void drain_cleanup() noexcept;
    void drain_cleanup_if_idle() noexcept;

private:
    friend class OperationLease;
    friend class MaintenanceScope;
    friend class Executor;

    Context() = default;

    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool closed_ = false;
    bool maintenance_ = false;
    bool spin_owned_ = false;
    int active_ops_ = 0;
    eprosima::fastdds::dds::DomainParticipant* participant_ = nullptr;
    eprosima::fastdds::dds::Publisher* publisher_ = nullptr;
    eprosima::fastdds::dds::Subscriber* subscriber_ = nullptr;
    std::unique_ptr<TypeManager> type_manager_;
    std::unique_ptr<TopicManager> topic_manager_;
    std::vector<std::weak_ptr<Node>> nodes_;
    std::shared_ptr<Executor> executor_;
    std::mutex cleanup_mu_;
    std::vector<std::function<void()>> cleanup_tasks_;
};

class OperationLease {
public:
    OperationLease() = default;
    OperationLease(
        std::shared_ptr<Context> ctx, [[maybe_unused]] const char* operation,
        [[maybe_unused]] const std::string& resource);
    OperationLease(const OperationLease&) = delete;
    OperationLease& operator=(const OperationLease&) = delete;
    OperationLease(OperationLease&& other) noexcept;
    OperationLease& operator=(OperationLease&& other) noexcept;
    ~OperationLease();
    void release() noexcept;

private:
    std::shared_ptr<Context> ctx_;
    bool active_ = false;
};

class MaintenanceScope {
public:
    MaintenanceScope() = default;
    MaintenanceScope(
        std::shared_ptr<Context> ctx, [[maybe_unused]] const char* operation,
        [[maybe_unused]] const std::string& resource);
    MaintenanceScope(const MaintenanceScope&) = delete;
    MaintenanceScope& operator=(const MaintenanceScope&) = delete;
    MaintenanceScope(MaintenanceScope&& other) noexcept;
    MaintenanceScope& operator=(MaintenanceScope&& other) noexcept;
    ~MaintenanceScope();
    void release() noexcept;

private:
    std::shared_ptr<Context> ctx_;
    bool active_ = false;
};

}  // namespace dds
