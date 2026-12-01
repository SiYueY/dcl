#ifndef DMW_IMPL__LOGICAL_WAIT_OBSERVER_HPP_
#define DMW_IMPL__LOGICAL_WAIT_OBSERVER_HPP_

#include "dmw/result.hpp"

namespace dmw::impl {

// Internal wake-only observer. It may neither call application code nor
// acquire the notifying registry's mutex.
class LogicalWaitObserver {
public:
    virtual ~LogicalWaitObserver() = default;
    virtual void wake() noexcept = 0;
};

// A waitable captures this strong target under its local lock, then invokes
// it after unlocking. Public operations may report a synchronous wake error;
// callbacks/destructors use the nonallocating wake() path instead.
class WaitSetNotification : public LogicalWaitObserver {
public:
    virtual Result<void> notify() = 0;
};

}  // namespace dmw::impl

#endif  // DMW_IMPL__LOGICAL_WAIT_OBSERVER_HPP_
