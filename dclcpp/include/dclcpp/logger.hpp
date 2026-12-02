#pragma once
#include <dclcpp/visibility_control.hpp>
#include <memory>
#include <string_view>
namespace dclcpp {
enum class LogLevel { Debug, Info, Warning, Error, Fatal };
class DCLCPP_PUBLIC Logger {
public:
    std::string_view name() const noexcept;
    void set_level(LogLevel) noexcept;
    void debug(std::string_view) const noexcept;
    void info(std::string_view) const noexcept;
    void warning(std::string_view) const noexcept;
    void error(std::string_view) const noexcept;
    void fatal(std::string_view) const noexcept;
private:
    struct State;
    std::shared_ptr<State> state_;
    explicit Logger(std::shared_ptr<State>);
    friend class Node;
};
}
