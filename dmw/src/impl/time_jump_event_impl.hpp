#ifndef DMW_IMPL__TIME_JUMP_EVENT_IMPL_HPP_
#define DMW_IMPL__TIME_JUMP_EVENT_IMPL_HPP_

#include <cstdint>
#include <memory>
#include <mutex>

#include "dmw/time_jump_event.hpp"
#include "impl/clock_impl.hpp"
#include "impl/guard_condition_impl.hpp"

namespace dmw {

class TimeJumpEvent::Impl {
public:
    Impl(
        std::shared_ptr<impl::ClockState> clock, std::shared_ptr<GuardConditionState> wait_state,
        std::uint64_t registration_id, std::uint64_t initial_revision) noexcept
    : clock_(std::move(clock)),
      wait_state_(std::move(wait_state)),
      registration_id_(registration_id),
      cursor_revision_(initial_revision) {}

    ~Impl() noexcept {
        if (clock_ && registration_id_ != 0) {
            clock_->unregister_jump_event(registration_id_);
        }
        if (wait_state_) {
            wait_state_->close();
        }
    }

    Result<bool> take(TimeJumpInfo& info);

    const std::shared_ptr<GuardConditionState>& wait_state() const noexcept { return wait_state_; }

private:
    std::shared_ptr<impl::ClockState> clock_;
    std::shared_ptr<GuardConditionState> wait_state_;
    std::uint64_t registration_id_{0};
    std::uint64_t cursor_revision_{0};
    std::mutex take_mutex_;
};

}  // namespace dmw

#endif  // DMW_IMPL__TIME_JUMP_EVENT_IMPL_HPP_
