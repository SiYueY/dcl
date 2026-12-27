#pragma once

#include <dclcpp/dds.hpp>

#include <fastdds/dds/topic/TypeSupport.hpp>

#include <memory>
#include <string>
#include <unordered_map>

namespace eprosima::fastdds::dds {
class DomainParticipant;
}

namespace dds {

class Type {
public:
    const std::string& dds_name() const noexcept { return dds_name_; }
    const std::string& type_identifier() const noexcept { return type_identifier_; }
    bool keyed() const noexcept { return keyed_; }

    void* create_sample() const;
    void destroy_sample(void* sample) const noexcept;

private:
    friend class TypeManager;

    Type(
        std::string dds_name, std::string type_identifier, bool keyed,
        eprosima::fastdds::dds::TypeSupport support);

    std::string dds_name_;
    std::string type_identifier_;
    bool keyed_ = false;
    eprosima::fastdds::dds::TypeSupport support_;
};

class SampleBuffer {
public:
    explicit SampleBuffer(const Type& type) : type_(&type), data_(type.create_sample()) {}
    ~SampleBuffer() {
        if (data_) type_->destroy_sample(data_);
    }
    SampleBuffer(const SampleBuffer&) = delete;
    SampleBuffer& operator=(const SampleBuffer&) = delete;

    void* get() const noexcept { return data_; }
    explicit operator bool() const noexcept { return data_ != nullptr; }

private:
    const Type* type_;
    void* data_;
};

class TypeManager {
public:
    explicit TypeManager(eprosima::fastdds::dds::DomainParticipant* participant) noexcept
    : participant_(participant) {}

    std::shared_ptr<Type> register_type(
        const dclcpp::MessageTypeDescriptor& descriptor, [[maybe_unused]] const char* operation,
        [[maybe_unused]] const std::string& resource);
    void clear() noexcept;

private:
    eprosima::fastdds::dds::DomainParticipant* participant_ = nullptr;
    std::unordered_map<std::string, std::shared_ptr<Type>> types_;
};

}  // namespace dds
