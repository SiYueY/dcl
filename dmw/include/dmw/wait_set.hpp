#ifndef DMW_WAIT_SET_HPP_
#define DMW_WAIT_SET_HPP_

#include <memory>
#include <utility>

#include "dmw/result.hpp"
#include "dmw/visibility_control.hpp"
#include "dmw/wait_result.hpp"
#include "dmw/wait_timeout.hpp"
#include "dmw/waitable_registration.hpp"

namespace dmw {

class ActionClient;
class ActionServer;
class Client;
class Context;
class Event;
class GenericSubscriber;
class GraphEvent;
class GuardCondition;
class Server;
class Subscriber;
class TimeJumpEvent;
class Timer;

/// Reserved extension point for WaitSet creation.
struct WaitSetOptions {};

/// Non-owning set of registered waitables.
class DMW_PUBLIC WaitSet {
public:
    /// The caller must ensure no wait() call is active during destruction.
    ~WaitSet() noexcept;

    WaitSet(const WaitSet&) = delete;
    WaitSet& operator=(const WaitSet&) = delete;
    WaitSet(WaitSet&&) = delete;
    WaitSet& operator=(WaitSet&&) = delete;

    /// Register a non-owned waitable; it may belong to at most one WaitSet.
    Result<WaitableRegistration> add(Subscriber& subscriber);
    /// GenericSubscriber reports WaitableKind::Subscriber and kWaitableReadyBit.
    Result<WaitableRegistration> add(GenericSubscriber& subscriber);
    Result<WaitableRegistration> add(Client& client);
    Result<WaitableRegistration> add(Server& server);
    Result<WaitableRegistration> add(Timer& timer);
    /// One aggregate token covering every constituent channel of the Action.
    Result<WaitableRegistration> add(ActionClient& action_client);
    Result<WaitableRegistration> add(ActionServer& action_server);
    Result<WaitableRegistration> add(Event& event);
    Result<WaitableRegistration> add(GraphEvent& graph_event);
    Result<WaitableRegistration> add(GuardCondition& guard_condition);
    Result<WaitableRegistration> add(TimeJumpEvent& time_jump_event);

    /// Remove a registration created by this WaitSet.
    Result<void> remove(WaitableRegistration registration);

    /// Select ActionServer sub-channels. Suppressed readers are detached from
    /// the native wait; masks do not consume their unread samples.
    Result<void> set_interest(WaitableRegistration registration, std::uint32_t detail_mask);

    /// Wait for a non-empty readiness snapshot or a non-error timeout result.
    Result<WaitResult> wait(WaitTimeout timeout);

private:
    friend class Context;

    class Impl;

    explicit WaitSet(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> impl_;
};

}  // namespace dmw

#endif  // DMW_WAIT_SET_HPP_
