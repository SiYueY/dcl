#include "dmw/time_jump_event.hpp"

#include <utility>

#include "dmw/error.hpp"
#include "impl/time_jump_event_impl.hpp"

namespace dmw {

Result<bool> TimeJumpEvent::Impl::take(TimeJumpInfo& info) {
    std::lock_guard lock(take_mutex_);
    const auto operation = clock_->context()->try_acquire_operation();
    if (!operation) {
        return Result<bool>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    if (clock_->node_closed()) {
        return Result<bool>::failure(
            Error(ErrorCode::ParentDestroyed, "TimeJumpEvent parent Node is destroyed"));
    }
    if (clock_->jump_exhausted()) {
        return Result<bool>::failure(Error(
            ErrorCode::ResourceExhausted, "TimeJumpEvent revision or registration ID exhausted"));
    }
    const auto current = clock_->snapshot_jump();
    if (current.revision == cursor_revision_) {
        return Result<bool>::success(false);
    }
    const auto delta = current.revision - cursor_revision_;
    info = TimeJumpInfo{
        current.kind, current.previous, current.current, current.revision, delta - 1};
    cursor_revision_ = current.revision;
    clock_->clear_jump_pending_if_current(current.revision, *wait_state_);
    return Result<bool>::success(true);
}

TimeJumpEvent::TimeJumpEvent(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

TimeJumpEvent::~TimeJumpEvent() noexcept = default;

Result<bool> TimeJumpEvent::take(TimeJumpInfo& info) { return impl_->take(info); }

}  // namespace dmw
