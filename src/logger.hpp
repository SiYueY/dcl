#pragma once

#include <string>

namespace dds {

class Logger {
public:
    enum class Kind { Error, Warning, Info };

    static void write(
        Kind kind, const char* category, const std::string& message, const char* file, int line,
        const char* function) noexcept;
    static void error(const char* category, const std::string& message) noexcept;
    static void warning(const char* category, const std::string& message) noexcept;
    static void info(const char* category, const std::string& message) noexcept;
};

}  // namespace dds
