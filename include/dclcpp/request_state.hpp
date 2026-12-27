#pragma once

namespace dclcpp {

enum class RequestState { Pending, Succeeded, TimedOut, Cancelled, Stopped, Failed };

}  // namespace dclcpp
