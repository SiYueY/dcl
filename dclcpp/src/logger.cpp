#include "internal.hpp"

#include <atomic>
#include <iostream>
#include <mutex>
#include <string>

namespace dclcpp {

struct Logger::State {
    std::string name;
    std::atomic<LogLevel> level{LogLevel::Info};
    static std::mutex& output_mutex() {
        static std::mutex m;
        return m;
    }
    static void emit(const std::shared_ptr<State>& state, LogLevel lvl,
                     std::string_view msg) noexcept {
        if (!state) return;
        if (static_cast<int>(lvl) < static_cast<int>(state->level.load(std::memory_order_relaxed))) {
            return;
        }
        const char* tag = "INFO";
        switch (lvl) {
            case LogLevel::Debug: tag = "DEBUG"; break;
            case LogLevel::Info: tag = "INFO"; break;
            case LogLevel::Warning: tag = "WARN"; break;
            case LogLevel::Error: tag = "ERROR"; break;
            case LogLevel::Fatal: tag = "FATAL"; break;
        }
        try {
            std::lock_guard<std::mutex> lock(output_mutex());
            std::cerr << "[" << tag << "] [" << state->name << "] " << msg << "\n";
        } catch (...) {
        }
    }
};

Logger::Logger(std::shared_ptr<State> state) : state_(std::move(state)) {}

std::string_view Logger::name() const noexcept {
    return state_ ? std::string_view(state_->name) : std::string_view{};
}

void Logger::set_level(LogLevel level) noexcept {
    if (state_) state_->level.store(level, std::memory_order_relaxed);
}

void Logger::debug(std::string_view msg) const noexcept { State::emit(state_, LogLevel::Debug, msg); }
void Logger::info(std::string_view msg) const noexcept { State::emit(state_, LogLevel::Info, msg); }
void Logger::warning(std::string_view msg) const noexcept { State::emit(state_, LogLevel::Warning, msg); }
void Logger::error(std::string_view msg) const noexcept { State::emit(state_, LogLevel::Error, msg); }
void Logger::fatal(std::string_view msg) const noexcept { State::emit(state_, LogLevel::Fatal, msg); }

Logger Node::get_logger() const {
    auto state = std::make_shared<Logger::State>();
    auto nb = NodeAccess::backing(*this);
    state->name = nb ? nb->fqn : std::string("dclcpp");
    return Logger(std::move(state));
}

}  // namespace dclcpp
