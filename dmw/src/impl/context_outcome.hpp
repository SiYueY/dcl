#ifndef DMW_IMPL__CONTEXT_OUTCOME_HPP_
#define DMW_IMPL__CONTEXT_OUTCOME_HPP_

#include <atomic>
#include <mutex>
#include <utility>

#include "dmw/context.hpp"

namespace dmw::impl {

/// One outcome authority, allocated before native root admission and retained
/// independently of native teardown. Recording a fault never allocates.
class ContextOutcome {
public:
    bool has_fault() const noexcept { return faulted_.load(std::memory_order_acquire); }

    bool is_terminal() const noexcept {
        std::lock_guard lock(mutex_);
        return state_ == ShutdownState::Shutdown || state_ == ShutdownState::Destroyed ||
               state_ == ShutdownState::FaultRetained;
    }

    void record_fault(bool pending_work = false) noexcept {
        std::lock_guard lock(mutex_);
        if (pending_work) logical_done_ = false;
        if (!first_error_) first_error_.emplace(std::move(reserved_error_));
        state_ = logical_done_ && retained_ != 0 ? ShutdownState::FaultRetained
                                                 : ShutdownState::ShuttingDown;
        faulted_.store(true, std::memory_order_release);
    }

    void begin_shutdown() noexcept {
        std::lock_guard lock(mutex_);
        if (state_ == ShutdownState::Active) state_ = ShutdownState::ShuttingDown;
    }

    void complete_shutdown() noexcept {
        std::lock_guard lock(mutex_);
        logical_done_ = true;
        state_ = first_error_
                     ? (retained_ != 0 ? ShutdownState::FaultRetained : ShutdownState::ShuttingDown)
                     : ShutdownState::Shutdown;
    }

    void retained() noexcept {
        std::lock_guard lock(mutex_);
        retained_ = 1;
        if (logical_done_) state_ = ShutdownState::FaultRetained;
    }

    void destroyed() noexcept {
        std::lock_guard lock(mutex_);
        if (!first_error_) state_ = ShutdownState::Destroyed;
    }

    ShutdownInfo snapshot() const {
        std::lock_guard lock(mutex_);
        return {state_, first_error_, retained_};
    }

    Result<void> result() const {
        std::lock_guard lock(mutex_);
        if (first_error_) return Result<void>::failure(*first_error_);
        return Result<void>::success();
    }

private:
    mutable std::mutex mutex_;
    std::atomic<bool> faulted_{false};
    Error reserved_error_{ErrorCode::DDSError, "Native resource release could not be confirmed"};
    std::optional<Error> first_error_;
    ShutdownState state_{ShutdownState::Active};
    bool logical_done_{false};
    std::size_t retained_{0};
};

}  // namespace dmw::impl

#endif  // DMW_IMPL__CONTEXT_OUTCOME_HPP_
