#pragma once

#include <dclcpp/visibility.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

namespace dclcpp {

enum class ErrorCode : std::uint32_t {
    // Fast DDS compatible base range
    Ok = 0,
    Error = 1,
    Unsupported = 2,
    BadParameter = 3,
    PreconditionNotMet = 4,
    OutOfResources = 5,
    NotEnabled = 6,
    ImmutablePolicy = 7,
    InconsistentPolicy = 8,
    AlreadyDeleted = 9,
    Timeout = 10,
    NoData = 11,
    IllegalOperation = 12,
    NotAllowedBySecurity = 13,

    // DCL extensions for semantics without a Fast DDS equivalent
    Cancelled = 0x10000,
    CleanupFailed = 0x10001
};

class DCLCPP_PUBLIC Error : public std::runtime_error {
public:
    Error(ErrorCode code, std::string message)
    : std::runtime_error(std::move(message)), code_(code) {}
    ErrorCode code() const noexcept { return code_; }

private:
    ErrorCode code_;
};

}  // namespace dclcpp
