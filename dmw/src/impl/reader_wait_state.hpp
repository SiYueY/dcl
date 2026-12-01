#ifndef DMW_IMPL__READER_WAIT_STATE_HPP_
#define DMW_IMPL__READER_WAIT_STATE_HPP_

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

#include <fastdds/dds/subscriber/DataReader.hpp>

#include "impl/context.hpp"
#include "impl/lock_rank.hpp"
#include "impl/logical_wait_observer.hpp"

namespace dmw {

namespace impl {

/// Keeps a DataReader usable while a non-owning WaitSet registration exists.
struct Registration;
class WaitSetState;
class ReaderWaitStateTestAccess;

class ReaderWaitState {
public:
    using DetachCallback = std::shared_ptr<const std::function<bool()>>;
    using TopologyCallback = std::shared_ptr<const std::function<void(bool)>>;

    enum class Lifecycle { Open, DeleteDeferredByWaitSet, Closed };
    ReaderWaitState(std::shared_ptr<Context> context, eprosima::fastdds::dds::DataReader* value)
    : context_(std::move(context)), reader(value) {}

    const std::shared_ptr<Context>& context() const noexcept { return context_; }

    bool is_ready() noexcept {
        std::lock_guard<std::mutex> lock(reader_mutex);
        return blocking_enabled.load(std::memory_order_acquire) &&
               !closing.load(std::memory_order_acquire) && reader != nullptr &&
               reader->get_unread_count() != 0U;
    }

    /// Close the logical reader and detach it from its WaitSet before the
    /// owning endpoint deletes the DDS DataReader.  A false result records
    /// DeleteDeferredByWaitSet and deliberately retains the reader pointer:
    /// the final successful WaitSet detach will retry its DDS deletion.
    bool close() noexcept {
        DetachCallback callback;
        {
            std::unique_lock callback_lock(callback_mutex);
            closing.store(true, std::memory_order_release);
            callback_cv.wait(callback_lock, [this] { return !claim_in_progress; });
            callback = detach_callback;
        }
        const bool detached = !callback || (*callback)();
        if (detached) {
            std::lock_guard<std::mutex> lock(reader_mutex);
            reader = nullptr;
            lifecycle.store(Lifecycle::Closed, std::memory_order_release);
        } else {
            lifecycle.store(Lifecycle::DeleteDeferredByWaitSet, std::memory_order_release);
        }
        notify_wait_set();
        return detached;
    }

    /// Called by the WaitSet after it has conclusively detached the native
    /// StatusCondition and cleared this reader's registration identity.
    /// Failure remains a conservative Context-teardown retention; no raw DDS
    /// pointer is released until Fast DDS confirms deletion.
    void complete_deferred_delete() noexcept {
        if (context_->has_native_fault() ||
            lifecycle.load(std::memory_order_acquire) != Lifecycle::DeleteDeferredByWaitSet ||
            wait_set_id.load(std::memory_order_acquire) != 0) {
            return;
        }
        std::lock_guard<std::mutex> lock(reader_mutex);
        if (reader == nullptr) {
            lifecycle.store(Lifecycle::Closed, std::memory_order_release);
            return;
        }
        try {
            if (context_->subscriber()->delete_datareader(reader) ==
                eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
                reader = nullptr;
                lifecycle.store(Lifecycle::Closed, std::memory_order_release);
            }
        } catch (...) {
            // Retain the reader under its Context container.  The process
            // runtime/participant barrier remains the final safe owner.
        }
    }

    /// A failed native WaitSet detach is not safe to tear down piecemeal:
    /// Fast DDS may still retain the StatusCondition.  Keep the WaitSet context
    /// (and therefore this reader/context) alive as a deliberate
    /// process-lifetime cycle until a later successful detach can break it.
    void quarantine_wait_set(std::shared_ptr<void> context) noexcept {
        std::lock_guard lock(callback_mutex);
        quarantined_wait_set = std::move(context);
    }

    void notify_wait_set() noexcept {
        std::shared_ptr<WaitSetNotification> target;
        {
            std::lock_guard lock(callback_mutex);
            target = wake_target;
        }
        if (target) target->wake();
    }

    bool detach_wait_set() noexcept {
        DetachCallback callback;
        {
            std::lock_guard lock(callback_mutex);
            callback = detach_callback;
        }
        return !callback || (*callback)();
    }

    /// Server capacity changes must remove an unread request reader from the
    /// native WaitSet.  The logical flag is published first, so a concurrent
    /// waiter cannot report it ready while the native detach is in flight.
    void set_blocking_enabled(bool enabled) noexcept {
        if (blocking_enabled.exchange(enabled, std::memory_order_acq_rel) == enabled) return;
        TopologyCallback callback;
        {
            std::lock_guard lock(callback_mutex);
            callback = topology_callback;
        }
        if (callback) (*callback)(enabled);
        notify_wait_set();
    }

private:
    friend struct Registration;
    friend class WaitSetState;
    friend class ReaderWaitStateTestAccess;

    std::shared_ptr<Context> context_;
    std::atomic<bool> closing{false};
    std::atomic<std::uint64_t> wait_set_id{0};
    std::atomic<std::uint64_t> registration_id{0};
    std::atomic<bool> blocking_enabled{true};
    std::atomic<Lifecycle> lifecycle{Lifecycle::Open};
    std::mutex reader_mutex;
    eprosima::fastdds::dds::DataReader* reader;
    RankedMutex<LockRank::WaitableLocal> callback_mutex;
    std::condition_variable_any callback_cv;
    bool claim_in_progress{false};
    std::shared_ptr<WaitSetNotification> wake_target;
    DetachCallback detach_callback;
    TopologyCallback topology_callback;
    std::shared_ptr<void> quarantined_wait_set;
};

}  // namespace impl
}  // namespace dmw

#endif  // DMW_IMPL__READER_WAIT_STATE_HPP_
