// Test-only syscall failures. Never installed or linked into DMW.
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <dlfcn.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>

namespace {
std::atomic<unsigned> fault{0};
template <typename Function>
Function original(const char* name) {
    const auto address = dlsym(RTLD_NEXT, name);
    if (!address) std::abort();
    return reinterpret_cast<Function>(address);
}
}  // namespace

extern "C" void dmw_test_realtime_fault(unsigned mode) noexcept { fault.store(mode); }

extern "C" int timerfd_create(int clock, int flags) noexcept {
    if (fault.load() == 1) {
        errno = EMFILE;
        return -1;
    }
    using Function = int (*)(int, int);
    static const auto real = original<Function>("timerfd_create");
    return real(clock, flags);
}
extern "C" int eventfd(unsigned initial, int flags) noexcept {
    if (fault.load() == 2) {
        errno = EMFILE;
        return -1;
    }
    using Function = int (*)(unsigned, int);
    static const auto real = original<Function>("eventfd");
    return real(initial, flags);
}
extern "C" int timerfd_settime(
    int fd, int flags, const itimerspec* value, itimerspec* previous) noexcept {
    if (fault.load() == 3) {
        errno = EIO;
        return -1;
    }
    using Function = int (*)(int, int, const itimerspec*, itimerspec*);
    static const auto real = original<Function>("timerfd_settime");
    return real(fd, flags, value, previous);
}
