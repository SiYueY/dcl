#ifndef DMW_IMPL__REALTIME_MONITOR_HPP_
#define DMW_IMPL__REALTIME_MONITOR_HPP_

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "dmw/result.hpp"

namespace dmw::impl {

class ClockState;

/// One event-driven CLOCK_REALTIME discontinuity adapter per Context. Only
/// the Context shutdown owner stops/joins the worker; clocks register weakly.
class RealtimeMonitor {
public:
    using Handle = std::uint64_t;
    static Result<std::shared_ptr<RealtimeMonitor>> create();
    ~RealtimeMonitor() noexcept;

    Result<Handle> register_clock(const std::shared_ptr<ClockState>& clock);
    void unregister_clock(Handle handle) noexcept;
    void stop() noexcept;
    bool healthy() const noexcept {
        return !failed_.load(std::memory_order_acquire) &&
               !stopping_.load(std::memory_order_acquire);
    }

private:
    RealtimeMonitor() = default;
    // 0: armed, 1: armed with a concurrent discontinuity, -1: failed.
    int arm() noexcept;
    void run() noexcept;
    void notify(bool backward, bool failed) noexcept;

    int timer_fd_{-1};
    int stop_fd_{-1};
    std::thread worker_;
    std::mutex stop_mutex_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> failed_{false};
    std::mutex registry_mutex_;
    Handle next_handle_{1};
    std::map<Handle, std::weak_ptr<ClockState>> clocks_;
    std::int64_t realtime_offset_{0};
};

}  // namespace dmw::impl
#endif  // DMW_IMPL__REALTIME_MONITOR_HPP_
