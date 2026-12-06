#include "context.hpp"
#include <cmath>

namespace dclpy {

Deadline deadline_from_timeout(std::optional<double> timeout) {
    if (!timeout) return std::nullopt;
    if (!std::isfinite(*timeout) || *timeout < 0)
        throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidArgument,
                                           "Timeout must be finite and nonnegative"));
    const auto now = std::chrono::steady_clock::now();
    const auto ns = std::ceil(static_cast<long double>(*timeout) * 1000000000.0L);
    const auto available = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::time_point::max() - now).count();
    if (ns > static_cast<long double>(available))
        throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::InvalidArgument,
                                           "Timeout exceeds the steady nanosecond range"));
    return now + std::chrono::nanoseconds(static_cast<std::int64_t>(ns));
}

}  // namespace dclpy
