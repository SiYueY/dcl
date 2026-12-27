#pragma once

#include <dclcpp/dds.hpp>

#include <fastdds/dds/topic/Topic.hpp>

#include <memory>
#include <string>
#include <unordered_map>

namespace eprosima::fastdds::dds {
class DomainParticipant;
}

namespace dds {

class Type;

class Topic {
public:
    static bool is_valid_topic_name(const std::string& name) noexcept;

    const std::string& name() const noexcept { return name_; }
    const std::string& dds_name() const noexcept { return dds_name_; }
    const std::string& type_identifier() const noexcept { return type_identifier_; }
    int reference_count() const noexcept { return references_; }
    void retain() noexcept { ++references_; }
    bool matches(const Type& type) const noexcept;

private:
    friend class TopicManager;
    friend class Context;

    Topic(
        std::string name, std::string dds_name, std::string type_identifier,
        eprosima::fastdds::dds::Topic* topic);
    eprosima::fastdds::dds::Topic* topic_handle() const noexcept { return topic_; }

    std::string name_;
    std::string dds_name_;
    std::string type_identifier_;
    eprosima::fastdds::dds::Topic* topic_ = nullptr;
    int references_ = 0;
};

class TopicManager {
public:
    explicit TopicManager(eprosima::fastdds::dds::DomainParticipant* participant) noexcept
    : participant_(participant) {}

    std::shared_ptr<Topic> get_or_create_topic(
        const std::string& name, const std::shared_ptr<Type>& type,
        [[maybe_unused]] const char* operation, [[maybe_unused]] const std::string& resource);
    bool release_topic(const std::shared_ptr<Topic>& topic) noexcept;
    bool cleanup_unused() noexcept;
    bool empty() const noexcept { return topics_.empty(); }

private:
    eprosima::fastdds::dds::DomainParticipant* participant_ = nullptr;
    std::unordered_map<std::string, std::shared_ptr<Topic>> topics_;
};

}  // namespace dds
