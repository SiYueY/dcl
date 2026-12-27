#include "logger.hpp"

#include <fastdds/dds/log/Log.hpp>

namespace dds {

namespace {
eprosima::fastdds::dds::Log::Kind to_fastdds_kind(Logger::Kind kind) noexcept {
    switch (kind) {
        case Logger::Kind::Error:
            return eprosima::fastdds::dds::Log::Kind::Error;
        case Logger::Kind::Warning:
            return eprosima::fastdds::dds::Log::Kind::Warning;
        case Logger::Kind::Info:
            return eprosima::fastdds::dds::Log::Kind::Info;
    }
    return eprosima::fastdds::dds::Log::Kind::Info;
}
}  // namespace

void Logger::write(
    Kind kind, const char* category, const std::string& message, const char* file, int line,
    const char* function) noexcept {
    try {
        eprosima::fastdds::dds::Log::QueueLog(
            message, eprosima::fastdds::dds::Log::Context{file, line, function, category},
            to_fastdds_kind(kind));
    } catch (...) {
    }
}

void Logger::error(const char* category, const std::string& message) noexcept {
    write(Kind::Error, category, message, __FILE__, __LINE__, __func__);
}

void Logger::warning(const char* category, const std::string& message) noexcept {
    write(Kind::Warning, category, message, __FILE__, __LINE__, __func__);
}

void Logger::info(const char* category, const std::string& message) noexcept {
    write(Kind::Info, category, message, __FILE__, __LINE__, __func__);
}

}  // namespace dds
