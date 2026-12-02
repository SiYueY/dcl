#ifndef DMW_IMPL__OBSERVABILITY_ACCESS_HPP_
#define DMW_IMPL__OBSERVABILITY_ACCESS_HPP_

#include <cstdint>

#include "dmw/observability.hpp"

namespace dmw::detail {

class MetricValueAccess {
public:
    static MetricValue make_float64(double value, MetricUnit unit) noexcept {
        MetricValue result;
        result.kind_ = MetricValueKind::Float64;
        result.unit_ = unit;
        result.float64_ = value;
        result.uint64_ = 0;
        result.valid_ = true;
        return result;
    }

    static MetricValue make_uint64(std::uint64_t value, MetricUnit unit) noexcept {
        MetricValue result;
        result.kind_ = MetricValueKind::UInt64;
        result.unit_ = unit;
        result.float64_ = 0.0;
        result.uint64_ = value;
        result.valid_ = true;
        return result;
    }
};

}  // namespace dmw::detail

#endif  // DMW_IMPL__OBSERVABILITY_ACCESS_HPP_
