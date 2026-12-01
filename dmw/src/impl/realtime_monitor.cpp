#include "impl/realtime_monitor.hpp"

#include <cerrno>
#include <chrono>
#include <limits>
#include <system_error>

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include "dmw/error.hpp"
#include "impl/clock_impl.hpp"

namespace dmw::impl {
namespace {
std::int64_t realtime_offset() noexcept {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count() -
           duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}
}  // namespace

Result<std::shared_ptr<RealtimeMonitor>> RealtimeMonitor::create() {
    auto monitor = std::shared_ptr<RealtimeMonitor>(new RealtimeMonitor);
    monitor->timer_fd_ = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    monitor->stop_fd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (monitor->timer_fd_ < 0 || monitor->stop_fd_ < 0 || monitor->arm() < 0)
        return Result<std::shared_ptr<RealtimeMonitor>>::failure(
            Error(ErrorCode::ResourceExhausted, "Cannot establish realtime clock wake adapter"));
    monitor->realtime_offset_ = realtime_offset();
    try {
        monitor->worker_ = std::thread([owner = monitor.get()] { owner->run(); });
    } catch (const std::system_error&) {
        return Result<std::shared_ptr<RealtimeMonitor>>::failure(
            Error(ErrorCode::ResourceExhausted, "Cannot start realtime clock wake adapter"));
    }
    return Result<std::shared_ptr<RealtimeMonitor>>::success(std::move(monitor));
}

RealtimeMonitor::~RealtimeMonitor() noexcept {
    stop();
    if (timer_fd_ >= 0) ::close(timer_fd_);
    if (stop_fd_ >= 0) ::close(stop_fd_);
}

int RealtimeMonitor::arm() noexcept {
    // This absolute timer is a discontinuity sentinel, not a polling interval.
    // An ordinary expiration merely re-arms it; poll itself has no timeout.
    timespec now{};
    if (clock_gettime(CLOCK_REALTIME, &now) != 0) return -1;
    constexpr time_t kYearSeconds = 365 * 24 * 60 * 60;
    itimerspec deadline{};
    deadline.it_value = now;
    if (now.tv_sec > std::numeric_limits<time_t>::max() - kYearSeconds) return -1;
    deadline.it_value.tv_sec += kYearSeconds;
    if (timerfd_settime(
            timer_fd_, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &deadline, nullptr) == 0)
        return 0;
    // Linux still arms the new timer when reporting ECANCELED for a clock
    // change since the previous arm. Do not lose this second discontinuity.
    return errno == ECANCELED ? 1 : -1;
}

Result<RealtimeMonitor::Handle> RealtimeMonitor::register_clock(
    const std::shared_ptr<ClockState>& clock) {
    std::lock_guard lock(registry_mutex_);
    if (stopping_.load(std::memory_order_acquire) || !healthy())
        return Result<Handle>::failure(
            Error(ErrorCode::InvalidState, "Realtime clock wake adapter is unavailable"));
    if (next_handle_ == 0)
        return Result<Handle>::failure(
            Error(ErrorCode::ResourceExhausted, "Realtime clock registration IDs exhausted"));
    const auto handle = next_handle_;
    clocks_.emplace(handle, clock);
    next_handle_ = handle == std::numeric_limits<Handle>::max() ? 0 : handle + 1;
    return Result<Handle>::success(handle);
}

void RealtimeMonitor::unregister_clock(Handle handle) noexcept {
    std::lock_guard lock(registry_mutex_);
    clocks_.erase(handle);
}

void RealtimeMonitor::notify(bool backward, bool failed) noexcept {
    Handle cursor = 0;
    Handle last = 0;
    {
        std::lock_guard lock(registry_mutex_);
        if (!clocks_.empty()) last = clocks_.rbegin()->first;
    }
    while (cursor < last && !stopping_.load(std::memory_order_acquire)) {
        std::shared_ptr<ClockState> clock;
        {
            std::lock_guard lock(registry_mutex_);
            const auto next = clocks_.upper_bound(cursor);
            if (next == clocks_.end() || next->first > last) break;
            cursor = next->first;
            clock = next->second.lock();
        }
        // No registry lock, allocation or application callback on this path.
        // Releasing the strong clock outside the lock also permits unregister
        // from its destructor when a facade closes concurrently.
        if (clock) clock->on_realtime_change(backward, failed);
    }
}

void RealtimeMonitor::run() noexcept {
    pollfd descriptors[2]{{timer_fd_, POLLIN, 0}, {stop_fd_, POLLIN, 0}};
    while (!stopping_.load(std::memory_order_acquire)) {
        const int result = poll(descriptors, 2, -1);
        if (result < 0 && errno == EINTR) continue;
        if (result < 0 || (descriptors[0].revents & (POLLERR | POLLHUP | POLLNVAL))) break;
        if (descriptors[1].revents) return;
        if (!(descriptors[0].revents & POLLIN)) continue;
        std::uint64_t expirations = 0;
        const auto count = read(timer_fd_, &expirations, sizeof(expirations));
        if (count < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        const bool changed = count < 0 && errno == ECANCELED;
        if (!changed && count != sizeof(expirations)) break;
        if (changed) {
            const auto offset = realtime_offset();
            const bool backward = offset < realtime_offset_;
            realtime_offset_ = offset;
            notify(backward, false);
        }
        int armed;
        do {
            armed = arm();
            if (armed == 1) {
                const auto offset = realtime_offset();
                const bool backward = offset < realtime_offset_;
                realtime_offset_ = offset;
                notify(backward, false);
            }
        } while (armed == 1 && !stopping_.load(std::memory_order_acquire));
        if (armed < 0) break;
    }
    if (!stopping_.load(std::memory_order_acquire)) {
        failed_.store(true, std::memory_order_release);
        notify(false, true);
    }
}

void RealtimeMonitor::stop() noexcept {
    std::lock_guard lock(stop_mutex_);
    if (!worker_.joinable()) return;
    stopping_.store(true, std::memory_order_release);
    const std::uint64_t one = 1;
    while (write(stop_fd_, &one, sizeof(one)) < 0 && errno == EINTR) {
    }
    worker_.join();
    ::close(timer_fd_);
    ::close(stop_fd_);
    timer_fd_ = -1;
    stop_fd_ = -1;
}

}  // namespace dmw::impl
