#include "topic.hpp"

#include "type.hpp"

#include <fastdds/dds/domain/DomainParticipant.hpp>

#include <memory>
#include <string>
#include <utility>

namespace dds {

bool Topic::is_valid_topic_name(const std::string& name) noexcept {
    return !name.empty() && name.size() <= 255 && name.find('\0') == std::string::npos;
}

Topic::Topic(
    std::string name, std::string dds_name, std::string type_identifier,
    eprosima::fastdds::dds::Topic* topic)
: name_(std::move(name)),
  dds_name_(std::move(dds_name)),
  type_identifier_(std::move(type_identifier)),
  topic_(topic) {}

bool Topic::matches(const Type& type) const noexcept {
    return dds_name_ == type.dds_name() && type_identifier_ == type.type_identifier();
}

std::shared_ptr<Topic> TopicManager::get_or_create_topic(
    const std::string& name, const std::shared_ptr<Type>& type,
    [[maybe_unused]] const char* operation, [[maybe_unused]] const std::string& resource) {
    if (auto it = topics_.find(name); it != topics_.end()) {
        if (!it->second->matches(*type)) {
            throw dclcpp::Error(
                dclcpp::ErrorCode::PreconditionNotMet, "topic type/owner conflict: " + name);
            ;
        }
        return it->second;
    }
    if (!participant_ || !type) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
        ;
    }
    eprosima::fastdds::dds::Topic* topic = participant_->create_topic(
        name, type->dds_name(), eprosima::fastdds::dds::TOPIC_QOS_DEFAULT);
    if (!topic) {
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "fastdds create_topic failed: " + name);
        ;
    }
    auto entry =
        std::shared_ptr<Topic>(new Topic(name, type->dds_name(), type->type_identifier(), topic));
    topics_.emplace(name, entry);
    return entry;
}

bool TopicManager::release_topic(const std::shared_ptr<Topic>& topic) noexcept {
    try {
        if (!topic) return true;
        if (topic->references_ > 0) --topic->references_;
        if (topic->references_ == 0 && topic->topic_) {
            if (!participant_) return false;
            if (participant_->delete_topic(topic->topic_) !=
                eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK)
                return false;
            topic->topic_ = nullptr;
            topics_.erase(topic->name_);
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool TopicManager::cleanup_unused() noexcept {
    try {
        bool ok = true;
        for (auto it = topics_.begin(); it != topics_.end();) {
            auto& entry = it->second;
            if (entry->references_ != 0) {
                ok = false;
                ++it;
                continue;
            }
            if (entry->topic_) {
                if (!participant_ || participant_->delete_topic(entry->topic_) !=
                                         eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                    ok = false;
                    ++it;
                    continue;
                }
                entry->topic_ = nullptr;
            }
            it = topics_.erase(it);
        }
        return ok;
    } catch (...) {
        return false;
    }
}

}  // namespace dds
