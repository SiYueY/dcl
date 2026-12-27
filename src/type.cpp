#include "utils.hpp"
#include "type.hpp"

#include <fastdds/dds/domain/DomainParticipant.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <typeinfo>
#include <utility>

namespace dds {

namespace {

std::string make_type_identifier(const std::string& dds_name, const std::string& cpp_type_name) {
    const std::string input = dds_name + "\n" + cpp_type_name;
    constexpr uint64_t seeds[4] = {
        1469598103934665603ULL, 1099511628211ULL, 14695981039346656037ULL, 0xcbf29ce484222325ULL};
    constexpr uint64_t prime = 1099511628211ULL;
    std::string result;
    result.reserve(64);
    char buffer[17];
    for (uint64_t seed : seeds) {
        uint64_t hash = seed;
        for (unsigned char c : input) {
            hash ^= static_cast<uint64_t>(c);
            hash *= prime;
        }
        std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
        result += buffer;
    }
    return result;
}

}  // namespace

Type::Type(
    std::string dds_name, std::string type_identifier, bool keyed,
    eprosima::fastdds::dds::TypeSupport support)
: dds_name_(std::move(dds_name)),
  type_identifier_(std::move(type_identifier)),
  keyed_(keyed),
  support_(std::move(support)) {}

void* Type::create_sample() const { return support_->createData(); }

void Type::destroy_sample(void* sample) const noexcept {
    if (sample) support_->deleteData(sample);
}

std::shared_ptr<Type> TypeManager::register_type(
    const dclcpp::MessageTypeDescriptor& descriptor, [[maybe_unused]] const char* operation,
    [[maybe_unused]] const std::string& resource) {
    if (!participant_) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
        ;
    }
    if (!descriptor.create_topic_data_type || !descriptor.destroy_topic_data_type) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::PreconditionNotMet, "invalid MessageTypeDescriptor descriptor");
        ;
    }
    void* raw = descriptor.create_topic_data_type();
    if (!raw) {
        throw dclcpp::Error(dclcpp::ErrorCode::Error, "create_topic_data_type returned null");
        ;
    }
    auto* data_type = static_cast<eprosima::fastdds::dds::TopicDataType*>(raw);
    auto destroy = descriptor.destroy_topic_data_type;
    eprosima::fastdds::dds::TypeSupport support;
    support.reset(data_type, [destroy](eprosima::fastdds::dds::TopicDataType* p) noexcept {
        if (p && destroy) destroy(p);
    });
    const std::string name = support.get_type_name();
    if (name.empty()) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::PreconditionNotMet, "TopicDataType registered type name is empty");
        ;
    }
    const std::string identifier = make_type_identifier(name, typeid(*data_type).name());
    const std::string key = name + "\n" + identifier;
    if (auto it = types_.find(key); it != types_.end()) return it->second;
    for (const auto& kv : types_) {
        if (kv.second->dds_name() == name && kv.second->type_identifier() != identifier) {
            throw dclcpp::Error(
                dclcpp::ErrorCode::PreconditionNotMet, "registered type owner conflict: " + name);
            ;
        }
    }
    const eprosima::fastrtps::types::ReturnCode_t rc = participant_->register_type(support, name);
    if (rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        throw dclcpp::Error(
            Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(rc())),
            "fastdds register_type failed");
        ;
    }
    const bool keyed = data_type->m_isGetKeyDefined;
    auto entry = std::shared_ptr<Type>(new Type(name, identifier, keyed, std::move(support)));
    types_.emplace(key, entry);
    return entry;
}

void TypeManager::clear() noexcept {
    try {
        types_.clear();
    } catch (...) {
    }
}

}  // namespace dds
