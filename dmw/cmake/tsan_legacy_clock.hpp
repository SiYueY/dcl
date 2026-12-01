#ifndef DMW_TSAN_LEGACY_CLOCK_HPP_
#define DMW_TSAN_LEGACY_CLOCK_HPP_

// Explicit legacy-TSan test profile only; never included in release builds.
// GCC 11's runtime does not intercept pthread_mutex_clocklock or
// pthread_cond_clockwait. Select the interceptable libstdc++ fallback, following
// the approach discussed/applied upstream:
// https://gcc.gnu.org/pipermail/libstdc++/2023-May/055938.html
// https://gcc.gnu.org/pipermail/gcc-cvs/2023-May/382895.html
// This can change the clock used for timed waits. It does not qualify behavior
// across actual system-clock adjustments; run that qualification without it.
#if __has_include(<bits/c++config.h>)
#include <bits/c++config.h>
#undef _GLIBCXX_USE_PTHREAD_MUTEX_CLOCKLOCK
#undef _GLIBCXX_USE_PTHREAD_COND_CLOCKWAIT
#endif

#endif  // DMW_TSAN_LEGACY_CLOCK_HPP_
