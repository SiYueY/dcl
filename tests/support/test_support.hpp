#pragma once

#include "assertions.hpp"

#include <dclcpp/dclcpp.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>

namespace testsupport {

using namespace std::chrono_literals;

inline void expect_error(dclcpp::ErrorCode expected, const std::function<void()>& fn) {
    try {
        fn();
    } catch (const dclcpp::Error& error) {
        if (error.code() != expected) {
            std::fprintf(
                stderr, "unexpected error code %d wanted %d: %s\n",
                static_cast<int>(error.code()), static_cast<int>(expected), error.what());
            std::abort();
        }
        return;
    }
    std::fprintf(stderr, "expected dclcpp::Error not thrown\n");
    std::abort();
}

template <class Predicate>
inline bool wait_until(
    Predicate&& predicate, std::chrono::milliseconds timeout = 3000ms,
    std::chrono::milliseconds interval = 2ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        if (predicate()) return true;
        if (std::chrono::steady_clock::now() >= deadline) return predicate();
        std::this_thread::sleep_for(interval);
    }
}

template <class Predicate>
inline bool wait_spin(
    dclcpp::Executor& executor, Predicate&& predicate,
    std::chrono::milliseconds timeout = 3000ms,
    std::chrono::milliseconds interval = 5ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        if (predicate()) return true;
        if (std::chrono::steady_clock::now() >= deadline) return predicate();
        executor.spin_once(std::chrono::duration_cast<dclcpp::Duration>(interval));
    }
}

}  // namespace testsupport
