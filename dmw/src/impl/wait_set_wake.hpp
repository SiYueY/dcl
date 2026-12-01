#ifndef DMW_IMPL_WAIT_SET_WAKE_HPP_
#define DMW_IMPL_WAIT_SET_WAKE_HPP_

#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <new>

#include <fastdds/dds/core/condition/GuardCondition.hpp>
#include <fastdds/dds/core/condition/WaitSet.hpp>

#include "dmw/error.hpp"
#include "dmw/result.hpp"
#include "impl/logical_wait_observer.hpp"

namespace dmw::impl {

inline std::atomic<std::uint64_t> next_wait_set_id{1};

inline std::uint64_t allocate_wait_set_id() noexcept {
    auto value = next_wait_set_id.load(std::memory_order_relaxed);
    while (value != 0) {
        const auto next = value == std::numeric_limits<std::uint64_t>::max() ? 0 : value + 1;
        if (next_wait_set_id.compare_exchange_weak(value, next, std::memory_order_relaxed))
            return value;
    }
    return 0;
}

// Generation and native control state share this short synchronization domain.
// Internal/noexcept callers use wake(), which never allocates an Error.
struct WaitSetWake final : WaitSetNotification {
    void wake() noexcept override { (void)trigger(); }

    Result<void> notify() override {
        switch (trigger()) {
            case TriggerResult::Success:
                return Result<void>::success();
            case TriggerResult::Stopped:
                return Result<void>::failure(
                    Error(ErrorCode::ParentDestroyed, "WaitSet is closing"));
            case TriggerResult::Exhausted:
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "WaitSet wake generation exhausted"));
            case TriggerResult::AllocationFailure:
                throw std::bad_alloc();
            case TriggerResult::NativeFailure:
                return Result<void>::failure(
                    Error(ErrorCode::DDSError, "Fast DDS control condition trigger failed"));
        }
        return Result<void>::failure(
            Error(ErrorCode::ProtocolFault, "Invalid WaitSet wake status"));
    }

    bool clear_if_unchanged(std::uint64_t observed_generation) noexcept {
        std::lock_guard lock(mutex);
        if (stopped_ || exhausted.load(std::memory_order_relaxed) ||
            generation.load(std::memory_order_relaxed) != observed_generation)
            return false;
        try {
            if (control_condition->set_trigger_value(false) ==
                eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK)
                return true;
        } catch (const std::bad_alloc&) {
            allocation_failed.store(true, std::memory_order_release);
        } catch (...) {
        }
        broken.store(true, std::memory_order_release);
        return false;
    }

    // The native wait owner has returned before replacing/detaching its guard.
    bool replace(eprosima::fastdds::dds::WaitSet& wait_set) {
        std::lock_guard lock(mutex);
        if (stopped_ || exhausted.load(std::memory_order_relaxed) || pending_condition_)
            return false;
        // Allocate before detaching so bad_alloc leaves the old attachment intact.
        auto replacement = std::make_shared<eprosima::fastdds::dds::GuardCondition>();
        pending_condition_ = std::move(replacement);
        try {
            if (wait_set.detach_condition(*control_condition) !=
                eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                repair_failed.store(true, std::memory_order_release);
                return false;
            }
            if (wait_set.attach_condition(*pending_condition_) !=
                eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                repair_failed.store(true, std::memory_order_release);
                return false;
            }
            control_condition = std::move(pending_condition_);
            broken.store(false, std::memory_order_release);
            return true;
        } catch (const std::bad_alloc&) {
            repair_failed.store(true, std::memory_order_release);
            throw;
        } catch (...) {
            repair_failed.store(true, std::memory_order_release);
            return false;
        }
    }

    void stop() noexcept {
        std::lock_guard lock(mutex);
        stopped_ = true;
    }

    bool detach(eprosima::fastdds::dds::WaitSet& wait_set) noexcept {
        std::lock_guard lock(mutex);
        try {
            return wait_set.detach_condition(*control_condition) ==
                   eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
        } catch (...) {
            return false;
        }
    }

    std::mutex mutex;
    std::atomic<std::uint64_t> generation{0};
    std::atomic<bool> exhausted{false};
    std::atomic<bool> broken{false};
    std::atomic<bool> allocation_failed{false};
    std::atomic<bool> repair_failed{false};
    std::shared_ptr<eprosima::fastdds::dds::GuardCondition> control_condition{
        std::make_shared<eprosima::fastdds::dds::GuardCondition>()};

private:
    enum class TriggerResult { Success, Stopped, Exhausted, NativeFailure, AllocationFailure };

    TriggerResult trigger() noexcept {
        std::lock_guard lock(mutex);
        if (stopped_) return TriggerResult::Stopped;
        const auto previous = generation.load(std::memory_order_relaxed);
        if (previous == std::numeric_limits<std::uint64_t>::max())
            exhausted.store(true, std::memory_order_release);
        else
            generation.store(previous + 1, std::memory_order_release);
        try {
            // Even exhaustion must wake an already blocked owner so it can
            // report the terminal counter fault instead of waiting forever.
            if (control_condition->set_trigger_value(true) !=
                eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                broken.store(true, std::memory_order_release);
                return TriggerResult::NativeFailure;
            }
        } catch (const std::bad_alloc&) {
            allocation_failed.store(true, std::memory_order_release);
            broken.store(true, std::memory_order_release);
            return TriggerResult::AllocationFailure;
        } catch (...) {
            broken.store(true, std::memory_order_release);
            return TriggerResult::NativeFailure;
        }
        return exhausted.load(std::memory_order_relaxed) ? TriggerResult::Exhausted
                                                         : TriggerResult::Success;
    }

    bool stopped_{false};
    // A native attach error/exception is not proof that the candidate guard
    // was never retained. Keep it through native WaitSet destruction.
    std::shared_ptr<eprosima::fastdds::dds::GuardCondition> pending_condition_;
};

}  // namespace dmw::impl

#endif  // DMW_IMPL_WAIT_SET_WAKE_HPP_
