#pragma once

namespace dds {

inline thread_local int callback_depth = 0;

class CallbackScope {
public:
    CallbackScope() { ++callback_depth; }
    ~CallbackScope() { --callback_depth; }
    CallbackScope(const CallbackScope&) = delete;
    CallbackScope& operator=(const CallbackScope&) = delete;
};

inline bool in_callback() noexcept { return callback_depth > 0; }

}  // namespace dds
