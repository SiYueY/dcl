#include "internal.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <rcl_interfaces/msg/floating_point_range.hpp>
#include <rcl_interfaces/msg/integer_range.hpp>
#include <rcl_interfaces/msg/parameter.hpp>
#include <rcl_interfaces/msg/parameter_descriptor.hpp>
#include <rcl_interfaces/msg/parameter_event.hpp>
#include <rcl_interfaces/msg/parameter_type.hpp>
#include <rcl_interfaces/msg/parameter_value.hpp>
#include <rcl_interfaces/msg/set_parameters_result.hpp>

namespace dclcpp {

struct EventFactoryTag {};

template <>
class Publisher<EventFactoryTag> {
public:
    static std::shared_ptr<Event> create_event(std::shared_ptr<EntityBacking> backing) {
        auto e = std::shared_ptr<Event>(new Event());
        EntityAccess::set(*e, std::move(backing));
        return e;
    }
};

namespace {

std::atomic<std::uint64_t> g_next_binding_id{1};

struct TimerPayload {
    std::shared_ptr<NodeBacking> node;
    std::shared_ptr<Clock> clock;
    std::unique_ptr<dmw::Timer> dmw_timer;
    std::uint64_t binding_id{0};
};

struct EventPayload {
    std::shared_ptr<NodeBacking> node;
    std::unique_ptr<dmw::Event> dmw_event;
    std::uint64_t binding_id{0};
};

struct GraphEventPayload {
    std::shared_ptr<NodeBacking> node;
    std::unique_ptr<dmw::GraphEvent> dmw_event;
    std::uint64_t binding_id{0};
};

struct TimeJumpEventPayload {
    std::shared_ptr<NodeBacking> node;
    std::unique_ptr<dmw::TimeJumpEvent> dmw_event;
    std::uint64_t binding_id{0};
};

struct GuardConditionPayload {
    std::shared_ptr<NodeBacking> node;
    std::unique_ptr<dmw::GuardCondition> dmw_guard;
    std::uint64_t binding_id{0};
};

struct PublisherPayload {
    std::shared_ptr<NodeBacking> node;
    std::weak_ptr<EntityBacking> entity_backing;
    std::unique_ptr<dmw::Publisher> dmw_pub;
    std::string topic_name;
    std::optional<dmw::MessageType> msg_type;

    mutable std::mutex native_mutex;
    bool closing{false};
    bool close_deferred{false};
    std::size_t active_native_ops{0};
};

struct SubscriptionPayload {
    std::shared_ptr<NodeBacking> node;
    std::weak_ptr<EntityBacking> entity_backing;
    std::unique_ptr<dmw::Subscriber> dmw_sub;
    std::string topic_name;
    std::optional<dmw::MessageType> msg_type;
    std::uint64_t binding_id{0};

    mutable std::mutex native_mutex;
    bool closing{false};
    bool close_deferred{false};
    std::size_t active_native_ops{0};
};

struct ClientPayload {
    static constexpr std::size_t kMaxEarlyResponses = 4096;
    static constexpr std::size_t kMaxTombstones = 4096;
    static constexpr auto kTombstoneTtl = std::chrono::seconds(60);

    struct PendingCall {
        std::uint64_t op_id{0};
        std::shared_ptr<api_private::FutureStateBase> future;
        api_private::RawResponseCommitFn commit_fn;
        AdmissionLedger::Lease lease;
        api_private::ExecutorOpRegistration op_reg;
        bool has_request_id{false};
        dmw::RequestId request_id{};
    };

    struct EarlyResponse {
        dmw::RequestId request_id{};
        std::shared_ptr<const void> response;
        std::uint64_t max_candidate_epoch{0};
        AdmissionLedger::Lease lease;
    };

    struct TombstoneEntry {
        dmw::RequestId request_id{};
        std::chrono::steady_clock::time_point expires_at{};
        AdmissionLedger::Lease lease;
    };

    std::shared_ptr<NodeBacking> node;
    std::weak_ptr<EntityBacking> entity_backing;
    std::unique_ptr<dmw::Client> dmw_client;
    api_private::RawResponseReaderFn reader_fn;
    std::uint64_t binding_id{0};

    mutable std::mutex native_mutex;
    bool closing{false};
    bool close_deferred{false};
    std::size_t active_native_ops{0};

    std::mutex mutex;
    bool closed_state{false};
    std::optional<Error> close_error;
    std::uint64_t next_op_id{1};
    std::uint64_t next_send_epoch{1};
    std::set<std::uint64_t> active_send_epochs;
    std::map<std::uint64_t, PendingCall> pending_by_op;
    std::unordered_map<dmw::RequestId, std::uint64_t, dmw::RequestIdHash> op_by_request_id;
    std::vector<EarlyResponse> early_responses;
    std::deque<TombstoneEntry> tombstones;
    std::unordered_map<dmw::RequestId, std::chrono::steady_clock::time_point, dmw::RequestIdHash>
        tombstone_index;

    void prune_tombstones_locked(std::chrono::steady_clock::time_point now) {
        while (!tombstones.empty() && tombstones.front().expires_at <= now) {
            const auto rid = tombstones.front().request_id;
            auto it = tombstone_index.find(rid);
            if (it != tombstone_index.end() && it->second <= now) {
                tombstone_index.erase(it);
            }
            tombstones.pop_front();
        }
    }

    bool is_tombstoned_locked(
        const dmw::RequestId& rid, std::chrono::steady_clock::time_point now) {
        prune_tombstones_locked(now);
        auto it = tombstone_index.find(rid);
        return it != tombstone_index.end() && it->second > now;
    }

    void record_tombstone_locked(const dmw::RequestId& rid) {
        const auto now = std::chrono::steady_clock::now();
        prune_tombstones_locked(now);
        const auto expires_at = now + kTombstoneTtl;
        if (tombstone_index.find(rid) != tombstone_index.end()) {
            tombstone_index[rid] = expires_at;
            return;
        }
        while (tombstones.size() >= kMaxTombstones) {
            tombstone_index.erase(tombstones.front().request_id);
            tombstones.pop_front();
        }
        AdmissionLedger::Lease meta_lease;
        if (node && node->context) {
            auto r = node->context->ledger.reserve(0, sizeof(TombstoneEntry), false);
            if (r) meta_lease = std::move(r.value());
        }
        tombstone_index[rid] = expires_at;
        tombstones.push_back(TombstoneEntry{rid, expires_at, std::move(meta_lease)});
    }

    void prune_early_responses_locked() {
        if (active_send_epochs.empty()) {
            early_responses.clear();
            return;
        }
        const std::uint64_t min_active = *active_send_epochs.begin();
        early_responses.erase(
            std::remove_if(early_responses.begin(), early_responses.end(),
                           [min_active](const EarlyResponse& er) {
                               return er.max_candidate_epoch < min_active;
                           }),
            early_responses.end());
    }
};

struct ServicePayload {
    std::shared_ptr<NodeBacking> node;
    std::weak_ptr<EntityBacking> entity_backing;
    std::unique_ptr<dmw::Server> dmw_server;
    std::uint64_t binding_id{0};

    mutable std::mutex native_mutex;
    bool closing{false};
    bool close_deferred{false};
    std::size_t active_native_ops{0};
};

struct ActionClientPayload {
    std::shared_ptr<NodeBacking> node;
    std::weak_ptr<EntityBacking> entity_backing;
    std::unique_ptr<dmw::ActionClient> dmw_client;
    std::uint64_t binding_id{0};
    std::function<void(Error)> on_close_fail_pending;

    mutable std::mutex native_mutex;
    bool closing{false};
    bool close_deferred{false};
    std::size_t active_native_ops{0};
};

struct ActionServerPayload {
    std::shared_ptr<NodeBacking> node;
    std::weak_ptr<EntityBacking> entity_backing;
    std::unique_ptr<dmw::ActionServer> dmw_server;
    AdmissionLedger::Lease cancel_slot_lease;
    std::uint64_t binding_id{0};
    std::function<void(dmw::ActionServer&)> on_close_cleanup;

    mutable std::mutex native_mutex;
    bool closing{false};
    bool close_deferred{false};
    std::size_t active_native_ops{0};
};

// Static interface registry (S3-04)
struct InterfaceRegistry {
    std::mutex mutex;
    std::map<std::string, InterfaceInfo> entries;
    std::set<std::string> conflicts;
};

InterfaceRegistry& interface_registry() {
    static InterfaceRegistry r;
    return r;
}

template <typename T>
std::shared_ptr<T> payload_of(const Entity& entity) noexcept {
    auto eb = EntityAccess::get(entity);
    if (!eb || eb->is_closed()) return nullptr;
    return std::static_pointer_cast<T>(eb->payload);
}

std::shared_ptr<ExecutorBacking> attached_executor_of(const std::shared_ptr<NodeBacking>& nb) {
    if (!nb) return nullptr;
    std::lock_guard<std::mutex> lock(nb->mutex);
    return nb->attached_executor.lock();
}

}  // namespace

// ---------------- Clock ----------------

Result<dmw::TimePoint> Clock::now() const {
    auto p = payload_of<ClockPayload>(*this);
    if (!p || !p->dmw_clock) {
        return Result<dmw::TimePoint>::failure(Error(ErrorCode::ParentDestroyed, "Clock is closed"));
    }
    return p->dmw_clock->now();
}

Result<bool> Clock::ros_time_override_enabled() const {
    auto p = payload_of<ClockPayload>(*this);
    if (!p || !p->dmw_clock) {
        return Result<bool>::failure(Error(ErrorCode::ParentDestroyed, "Clock is closed"));
    }
    return p->dmw_clock->ros_time_override_enabled();
}

Result<void> Clock::enable_ros_time_override(bool enabled) {
    auto p = payload_of<ClockPayload>(*this);
    if (!p || !p->dmw_clock) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "Clock is closed"));
    }
    return p->dmw_clock->enable_ros_time_override(enabled);
}

Result<void> Clock::set_ros_time(dmw::TimePoint tp) {
    auto p = payload_of<ClockPayload>(*this);
    if (!p || !p->dmw_clock) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "Clock is closed"));
    }
    return p->dmw_clock->set_ros_time(tp);
}

// ---------------- Timer ----------------

Result<std::chrono::nanoseconds> Timer::period() const {
    auto p = payload_of<TimerPayload>(*this);
    if (!p || !p->dmw_timer) {
        return Result<std::chrono::nanoseconds>::failure(
            Error(ErrorCode::ParentDestroyed, "Timer is closed"));
    }
    return p->dmw_timer->period();
}

Result<bool> Timer::is_canceled() const {
    auto p = payload_of<TimerPayload>(*this);
    if (!p || !p->dmw_timer) {
        return Result<bool>::failure(Error(ErrorCode::ParentDestroyed, "Timer is closed"));
    }
    return p->dmw_timer->is_canceled();
}

Result<bool> Timer::is_ready() const {
    auto p = payload_of<TimerPayload>(*this);
    if (!p || !p->dmw_timer) {
        return Result<bool>::failure(Error(ErrorCode::ParentDestroyed, "Timer is closed"));
    }
    return p->dmw_timer->is_ready();
}

Result<std::chrono::nanoseconds> Timer::time_until_next_call() const {
    auto p = payload_of<TimerPayload>(*this);
    if (!p || !p->dmw_timer) {
        return Result<std::chrono::nanoseconds>::failure(
            Error(ErrorCode::ParentDestroyed, "Timer is closed"));
    }
    return p->dmw_timer->time_until_next_call();
}

Result<void> Timer::cancel() {
    auto p = payload_of<TimerPayload>(*this);
    if (!p || !p->dmw_timer) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "Timer is closed"));
    }
    return p->dmw_timer->cancel();
}

Result<void> Timer::reset() {
    auto p = payload_of<TimerPayload>(*this);
    if (!p || !p->dmw_timer) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "Timer is closed"));
    }
    return p->dmw_timer->reset();
}

Result<std::chrono::nanoseconds> Timer::exchange_period(std::chrono::nanoseconds new_period) {
    auto p = payload_of<TimerPayload>(*this);
    if (!p || !p->dmw_timer) {
        return Result<std::chrono::nanoseconds>::failure(
            Error(ErrorCode::ParentDestroyed, "Timer is closed"));
    }
    return p->dmw_timer->exchange_period(new_period);
}

Result<std::shared_ptr<Timer>> Node::create_timer_impl(
    std::chrono::nanoseconds period, TimerCallback callback, std::shared_ptr<Clock> clock) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->context || !nb->context->dmw_context) {
        return Result<std::shared_ptr<Timer>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    if (!clock) clock = nb->default_clock;
    auto clk_payload = payload_of<ClockPayload>(*clock);
    if (!clk_payload || !clk_payload->dmw_clock) {
        return Result<std::shared_ptr<Timer>>::failure(
            Error(ErrorCode::ParentDestroyed, "Clock is closed"));
    }
    dmw::TimerOptions opts;
    opts.period = period;
    auto dmw_timer = nb->context->dmw_context->create_timer(*clk_payload->dmw_clock, opts);
    if (!dmw_timer) {
        return Result<std::shared_ptr<Timer>>::failure(std::move(dmw_timer.error()));
    }

    auto tp = std::make_shared<TimerPayload>();
    tp->node = nb;
    tp->clock = clock;
    tp->dmw_timer = std::move(dmw_timer.value());
    tp->binding_id = g_next_binding_id.fetch_add(1, std::memory_order_relaxed);

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = tp;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = tp->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [tp](dmw::WaitSet& ws) { return ws.add(*tp->dmw_timer); };
    wb->dispatch_fn = [tp, cb = std::move(callback)]() {
        if (!tp->dmw_timer) return;
        dmw::TimerInfo info{};
        auto consumed = tp->dmw_timer->consume(info);
        if (consumed && consumed.value() && cb) {
            cb(info);
        }
    };
    nb->register_waitable(wb);

    eb->on_close = [tp]() {
        if (tp->node) tp->node->unregister_waitable(tp->binding_id);
        if (tp->dmw_timer) (void)tp->dmw_timer->cancel();
        tp->dmw_timer.reset();
        tp->clock.reset();
    };

    auto facade = std::shared_ptr<Timer>(new Timer());
    EntityAccess::set(*facade, std::move(eb));
    return Result<std::shared_ptr<Timer>>::success(std::move(facade));
}

Result<std::shared_ptr<Timer>> Node::create_wall_timer_impl(
    std::chrono::nanoseconds period, TimerCallback callback) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->context || !nb->context->dmw_context) {
        return Result<std::shared_ptr<Timer>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    auto dmw_clk = nb->context->dmw_context->create_clock(dmw::ClockType::Steady);
    if (!dmw_clk) return Result<std::shared_ptr<Timer>>::failure(std::move(dmw_clk.error()));
    auto cp = std::make_shared<ClockPayload>();
    cp->context = nb->context;
    cp->dmw_clock = std::move(dmw_clk.value());
    auto ceb = std::make_shared<EntityBacking>();
    ceb->context = nb->context;
    ceb->payload = cp;
    ceb->on_close = [cp]() { cp->dmw_clock.reset(); };
    nb->context->register_entity(ceb);
    auto wall_clk = ClockAccess::make(std::move(ceb));
    return create_timer_impl(period, std::move(callback), std::move(wall_clk));
}

// ---------------- Events & GuardCondition ----------------

Result<void> GuardCondition::trigger() {
    auto p = payload_of<GuardConditionPayload>(*this);
    if (!p || !p->dmw_guard) {
        return Result<void>::failure(
            Error(ErrorCode::ParentDestroyed, "GuardCondition is closed"));
    }
    return p->dmw_guard->trigger();
}

Result<std::shared_ptr<GuardCondition>> Node::create_guard_condition(std::function<void()> cb) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->context || !nb->context->dmw_context) {
        return Result<std::shared_ptr<GuardCondition>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    auto g = nb->context->dmw_context->create_guard_condition();
    if (!g) return Result<std::shared_ptr<GuardCondition>>::failure(std::move(g.error()));

    auto gp = std::make_shared<GuardConditionPayload>();
    gp->node = nb;
    gp->dmw_guard = std::move(g.value());
    gp->binding_id = g_next_binding_id.fetch_add(1, std::memory_order_relaxed);

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = gp;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = gp->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [gp](dmw::WaitSet& ws) { return ws.add(*gp->dmw_guard); };
    wb->dispatch_fn = [cb = std::move(cb)]() {
        if (cb) cb();
    };
    nb->register_waitable(wb);

    eb->on_close = [gp]() {
        if (gp->node) gp->node->unregister_waitable(gp->binding_id);
        gp->dmw_guard.reset();
    };

    auto facade = std::shared_ptr<GuardCondition>(new GuardCondition());
    EntityAccess::set(*facade, std::move(eb));
    return Result<std::shared_ptr<GuardCondition>>::success(std::move(facade));
}

Result<std::shared_ptr<GraphEvent>> Node::create_graph_event(GraphCallback cb) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->context || !nb->context->dmw_context) {
        return Result<std::shared_ptr<GraphEvent>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    auto ge = nb->context->dmw_context->create_graph_event();
    if (!ge) return Result<std::shared_ptr<GraphEvent>>::failure(std::move(ge.error()));

    auto gep = std::make_shared<GraphEventPayload>();
    gep->node = nb;
    gep->dmw_event = std::move(ge.value());
    gep->binding_id = g_next_binding_id.fetch_add(1, std::memory_order_relaxed);

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = gep;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = gep->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [gep](dmw::WaitSet& ws) { return ws.add(*gep->dmw_event); };
    wb->dispatch_fn = [gep, cb = std::move(cb)]() {
        if (!gep->dmw_event) return;
        dmw::GraphChangeInfo info{};
        auto taken = gep->dmw_event->take(info);
        if (taken && taken.value() && cb) cb(info);
    };
    nb->register_waitable(wb);

    eb->on_close = [gep]() {
        if (gep->node) gep->node->unregister_waitable(gep->binding_id);
        gep->dmw_event.reset();
    };

    auto facade = std::shared_ptr<GraphEvent>(new GraphEvent());
    EntityAccess::set(*facade, std::move(eb));
    return Result<std::shared_ptr<GraphEvent>>::success(std::move(facade));
}

Result<std::shared_ptr<TimeJumpEvent>> Node::create_time_jump_event(JumpCallback cb) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->dmw_node) {
        return Result<std::shared_ptr<TimeJumpEvent>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    auto tje = nb->dmw_node->create_time_jump_event();
    if (!tje) return Result<std::shared_ptr<TimeJumpEvent>>::failure(std::move(tje.error()));

    auto p = std::make_shared<TimeJumpEventPayload>();
    p->node = nb;
    p->dmw_event = std::move(tje.value());
    p->binding_id = g_next_binding_id.fetch_add(1, std::memory_order_relaxed);

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = p;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [p](dmw::WaitSet& ws) { return ws.add(*p->dmw_event); };
    wb->dispatch_fn = [p, cb = std::move(cb)]() {
        if (!p->dmw_event) return;
        dmw::TimeJumpInfo info{};
        auto taken = p->dmw_event->take(info);
        if (taken && taken.value() && cb) cb(info);
    };
    nb->register_waitable(wb);

    eb->on_close = [p]() {
        if (p->node) p->node->unregister_waitable(p->binding_id);
        p->dmw_event.reset();
    };

    auto facade = std::shared_ptr<TimeJumpEvent>(new TimeJumpEvent());
    EntityAccess::set(*facade, std::move(eb));
    return Result<std::shared_ptr<TimeJumpEvent>>::success(std::move(facade));
}

// Registered Provider enumeration.

Result<std::vector<InterfaceInfo>> list_interfaces() {
    auto& reg = interface_registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    if (!reg.conflicts.empty()) {
        return Result<std::vector<InterfaceInfo>>::failure(
            Error(ErrorCode::TypeMismatch, "Conflicting linked interface Providers"));
    }
    std::vector<InterfaceInfo> out;
    out.reserve(reg.entries.size());
    for (const auto& [_, info] : reg.entries) out.push_back(info);
    return Result<std::vector<InterfaceInfo>>::success(std::move(out));
}

Result<InterfaceInfo> describe_interface(std::string_view canonical_name) {
    auto& reg = interface_registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.entries.find(std::string(canonical_name));
    if (it == reg.entries.end()) {
        return Result<InterfaceInfo>::failure(
            Error(ErrorCode::NotFound, "Interface provider is not registered"));
    }
    if (reg.conflicts.count(it->first)) {
        return Result<InterfaceInfo>::failure(
            Error(ErrorCode::TypeMismatch, "Conflicting linked interface Providers"));
    }
    return Result<InterfaceInfo>::success(it->second);
}

// ---------------- Parameter ROS 2 conversion & provider hook ----------------

namespace {

struct InternalEntity final : Entity {
    InternalEntity() = default;
};

struct ParamProviderRegistry {
    std::mutex mutex;
    std::optional<api_private::ParameterTypeSupportProvider> provider;
    bool dlopen_attempted{false};
};

ParamProviderRegistry& param_provider_registry() {
    static ParamProviderRegistry reg;
    return reg;
}

void try_load_rcl_interfaces_provider_library() {
    std::vector<std::string> candidates;
    Dl_info dli{};
    if (::dladdr(reinterpret_cast<const void*>(&try_load_rcl_interfaces_provider_library), &dli) !=
            0 &&
        dli.dli_fname != nullptr) {
        std::string self_path(dli.dli_fname);
        const auto slash = self_path.find_last_of('/');
        if (slash != std::string::npos) {
            const std::string dir = self_path.substr(0, slash);
            candidates.push_back(dir + "/libdclcpp_rcl_interfaces_dcl.so.1");
            candidates.push_back(dir + "/libdclcpp_rcl_interfaces_dcl.so");
            candidates.push_back(dir + "/generated_providers/libdclcpp_rcl_interfaces_dcl.so.1");
            candidates.push_back(dir + "/generated_providers/libdclcpp_rcl_interfaces_dcl.so");
        }
    }
    candidates.push_back("libdclcpp_rcl_interfaces_dcl.so.1");
    candidates.push_back("libdclcpp_rcl_interfaces_dcl.so");

    for (const auto& path : candidates) {
        void* handle = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (handle != nullptr) {
            // Keep library loaded for the lifetime of the process so type support stays valid.
            return;
        }
    }
}

Result<api_private::ParameterTypeSupportProvider> resolve_parameter_provider() {
    auto& reg = param_provider_registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        if (reg.provider.has_value()) {
            return Result<api_private::ParameterTypeSupportProvider>::success(*reg.provider);
        }
    }
    // Load outside the lock because static initializers call register_parameter_type_support_provider.
    bool should_try = false;
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        if (!reg.dlopen_attempted) {
            reg.dlopen_attempted = true;
            should_try = true;
        }
    }
    if (should_try) {
        try_load_rcl_interfaces_provider_library();
    }
    std::lock_guard<std::mutex> lock(reg.mutex);
    if (reg.provider.has_value()) {
        return Result<api_private::ParameterTypeSupportProvider>::success(*reg.provider);
    }
    return Result<api_private::ParameterTypeSupportProvider>::failure(Error(
        ErrorCode::Unsupported,
        "libdclcpp_rcl_interfaces_dcl provider library could not be loaded"));
}

std::string normalize_remote_node_prefix(std::string_view raw) {
    std::string out(raw);
    if (out.empty()) return out;
    if (out.front() != '/') out.insert(out.begin(), '/');
    while (out.size() > 1 && out.back() == '/') out.pop_back();
    return out;
}

rcl_interfaces::msg::ParameterValue to_ros_param_value(const dmw::ParameterValue& v) {
    rcl_interfaces::msg::ParameterValue out{};
    switch (v.type()) {
        case dmw::ParameterType::NotSet:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_NOT_SET;
            break;
        case dmw::ParameterType::Bool:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_BOOL;
            out.bool_value = v.as_bool();
            break;
        case dmw::ParameterType::Integer:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_INTEGER;
            out.integer_value = v.as_integer();
            break;
        case dmw::ParameterType::Double:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_DOUBLE;
            out.double_value = v.as_double();
            break;
        case dmw::ParameterType::String:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_STRING;
            out.string_value = v.as_string();
            break;
        case dmw::ParameterType::ByteArray:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_BYTE_ARRAY;
            out.byte_array_value = v.as_byte_array();
            break;
        case dmw::ParameterType::BoolArray:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_BOOL_ARRAY;
            out.bool_array_value.assign(v.as_bool_array().begin(), v.as_bool_array().end());
            break;
        case dmw::ParameterType::IntegerArray:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_INTEGER_ARRAY;
            out.integer_array_value = v.as_integer_array();
            break;
        case dmw::ParameterType::DoubleArray:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_DOUBLE_ARRAY;
            out.double_array_value = v.as_double_array();
            break;
        case dmw::ParameterType::StringArray:
            out.type = rcl_interfaces::msg::ParameterType::PARAMETER_STRING_ARRAY;
            out.string_array_value = v.as_string_array();
            break;
    }
    return out;
}

Result<dmw::ParameterValue> from_ros_param_value(const rcl_interfaces::msg::ParameterValue& v) {
    switch (v.type) {
        case rcl_interfaces::msg::ParameterType::PARAMETER_NOT_SET:
            return Result<dmw::ParameterValue>::success(dmw::ParameterValue{});
        case rcl_interfaces::msg::ParameterType::PARAMETER_BOOL:
            return Result<dmw::ParameterValue>::success(
                dmw::ParameterValue::make_bool(v.bool_value));
        case rcl_interfaces::msg::ParameterType::PARAMETER_INTEGER:
            return Result<dmw::ParameterValue>::success(
                dmw::ParameterValue::make_integer(v.integer_value));
        case rcl_interfaces::msg::ParameterType::PARAMETER_DOUBLE:
            return Result<dmw::ParameterValue>::success(
                dmw::ParameterValue::make_double(v.double_value));
        case rcl_interfaces::msg::ParameterType::PARAMETER_STRING:
            return Result<dmw::ParameterValue>::success(
                dmw::ParameterValue::make_string(v.string_value));
        case rcl_interfaces::msg::ParameterType::PARAMETER_BYTE_ARRAY:
            return Result<dmw::ParameterValue>::success(
                dmw::ParameterValue::make_byte_array(v.byte_array_value));
        case rcl_interfaces::msg::ParameterType::PARAMETER_BOOL_ARRAY: {
            dmw::ParameterValue::BoolArray arr(
                v.bool_array_value.begin(), v.bool_array_value.end());
            return Result<dmw::ParameterValue>::success(
                dmw::ParameterValue::make_bool_array(std::move(arr)));
        }
        case rcl_interfaces::msg::ParameterType::PARAMETER_INTEGER_ARRAY:
            return Result<dmw::ParameterValue>::success(
                dmw::ParameterValue::make_integer_array(v.integer_array_value));
        case rcl_interfaces::msg::ParameterType::PARAMETER_DOUBLE_ARRAY:
            return Result<dmw::ParameterValue>::success(
                dmw::ParameterValue::make_double_array(v.double_array_value));
        case rcl_interfaces::msg::ParameterType::PARAMETER_STRING_ARRAY:
            return Result<dmw::ParameterValue>::success(
                dmw::ParameterValue::make_string_array(v.string_array_value));
        default:
            return Result<dmw::ParameterValue>::failure(
                Error(ErrorCode::InvalidArgument, "Unknown rcl_interfaces ParameterType value"));
    }
}

rcl_interfaces::msg::Parameter to_ros_param(const Parameter& p) {
    rcl_interfaces::msg::Parameter out{};
    out.name = p.name;
    out.value = to_ros_param_value(p.value);
    return out;
}

rcl_interfaces::msg::ParameterDescriptor to_ros_descriptor(
    const std::string& name, dmw::ParameterType type, const ParameterDescriptor& d) {
    rcl_interfaces::msg::ParameterDescriptor out{};
    out.name = name;
    out.type = static_cast<std::uint8_t>(type);
    out.description = d.description;
    out.additional_constraints = d.additional_constraints;
    out.read_only = d.read_only;
    out.dynamic_typing = d.dynamic_typing;
    for (const auto& r : d.integer_ranges) {
        rcl_interfaces::msg::IntegerRange ir{};
        ir.from_value = r.from_value;
        ir.to_value = r.to_value;
        ir.step = r.step;
        out.integer_range.push_back(ir);
    }
    for (const auto& r : d.floating_point_ranges) {
        rcl_interfaces::msg::FloatingPointRange fr{};
        fr.from_value = r.from_value;
        fr.to_value = r.to_value;
        fr.step = r.step;
        out.floating_point_range.push_back(fr);
    }
    return out;
}

template <typename Resp>
Result<std::shared_ptr<Entity>> make_param_client_entity(
    Node& node, const dmw::ServiceType& st, const std::string& service_name) {
    auto backing = api_private::node_create_client_backing(
        node, st, service_name, Qos::ros2_parameters(),
        [](dmw::Client& dmw_cli, dmw::RequestId& rid,
           std::shared_ptr<const void>& out, std::size_t& measured_bytes) -> Result<bool> {
            auto scratch = std::make_shared<Resp>();
            auto r = dmw_cli.read_response(scratch.get(), rid);
            if (!r || !r.value()) return r;
            measured_bytes = sizeof(Resp);
            out = std::move(scratch);
            return Result<bool>::success(true);
        });
    if (!backing) {
        return Result<std::shared_ptr<Entity>>::failure(std::move(backing.error()));
    }
    auto ent = std::make_shared<InternalEntity>();
    EntityAccess::set(*ent, std::static_pointer_cast<EntityBacking>(backing.value()));
    return Result<std::shared_ptr<Entity>>::success(std::move(ent));
}

template <typename Req, typename Resp, typename Handler>
Result<std::shared_ptr<Entity>> make_param_service_entity(
    Node& node, const dmw::ServiceType& st, const std::string& service_name, Handler&& handler) {
    auto backing = api_private::node_create_service_backing(
        node, st, service_name, Qos::ros2_parameters(), dmw::ServerOptions{},
        [fn = std::forward<Handler>(handler)](
            dmw::Server& srv, api_private::AdmissionLeaseHandle lease) {
            (void)lease;
            for (int i = 0; i < 16; ++i) {
                Req req{};
                dmw::RequestId rid{};
                auto taken = srv.read_request(&req, rid);
                if (!taken || !taken.value()) break;
                Resp resp{};
                fn(req, resp);
                (void)srv.write_response(rid, &resp);
            }
        });
    if (!backing) {
        return Result<std::shared_ptr<Entity>>::failure(std::move(backing.error()));
    }
    auto ent = std::make_shared<InternalEntity>();
    EntityAccess::set(*ent, std::static_pointer_cast<EntityBacking>(backing.value()));
    return Result<std::shared_ptr<Entity>>::success(std::move(ent));
}

template <typename Req, typename Resp>
Result<Future<Resp>> send_param_rpc(
    const Entity& client_entity,
    const Req& req,
    const std::function<Result<std::size_t>(const void*)>& measure_fn,
    WaitTimeout timeout) {
    std::size_t bytes = sizeof(Req);
    if (measure_fn) {
        auto m = measure_fn(&req);
        if (!m) return Result<Future<Resp>>::failure(std::move(m.error()));
        bytes = m.value();
    }
    auto reservation = api_private::client_admit_call(client_entity, bytes);
    if (!reservation) return Result<Future<Resp>>::failure(std::move(reservation.error()));
    auto [fut, base] = api_private::FutureAccess::create<Resp>();
    auto sent = api_private::client_send_async_raw(
        client_entity, &req, std::move(reservation.value()), timeout, base,
        [](const std::shared_ptr<api_private::FutureStateBase>& fs,
           Result<std::shared_ptr<const void>> raw) {
            if (!raw) {
                api_private::FutureAccess::commit<Resp>(
                    fs, Result<std::shared_ptr<const Resp>>::failure(std::move(raw.error())));
                return;
            }
            api_private::FutureAccess::commit<Resp>(
                fs, Result<std::shared_ptr<const Resp>>::success(
                        std::static_pointer_cast<const Resp>(std::move(raw.value()))));
        });
    if (!sent) return Result<Future<Resp>>::failure(std::move(sent.error()));
    return Result<Future<Resp>>::success(std::move(fut));
}

struct AsyncParametersClientPayload {
    api_private::ParameterTypeSupportProvider provider;
    std::shared_ptr<Entity> get_parameters;
    std::shared_ptr<Entity> get_parameter_types;
    std::shared_ptr<Entity> describe_parameters;
    std::shared_ptr<Entity> list_parameters;
    std::shared_ptr<Entity> set_parameters;
    std::shared_ptr<Entity> set_parameters_atomically;
};

}  // namespace

Result<void> wire_node_parameter_extensions(const std::shared_ptr<Node>& node) {
    auto nb = NodeAccess::backing(*node);
    if (!nb || !nb->dmw_node) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    auto prov_res = resolve_parameter_provider();
    if (!prov_res) {
        return Result<void>::failure(std::move(prov_res.error()));
    }
    const auto provider = std::move(prov_res.value());
    const std::string prefix = normalize_remote_node_prefix(nb->fqn);
    std::weak_ptr<Node> weak_node = node;

    if (nb->options.enable_parameter_events) {
        auto ev_type = provider.parameter_event();
        if (!ev_type) return Result<void>::failure(std::move(ev_type.error()));
        auto pub_backing = api_private::node_create_publisher_backing(
            *node, ev_type.value(), "/parameter_events", Qos::ros2_parameter_events());
        if (!pub_backing) return Result<void>::failure(std::move(pub_backing.error()));
        auto pub_ent = std::make_shared<InternalEntity>();
        EntityAccess::set(*pub_ent, std::static_pointer_cast<EntityBacking>(pub_backing.value()));
        std::weak_ptr<Entity> weak_pub = pub_ent;
        std::weak_ptr<NodeBacking> weak_nb = nb;
        auto measure_ev = provider.measure_parameter_event;
        {
            std::lock_guard<std::mutex> lock(nb->mutex);
            nb->owned_extension_entities.push_back(pub_ent);
            nb->parameter_event_publish_fn =
                [weak_pub, weak_nb, measure_ev](const dmw::ParameterChangeSet& changes) {
                    auto pe = weak_pub.lock();
                    auto n = weak_nb.lock();
                    if (!pe || pe->is_closed() || !n) return;
                    rcl_interfaces::msg::ParameterEvent ev{};
                    if (n->default_clock) {
                        auto now = n->default_clock->now();
                        if (now) {
                            const std::int64_t ns = now.value().nanoseconds;
                            ev.stamp.sec = static_cast<std::int32_t>(ns / 1000000000LL);
                            ev.stamp.nanosec = static_cast<std::uint32_t>(ns % 1000000000LL);
                        }
                    }
                    ev.node = n->fqn;
                    for (const auto& p : changes.new_parameters) {
                        ev.new_parameters.push_back(to_ros_param(p));
                    }
                    for (const auto& p : changes.changed_parameters) {
                        ev.changed_parameters.push_back(to_ros_param(p));
                    }
                    for (const auto& p : changes.deleted_parameters) {
                        ev.deleted_parameters.push_back(to_ros_param(p));
                    }
                    std::size_t bytes = sizeof(ev);
                    if (measure_ev) {
                        if (auto m = measure_ev(&ev)) bytes = m.value();
                    }
                    (void)api_private::publisher_publish_raw(*pe, &ev, bytes);
                };
        }
    }

    if (nb->options.enable_parameter_services) {
        auto st_list = provider.list_parameters();
        if (!st_list) return Result<void>::failure(std::move(st_list.error()));
        auto st_get = provider.get_parameters();
        if (!st_get) return Result<void>::failure(std::move(st_get.error()));
        auto st_types = provider.get_parameter_types();
        if (!st_types) return Result<void>::failure(std::move(st_types.error()));
        auto st_desc = provider.describe_parameters();
        if (!st_desc) return Result<void>::failure(std::move(st_desc.error()));
        auto st_set = provider.set_parameters();
        if (!st_set) return Result<void>::failure(std::move(st_set.error()));
        auto st_set_atom = provider.set_parameters_atomically();
        if (!st_set_atom) return Result<void>::failure(std::move(st_set_atom.error()));

        auto s_list = make_param_service_entity<
            rcl_interfaces::srv::ListParameters::Request,
            rcl_interfaces::srv::ListParameters::Response>(
            *node, st_list.value(), prefix + "/list_parameters",
            [weak_node](const rcl_interfaces::srv::ListParameters::Request& req,
                        rcl_interfaces::srv::ListParameters::Response& resp) {
                auto n = weak_node.lock();
                if (!n || n->is_closed()) return;
                auto res = n->list_parameters(req.prefixes, req.depth);
                if (res) {
                    resp.result.names = std::move(res.value().names);
                    resp.result.prefixes = std::move(res.value().prefixes);
                }
            });
        if (!s_list) return Result<void>::failure(std::move(s_list.error()));

        auto s_get = make_param_service_entity<
            rcl_interfaces::srv::GetParameters::Request,
            rcl_interfaces::srv::GetParameters::Response>(
            *node, st_get.value(), prefix + "/get_parameters",
            [weak_node](const rcl_interfaces::srv::GetParameters::Request& req,
                        rcl_interfaces::srv::GetParameters::Response& resp) {
                auto n = weak_node.lock();
                if (!n || n->is_closed()) return;
                auto nb_local = NodeAccess::backing(*n);
                if (!nb_local || !nb_local->dmw_node) return;
                auto items = nb_local->dmw_node->query_parameters(req.names);
                if (!items) return;
                resp.values.reserve(items.value().size());
                for (const auto& it : items.value()) {
                    resp.values.push_back(to_ros_param_value(it.value));
                }
            });
        if (!s_get) return Result<void>::failure(std::move(s_get.error()));

        auto s_types = make_param_service_entity<
            rcl_interfaces::srv::GetParameterTypes::Request,
            rcl_interfaces::srv::GetParameterTypes::Response>(
            *node, st_types.value(), prefix + "/get_parameter_types",
            [weak_node](const rcl_interfaces::srv::GetParameterTypes::Request& req,
                        rcl_interfaces::srv::GetParameterTypes::Response& resp) {
                auto n = weak_node.lock();
                if (!n || n->is_closed()) return;
                auto nb_local = NodeAccess::backing(*n);
                if (!nb_local || !nb_local->dmw_node) return;
                auto items = nb_local->dmw_node->query_parameters(req.names);
                if (!items) return;
                resp.types.reserve(items.value().size());
                for (const auto& it : items.value()) {
                    resp.types.push_back(static_cast<std::uint8_t>(it.value.type()));
                }
            });
        if (!s_types) return Result<void>::failure(std::move(s_types.error()));

        auto s_desc = make_param_service_entity<
            rcl_interfaces::srv::DescribeParameters::Request,
            rcl_interfaces::srv::DescribeParameters::Response>(
            *node, st_desc.value(), prefix + "/describe_parameters",
            [weak_node](const rcl_interfaces::srv::DescribeParameters::Request& req,
                        rcl_interfaces::srv::DescribeParameters::Response& resp) {
                auto n = weak_node.lock();
                if (!n || n->is_closed()) return;
                auto nb_local = NodeAccess::backing(*n);
                if (!nb_local || !nb_local->dmw_node) return;
                auto items = nb_local->dmw_node->query_parameters(req.names);
                if (!items) return;
                resp.descriptors.reserve(items.value().size());
                for (const auto& it : items.value()) {
                    resp.descriptors.push_back(
                        to_ros_descriptor(it.name, it.value.type(), it.descriptor));
                }
            });
        if (!s_desc) return Result<void>::failure(std::move(s_desc.error()));

        auto s_set = make_param_service_entity<
            rcl_interfaces::srv::SetParameters::Request,
            rcl_interfaces::srv::SetParameters::Response>(
            *node, st_set.value(), prefix + "/set_parameters",
            [weak_node](const rcl_interfaces::srv::SetParameters::Request& req,
                        rcl_interfaces::srv::SetParameters::Response& resp) {
                auto n = weak_node.lock();
                if (!n || n->is_closed()) return;
                resp.results.reserve(req.parameters.size());
                for (const auto& rp : req.parameters) {
                    auto pv = from_ros_param_value(rp.value);
                    rcl_interfaces::msg::SetParametersResult sr{};
                    if (!pv) {
                        sr.successful = false;
                        sr.reason = std::string(pv.error().message());
                        resp.results.push_back(std::move(sr));
                        continue;
                    }
                    auto res = n->set_parameters({Parameter{rp.name, std::move(pv.value())}});
                    if (!res) {
                        sr.successful = false;
                        sr.reason = std::string(res.error().message());
                    } else if (!res.value().empty()) {
                        sr.successful = res.value().front().successful;
                        sr.reason = res.value().front().reason;
                    }
                    resp.results.push_back(std::move(sr));
                }
            });
        if (!s_set) return Result<void>::failure(std::move(s_set.error()));

        auto s_set_atom = make_param_service_entity<
            rcl_interfaces::srv::SetParametersAtomically::Request,
            rcl_interfaces::srv::SetParametersAtomically::Response>(
            *node, st_set_atom.value(), prefix + "/set_parameters_atomically",
            [weak_node](const rcl_interfaces::srv::SetParametersAtomically::Request& req,
                        rcl_interfaces::srv::SetParametersAtomically::Response& resp) {
                auto n = weak_node.lock();
                if (!n || n->is_closed()) {
                    resp.result.successful = false;
                    resp.result.reason = "Node is closed";
                    return;
                }
                std::vector<Parameter> converted;
                converted.reserve(req.parameters.size());
                for (const auto& rp : req.parameters) {
                    auto pv = from_ros_param_value(rp.value);
                    if (!pv) {
                        resp.result.successful = false;
                        resp.result.reason = std::string(pv.error().message());
                        return;
                    }
                    converted.push_back(Parameter{rp.name, std::move(pv.value())});
                }
                auto res = n->set_parameters_atomically(converted);
                if (!res) {
                    resp.result.successful = false;
                    resp.result.reason = std::string(res.error().message());
                } else {
                    resp.result.successful = res.value().successful;
                    resp.result.reason = res.value().reason;
                }
            });
        if (!s_set_atom) return Result<void>::failure(std::move(s_set_atom.error()));

        std::lock_guard<std::mutex> lock(nb->mutex);
        nb->owned_extension_entities.push_back(std::move(s_list.value()));
        nb->owned_extension_entities.push_back(std::move(s_get.value()));
        nb->owned_extension_entities.push_back(std::move(s_types.value()));
        nb->owned_extension_entities.push_back(std::move(s_desc.value()));
        nb->owned_extension_entities.push_back(std::move(s_set.value()));
        nb->owned_extension_entities.push_back(std::move(s_set_atom.value()));
    }
    return Result<void>::success();
}

// ---------------- AsyncParametersClient (6 real typed ROS 2 clients) ----------------

Result<std::shared_ptr<AsyncParametersClient>> AsyncParametersClient::create(
    std::shared_ptr<Node> node, std::string_view remote_node_name) {
    if (!node || node->is_closed()) {
        return Result<std::shared_ptr<AsyncParametersClient>>::failure(
            Error(ErrorCode::InvalidArgument, "Valid open Node is required"));
    }
    auto node_backing = NodeAccess::backing(*node);
    if (!node_backing || !node_backing->context) {
        return Result<std::shared_ptr<AsyncParametersClient>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    if (node_backing->context->options.runtime.runtime_mode == RuntimeMode::DDS) {
        return Result<std::shared_ptr<AsyncParametersClient>>::failure(
            Error(ErrorCode::Unsupported, "AsyncParametersClient is unsupported in DDS mode"));
    }
    if (remote_node_name.empty()) {
        return Result<std::shared_ptr<AsyncParametersClient>>::failure(
            Error(ErrorCode::InvalidName, "remote_node_name must not be empty"));
    }
    auto prov_res = resolve_parameter_provider();
    if (!prov_res) {
        return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(prov_res.error()));
    }
    const auto provider = std::move(prov_res.value());

    auto st_get = provider.get_parameters();
    if (!st_get) return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(st_get.error()));
    auto st_types = provider.get_parameter_types();
    if (!st_types) return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(st_types.error()));
    auto st_desc = provider.describe_parameters();
    if (!st_desc) return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(st_desc.error()));
    auto st_list = provider.list_parameters();
    if (!st_list) return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(st_list.error()));
    auto st_set = provider.set_parameters();
    if (!st_set) return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(st_set.error()));
    auto st_set_atom = provider.set_parameters_atomically();
    if (!st_set_atom) return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(st_set_atom.error()));

    const std::string prefix = normalize_remote_node_prefix(remote_node_name);
    auto payload = std::make_shared<AsyncParametersClientPayload>();
    payload->provider = provider;

    auto c_get = make_param_client_entity<rcl_interfaces::srv::GetParameters::Response>(
        *node, st_get.value(), prefix + "/get_parameters");
    if (!c_get) return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(c_get.error()));
    payload->get_parameters = std::move(c_get.value());

    auto c_types = make_param_client_entity<rcl_interfaces::srv::GetParameterTypes::Response>(
        *node, st_types.value(), prefix + "/get_parameter_types");
    if (!c_types) return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(c_types.error()));
    payload->get_parameter_types = std::move(c_types.value());

    auto c_desc = make_param_client_entity<rcl_interfaces::srv::DescribeParameters::Response>(
        *node, st_desc.value(), prefix + "/describe_parameters");
    if (!c_desc) return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(c_desc.error()));
    payload->describe_parameters = std::move(c_desc.value());

    auto c_list = make_param_client_entity<rcl_interfaces::srv::ListParameters::Response>(
        *node, st_list.value(), prefix + "/list_parameters");
    if (!c_list) return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(c_list.error()));
    payload->list_parameters = std::move(c_list.value());

    auto c_set = make_param_client_entity<rcl_interfaces::srv::SetParameters::Response>(
        *node, st_set.value(), prefix + "/set_parameters");
    if (!c_set) return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(c_set.error()));
    payload->set_parameters = std::move(c_set.value());

    auto c_set_atom = make_param_client_entity<rcl_interfaces::srv::SetParametersAtomically::Response>(
        *node, st_set_atom.value(), prefix + "/set_parameters_atomically");
    if (!c_set_atom) return Result<std::shared_ptr<AsyncParametersClient>>::failure(std::move(c_set_atom.error()));
    payload->set_parameters_atomically = std::move(c_set_atom.value());

    auto nb = NodeAccess::backing(*node);
    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = payload;
    nb->context->register_entity(eb);
    nb->register_child(eb);
    eb->on_close = [payload]() {
        if (payload->get_parameters) (void)payload->get_parameters->close();
        if (payload->get_parameter_types) (void)payload->get_parameter_types->close();
        if (payload->describe_parameters) (void)payload->describe_parameters->close();
        if (payload->list_parameters) (void)payload->list_parameters->close();
        if (payload->set_parameters) (void)payload->set_parameters->close();
        if (payload->set_parameters_atomically) (void)payload->set_parameters_atomically->close();
    };

    auto facade = std::shared_ptr<AsyncParametersClient>(new AsyncParametersClient());
    EntityAccess::set(*facade, std::move(eb));
    return Result<std::shared_ptr<AsyncParametersClient>>::success(std::move(facade));
}

Result<bool> AsyncParametersClient::wait_for_service(WaitTimeout timeout) const {
    auto p = payload_of<AsyncParametersClientPayload>(*this);
    if (!p || is_closed()) {
        return Result<bool>::failure(
            Error(ErrorCode::ParentDestroyed, "AsyncParametersClient is closed"));
    }
    const std::shared_ptr<Entity> clients[6] = {
        p->get_parameters, p->get_parameter_types, p->describe_parameters,
        p->list_parameters, p->set_parameters, p->set_parameters_atomically};

    if (timeout.kind() == WaitTimeout::Kind::Poll) {
        for (const auto& c : clients) {
            auto r = api_private::client_service_is_ready(*c);
            if (!r) return r;
            if (!r.value()) return Result<bool>::success(false);
        }
        return Result<bool>::success(true);
    }

    if (timeout.kind() == WaitTimeout::Kind::Infinite) {
        for (const auto& c : clients) {
            auto r = api_private::client_wait_for_service(*c, WaitTimeout::infinite());
            if (!r) return r;
            if (!r.value()) return Result<bool>::success(false);
        }
        return Result<bool>::success(true);
    }

    const auto deadline = std::chrono::steady_clock::now() + timeout.duration();
    for (const auto& c : clients) {
        const auto now = std::chrono::steady_clock::now();
        WaitTimeout rem = WaitTimeout::poll();
        if (now < deadline) {
            auto f = WaitTimeout::finite(
                std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now));
            if (f) rem = f.value();
        }
        auto r = api_private::client_wait_for_service(*c, rem);
        if (!r) return r;
        if (!r.value()) return Result<bool>::success(false);
    }
    return Result<bool>::success(true);
}

Result<Future<rcl_interfaces::srv::GetParameters::Response>>
AsyncParametersClient::get_parameters(const std::vector<std::string>& names, WaitTimeout timeout) {
    auto p = payload_of<AsyncParametersClientPayload>(*this);
    if (!p || is_closed()) {
        return Result<Future<rcl_interfaces::srv::GetParameters::Response>>::failure(
            Error(ErrorCode::ParentDestroyed, "AsyncParametersClient is closed"));
    }
    rcl_interfaces::srv::GetParameters::Request req{};
    req.names = names;
    return send_param_rpc<
        rcl_interfaces::srv::GetParameters::Request,
        rcl_interfaces::srv::GetParameters::Response>(
        *p->get_parameters, req, p->provider.measure_get_parameters_req, timeout);
}

Result<Future<rcl_interfaces::srv::GetParameterTypes::Response>>
AsyncParametersClient::get_parameter_types(
    const std::vector<std::string>& names, WaitTimeout timeout) {
    auto p = payload_of<AsyncParametersClientPayload>(*this);
    if (!p || is_closed()) {
        return Result<Future<rcl_interfaces::srv::GetParameterTypes::Response>>::failure(
            Error(ErrorCode::ParentDestroyed, "AsyncParametersClient is closed"));
    }
    rcl_interfaces::srv::GetParameterTypes::Request req{};
    req.names = names;
    return send_param_rpc<
        rcl_interfaces::srv::GetParameterTypes::Request,
        rcl_interfaces::srv::GetParameterTypes::Response>(
        *p->get_parameter_types, req, p->provider.measure_get_parameter_types_req, timeout);
}

Result<Future<rcl_interfaces::srv::DescribeParameters::Response>>
AsyncParametersClient::describe_parameters(
    const std::vector<std::string>& names, WaitTimeout timeout) {
    auto p = payload_of<AsyncParametersClientPayload>(*this);
    if (!p || is_closed()) {
        return Result<Future<rcl_interfaces::srv::DescribeParameters::Response>>::failure(
            Error(ErrorCode::ParentDestroyed, "AsyncParametersClient is closed"));
    }
    rcl_interfaces::srv::DescribeParameters::Request req{};
    req.names = names;
    return send_param_rpc<
        rcl_interfaces::srv::DescribeParameters::Request,
        rcl_interfaces::srv::DescribeParameters::Response>(
        *p->describe_parameters, req, p->provider.measure_describe_parameters_req, timeout);
}

Result<Future<rcl_interfaces::srv::ListParameters::Response>>
AsyncParametersClient::list_parameters(
    const std::vector<std::string>& prefixes, std::uint64_t depth, WaitTimeout timeout) {
    auto p = payload_of<AsyncParametersClientPayload>(*this);
    if (!p || is_closed()) {
        return Result<Future<rcl_interfaces::srv::ListParameters::Response>>::failure(
            Error(ErrorCode::ParentDestroyed, "AsyncParametersClient is closed"));
    }
    rcl_interfaces::srv::ListParameters::Request req{};
    req.prefixes = prefixes;
    req.depth = depth;
    return send_param_rpc<
        rcl_interfaces::srv::ListParameters::Request,
        rcl_interfaces::srv::ListParameters::Response>(
        *p->list_parameters, req, p->provider.measure_list_parameters_req, timeout);
}

Result<Future<rcl_interfaces::srv::SetParameters::Response>>
AsyncParametersClient::set_parameters(const std::vector<Parameter>& parameters, WaitTimeout timeout) {
    auto p = payload_of<AsyncParametersClientPayload>(*this);
    if (!p || is_closed()) {
        return Result<Future<rcl_interfaces::srv::SetParameters::Response>>::failure(
            Error(ErrorCode::ParentDestroyed, "AsyncParametersClient is closed"));
    }
    rcl_interfaces::srv::SetParameters::Request req{};
    req.parameters.reserve(parameters.size());
    for (const auto& param : parameters) {
        req.parameters.push_back(to_ros_param(param));
    }
    return send_param_rpc<
        rcl_interfaces::srv::SetParameters::Request,
        rcl_interfaces::srv::SetParameters::Response>(
        *p->set_parameters, req, p->provider.measure_set_parameters_req, timeout);
}

Result<Future<rcl_interfaces::srv::SetParametersAtomically::Response>>
AsyncParametersClient::set_parameters_atomically(
    const std::vector<Parameter>& parameters, WaitTimeout timeout) {
    auto p = payload_of<AsyncParametersClientPayload>(*this);
    if (!p || is_closed()) {
        return Result<Future<rcl_interfaces::srv::SetParametersAtomically::Response>>::failure(
            Error(ErrorCode::ParentDestroyed, "AsyncParametersClient is closed"));
    }
    rcl_interfaces::srv::SetParametersAtomically::Request req{};
    req.parameters.reserve(parameters.size());
    for (const auto& param : parameters) {
        req.parameters.push_back(to_ros_param(param));
    }
    return send_param_rpc<
        rcl_interfaces::srv::SetParametersAtomically::Request,
        rcl_interfaces::srv::SetParametersAtomically::Response>(
        *p->set_parameters_atomically, req, p->provider.measure_set_parameters_atomically_req,
        timeout);
}

// ---------------- api_private runtime bridge for templates ----------------

namespace api_private {

void register_parameter_type_support_provider(ParameterTypeSupportProvider provider) {
    auto& reg = param_provider_registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    reg.provider = std::move(provider);
}

void register_interface_provider(
    std::string canonical_name, int kind, std::string provider_id,
    std::optional<std::string> schema_digest, std::optional<std::string> wire_type_name,
    std::optional<std::string> schema_name, std::optional<std::string> schema_encoding,
    std::optional<std::string> schema_text) {
    auto& reg = interface_registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    InterfaceInfo info;
    info.canonical_name = canonical_name;
    info.kind = static_cast<InterfaceKind>(kind);
    info.provider_id = std::move(provider_id);
    info.schema_digest = std::move(schema_digest);
    info.wire_type_name = std::move(wire_type_name);
    info.schema_name = std::move(schema_name);
    info.schema_encoding = std::move(schema_encoding);
    info.schema_text = std::move(schema_text);
    const auto existing = reg.entries.find(canonical_name);
    if (existing != reg.entries.end()) {
        const auto& previous = existing->second;
        if (previous.kind != info.kind || previous.provider_id != info.provider_id ||
            previous.schema_digest != info.schema_digest || previous.wire_type_name != info.wire_type_name ||
            previous.schema_name != info.schema_name || previous.schema_encoding != info.schema_encoding ||
            previous.schema_text != info.schema_text) {
            reg.conflicts.insert(canonical_name);
        }
        return;
    }
    reg.entries.emplace(std::move(canonical_name), std::move(info));
}

static Result<std::shared_ptr<Event>> wrap_dmw_event(
    const std::shared_ptr<NodeBacking>& nb, std::unique_ptr<dmw::Event> ev,
    std::function<void(const dmw::EventInfo&)> cb) {
    auto p = std::make_shared<EventPayload>();
    p->node = nb;
    p->dmw_event = std::move(ev);
    p->binding_id = g_next_binding_id.fetch_add(1, std::memory_order_relaxed);

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = p;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [p](dmw::WaitSet& ws) { return ws.add(*p->dmw_event); };
    wb->dispatch_fn = [p, cb = std::move(cb)]() {
        if (!p->dmw_event) return;
        dmw::EventInfo info{};
        auto taken = p->dmw_event->take(info);
        if (taken && taken.value() && cb) cb(info);
    };
    nb->register_waitable(wb);

    eb->on_close = [p]() {
        if (p->node) p->node->unregister_waitable(p->binding_id);
        p->dmw_event.reset();
    };

    return Result<std::shared_ptr<Event>>::success(
        Publisher<EventFactoryTag>::create_event(std::move(eb)));
}

struct AdmissionLeaseAccess {
    static AdmissionLeaseHandle from_lease(
        std::shared_ptr<ContextBacking> ctx, AdmissionLedger::Lease lease) noexcept {
        AdmissionLeaseHandle h;
        if (ctx && lease.ledger != nullptr) {
            h.context_backing_ = std::move(ctx);
            h.ops_ = std::exchange(lease.ops, 0);
            h.bytes_ = std::exchange(lease.bytes, 0);
            h.kind_ = static_cast<int>(lease.kind);
            h.active_ = true;
            lease.ledger = nullptr;
            lease.cancel_server = false;
        }
        return h;
    }

    static AdmissionLedger::Lease take_lease(AdmissionLeaseHandle& h) noexcept {
        if (!h.active_ || !h.context_backing_) return AdmissionLedger::Lease{};
        std::shared_ptr<void> owned = std::move(h.context_backing_);
        auto ctx = std::static_pointer_cast<ContextBacking>(owned);
        const auto ops = std::exchange(h.ops_, 0);
        const auto bytes = std::exchange(h.bytes_, 0);
        const auto kind = static_cast<AdmissionLedger::WorkClass>(std::exchange(h.kind_, 0));
        h.active_ = false;
        return AdmissionLedger::Lease(&ctx->ledger, ops, bytes, kind, false);
    }
};

struct ServiceNativeGuardAccess {
    static ServiceNativeGuard make(
        std::shared_ptr<ServicePayload> payload, dmw::Server* raw) noexcept {
        ServiceNativeGuard g;
        g.payload_ = std::move(payload);
        g.raw_ = raw;
        return g;
    }
};

namespace {

template <typename Payload, typename NativePtrMember>
class ScopedPayloadNativeGuard {
public:
    ScopedPayloadNativeGuard() noexcept = default;
    ScopedPayloadNativeGuard(
        std::shared_ptr<Payload> payload, NativePtrMember member) noexcept
    : payload_(std::move(payload)), member_(member) {}
    ~ScopedPayloadNativeGuard() noexcept { release(); }
    ScopedPayloadNativeGuard(const ScopedPayloadNativeGuard&) = delete;
    ScopedPayloadNativeGuard& operator=(const ScopedPayloadNativeGuard&) = delete;
    ScopedPayloadNativeGuard(ScopedPayloadNativeGuard&& other) noexcept
    : payload_(std::move(other.payload_)), member_(other.member_) {}
    ScopedPayloadNativeGuard& operator=(ScopedPayloadNativeGuard&& other) noexcept {
        if (this != &other) {
            release();
            payload_ = std::move(other.payload_);
            member_ = other.member_;
        }
        return *this;
    }

    explicit operator bool() const noexcept { return payload_ != nullptr; }
    auto* get() const noexcept { return payload_ ? (payload_.get()->*member_).get() : nullptr; }
    auto* operator->() const noexcept { return get(); }
    auto& operator*() const noexcept { return *get(); }

    bool is_closing() const noexcept {
        if (!payload_) return true;
        std::lock_guard<std::mutex> lock(payload_->native_mutex);
        return payload_->closing || !(payload_.get()->*member_);
    }

    void release() noexcept {
        if (!payload_) return;
        auto p = std::move(payload_);
        std::decay_t<decltype(p.get()->*member_)> to_destroy;
        std::shared_ptr<EntityBacking> eb;
        {
            std::lock_guard<std::mutex> lock(p->native_mutex);
            --p->active_native_ops;
            if (p->active_native_ops == 0 && p->close_deferred) {
                to_destroy = std::move(p.get()->*member_);
                eb = p->entity_backing.lock();
            }
        }
        to_destroy.reset();
        if (eb) eb->finish_close(std::nullopt);
    }

private:
    std::shared_ptr<Payload> payload_;
    NativePtrMember member_{};
};

template <typename Payload, typename NativePtrMember>
Result<ScopedPayloadNativeGuard<Payload, NativePtrMember>> acquire_payload_native(
    const std::shared_ptr<Payload>& p, NativePtrMember member, const char* closed_msg) {
    if (!p || !p->node || !p->node->context) {
        return Result<ScopedPayloadNativeGuard<Payload, NativePtrMember>>::failure(
            Error(ErrorCode::ParentDestroyed, closed_msg));
    }
    if (p->node->context->is_shutdown()) {
        return Result<ScopedPayloadNativeGuard<Payload, NativePtrMember>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    std::lock_guard<std::mutex> lock(p->native_mutex);
    if (p->closing || !(p.get()->*member)) {
        return Result<ScopedPayloadNativeGuard<Payload, NativePtrMember>>::failure(
            Error(ErrorCode::ParentDestroyed, closed_msg));
    }
    ++p->active_native_ops;
    return Result<ScopedPayloadNativeGuard<Payload, NativePtrMember>>::success(
        ScopedPayloadNativeGuard<Payload, NativePtrMember>(p, member));
}

Result<ServiceNativeGuard> acquire_service_guard(const std::shared_ptr<ServicePayload>& p) {
    if (!p || !p->node || !p->node->context) {
        return Result<ServiceNativeGuard>::failure(
            Error(ErrorCode::ParentDestroyed, "Service is closed"));
    }
    if (p->node->context->is_shutdown()) {
        return Result<ServiceNativeGuard>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    std::lock_guard<std::mutex> lock(p->native_mutex);
    if (p->closing || !p->dmw_server) {
        return Result<ServiceNativeGuard>::failure(
            Error(ErrorCode::ParentDestroyed, "Service is closed"));
    }
    ++p->active_native_ops;
    return Result<ServiceNativeGuard>::success(
        ServiceNativeGuardAccess::make(p, p->dmw_server.get()));
}

}  // namespace

AdmissionLeaseHandle::~AdmissionLeaseHandle() noexcept {
    release();
}

AdmissionLeaseHandle::AdmissionLeaseHandle(AdmissionLeaseHandle&& other) noexcept
: context_backing_(std::move(other.context_backing_)),
  ops_(std::exchange(other.ops_, 0)),
  bytes_(std::exchange(other.bytes_, 0)),
  kind_(std::exchange(other.kind_, 0)),
  active_(std::exchange(other.active_, false)) {}

AdmissionLeaseHandle& AdmissionLeaseHandle::operator=(AdmissionLeaseHandle&& other) noexcept {
    if (this != &other) {
        release();
        context_backing_ = std::move(other.context_backing_);
        ops_ = std::exchange(other.ops_, 0);
        bytes_ = std::exchange(other.bytes_, 0);
        kind_ = std::exchange(other.kind_, 0);
        active_ = std::exchange(other.active_, false);
    }
    return *this;
}

void AdmissionLeaseHandle::shrink_bytes(std::size_t new_bytes) noexcept {
    if (!active_ || !context_backing_ || new_bytes >= bytes_) return;
    auto ctx = std::static_pointer_cast<ContextBacking>(context_backing_);
    const std::size_t delta = bytes_ - new_bytes;
    const auto kind = static_cast<AdmissionLedger::WorkClass>(kind_);
    {
        std::lock_guard<std::mutex> lock(ctx->ledger.mutex);
        ctx->ledger.pending_payload_bytes -= delta;
        if (kind == AdmissionLedger::WorkClass::Ordinary) {
            ctx->ledger.ordinary_bytes -= delta;
        } else if (kind == AdmissionLedger::WorkClass::Cancel) {
            ctx->ledger.cancel_bytes -= delta;
        }
    }
    bytes_ = new_bytes;
}

void AdmissionLeaseHandle::release() noexcept {
    if (!active_ || !context_backing_) {
        context_backing_.reset();
        active_ = false;
        ops_ = bytes_ = 0;
        return;
    }
    auto lease = AdmissionLeaseAccess::take_lease(*this);
    lease.release();
}

ServiceNativeGuard::~ServiceNativeGuard() noexcept {
    release();
}

ServiceNativeGuard::ServiceNativeGuard(ServiceNativeGuard&& other) noexcept
: payload_(std::move(other.payload_)), raw_(std::exchange(other.raw_, nullptr)) {}

ServiceNativeGuard& ServiceNativeGuard::operator=(ServiceNativeGuard&& other) noexcept {
    if (this != &other) {
        release();
        payload_ = std::move(other.payload_);
        raw_ = std::exchange(other.raw_, nullptr);
    }
    return *this;
}

void ServiceNativeGuard::release() noexcept {
    if (!payload_) return;
    std::shared_ptr<void> owned = std::move(payload_);
    auto p = std::static_pointer_cast<ServicePayload>(owned);
    raw_ = nullptr;
    std::unique_ptr<dmw::Server> to_destroy;
    std::shared_ptr<EntityBacking> eb;
    {
        std::lock_guard<std::mutex> lock(p->native_mutex);
        --p->active_native_ops;
        if (p->active_native_ops == 0 && p->close_deferred) {
            to_destroy = std::move(p->dmw_server);
            eb = p->entity_backing.lock();
        }
    }
    to_destroy.reset();
    if (eb) eb->finish_close(std::nullopt);
}

struct ActionNativeGuardAccess {
    static ActionClientNativeGuard make_client_guard(
        std::shared_ptr<ActionClientPayload> payload, dmw::ActionClient* raw) noexcept {
        ActionClientNativeGuard g;
        g.payload_ = std::move(payload);
        g.raw_ = raw;
        return g;
    }

    static ActionServerNativeGuard make_server_guard(
        std::shared_ptr<ActionServerPayload> payload, dmw::ActionServer* raw) noexcept {
        ActionServerNativeGuard g;
        g.payload_ = std::move(payload);
        g.raw_ = raw;
        return g;
    }

    static ExecutorOpRegistration make_op_reg(
        std::weak_ptr<ExecutorBacking> exec, std::uint64_t stop_hook_id,
        const std::shared_ptr<NodeBacking>& node = nullptr) noexcept {
        ExecutorOpRegistration reg;
        reg.exec_backing_ = std::move(exec);
        reg.stop_hook_id_ = stop_hook_id;
        if (node) {
            node->active_work_count.fetch_add(1, std::memory_order_acq_rel);
            reg.node_backing_ = node;
            reg.counts_active_work_ = true;
        }
        return reg;
    }
};

struct GoalStorageLeaseAccess {
    static GoalStorageLeaseHandle from_lease(
        std::shared_ptr<ContextBacking> ctx, GoalStorageLedger::Lease lease) noexcept {
        GoalStorageLeaseHandle h;
        if (ctx && lease.ledger != nullptr) {
            h.context_backing_ = std::move(ctx);
            h.server_id_ = std::exchange(lease.server_id, 0);
            h.bytes_ = std::exchange(lease.bytes, 0);
            h.active_ = true;
            lease.ledger = nullptr;
        }
        return h;
    }
};

GoalStorageLeaseHandle::~GoalStorageLeaseHandle() noexcept {
    release();
}

GoalStorageLeaseHandle::GoalStorageLeaseHandle(GoalStorageLeaseHandle&& other) noexcept
: context_backing_(std::move(other.context_backing_)),
  server_id_(std::exchange(other.server_id_, 0)),
  bytes_(std::exchange(other.bytes_, 0)),
  active_(std::exchange(other.active_, false)) {}

GoalStorageLeaseHandle& GoalStorageLeaseHandle::operator=(
    GoalStorageLeaseHandle&& other) noexcept {
    if (this != &other) {
        release();
        context_backing_ = std::move(other.context_backing_);
        server_id_ = std::exchange(other.server_id_, 0);
        bytes_ = std::exchange(other.bytes_, 0);
        active_ = std::exchange(other.active_, false);
    }
    return *this;
}

void GoalStorageLeaseHandle::release() noexcept {
    if (!active_ || !context_backing_) {
        context_backing_.reset();
        active_ = false;
        server_id_ = 0;
        bytes_ = 0;
        return;
    }
    std::shared_ptr<void> owned = std::move(context_backing_);
    auto ctx = std::static_pointer_cast<ContextBacking>(owned);
    const auto sid = std::exchange(server_id_, 0);
    const auto b = std::exchange(bytes_, 0);
    active_ = false;
    GoalStorageLedger::Lease l(&ctx->goal_storage, sid, b);
    l.release();
}

Result<std::shared_ptr<void>> node_create_publisher_backing(
    Node& node, const dmw::MessageType& type, std::string_view topic, const Qos& qos) {
    auto nb = NodeAccess::backing(node);
    if (!nb || node.is_closed() || !nb->dmw_node) {
        return Result<std::shared_ptr<void>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    auto pub = nb->dmw_node->create_publisher(type, topic, qos);
    if (!pub) return Result<std::shared_ptr<void>>::failure(std::move(pub.error()));

    auto p = std::make_shared<PublisherPayload>();
    p->node = nb;
    p->topic_name = std::string(pub.value()->topic_name());
    p->msg_type = type;
    p->dmw_pub = std::move(pub.value());

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = p;
    p->entity_backing = eb;
    nb->context->register_entity(eb);
    nb->register_child(eb);
    eb->on_close_async = [p]() -> bool {
        std::unique_ptr<dmw::Publisher> to_destroy;
        bool completed_sync = true;
        {
            std::lock_guard<std::mutex> lock(p->native_mutex);
            p->closing = true;
            if (p->active_native_ops == 0) {
                to_destroy = std::move(p->dmw_pub);
                completed_sync = true;
            } else {
                p->close_deferred = true;
                completed_sync = false;
            }
        }
        to_destroy.reset();
        return completed_sync;
    };
    return Result<std::shared_ptr<void>>::success(std::move(eb));
}

Result<void> publisher_publish_raw(
    const Entity& entity, const void* msg, std::size_t measured_bytes) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<PublisherPayload>(eb->payload) : nullptr;
    auto guard = acquire_payload_native(p, &PublisherPayload::dmw_pub, "Publisher is closed");
    if (!guard) return Result<void>::failure(std::move(guard.error()));
    auto lease = p->node->context->ledger.reserve(1, measured_bytes, false);
    if (!lease) return Result<void>::failure(std::move(lease.error()));
    return guard.value()->write(msg);
}

std::string_view publisher_topic_name(const Entity& entity) noexcept {
    auto eb = EntityAccess::get(entity);
    if (!eb || !eb->payload) return {};
    return std::static_pointer_cast<PublisherPayload>(eb->payload)->topic_name;
}

dmw::MessageType publisher_message_type(const Entity& entity) {
    auto eb = EntityAccess::get(entity);
    return *std::static_pointer_cast<PublisherPayload>(eb->payload)->msg_type;
}

Result<Qos> publisher_actual_qos(const Entity& entity) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<PublisherPayload>(eb->payload) : nullptr;
    auto guard = acquire_payload_native(p, &PublisherPayload::dmw_pub, "Publisher is closed");
    if (!guard) return Result<Qos>::failure(std::move(guard.error()));
    return guard.value()->actual_qos();
}

Result<std::size_t> publisher_matched_subscriber_count(const Entity& entity) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<PublisherPayload>(eb->payload) : nullptr;
    auto guard = acquire_payload_native(p, &PublisherPayload::dmw_pub, "Publisher is closed");
    if (!guard) return Result<std::size_t>::failure(std::move(guard.error()));
    return guard.value()->matched_subscriber_count();
}

Result<std::shared_ptr<Event>> publisher_create_event(
    const Entity& entity, dmw::EventType type, std::function<void(const dmw::EventInfo&)> cb) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<PublisherPayload>(eb->payload) : nullptr;
    auto guard = acquire_payload_native(p, &PublisherPayload::dmw_pub, "Publisher is closed");
    if (!guard) return Result<std::shared_ptr<Event>>::failure(std::move(guard.error()));
    auto ev = guard.value()->create_event(type);
    if (!ev) return Result<std::shared_ptr<Event>>::failure(std::move(ev.error()));
    return wrap_dmw_event(p->node, std::move(ev.value()), std::move(cb));
}

Result<bool> publisher_wait_for_all_acked(const Entity& entity, WaitTimeout timeout) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<PublisherPayload>(eb->payload) : nullptr;
    auto guard = acquire_payload_native(p, &PublisherPayload::dmw_pub, "Publisher is closed");
    if (!guard) return Result<bool>::failure(std::move(guard.error()));
    return guard.value()->wait_for_all_acked(timeout);
}

Result<void> publisher_assert_liveliness(const Entity& entity) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<PublisherPayload>(eb->payload) : nullptr;
    auto guard = acquire_payload_native(p, &PublisherPayload::dmw_pub, "Publisher is closed");
    if (!guard) return Result<void>::failure(std::move(guard.error()));
    return guard.value()->assert_liveliness();
}

Result<std::shared_ptr<void>> node_create_subscription_backing(
    Node& node, const dmw::MessageType& type, std::string_view topic, const Qos& qos,
    RawSubDispatchFn dispatch_fn) {
    auto nb = NodeAccess::backing(node);
    if (!nb || node.is_closed() || !nb->dmw_node) {
        return Result<std::shared_ptr<void>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    auto sub = nb->dmw_node->create_subscriber(type, topic, qos);
    if (!sub) return Result<std::shared_ptr<void>>::failure(std::move(sub.error()));

    auto p = std::make_shared<SubscriptionPayload>();
    p->node = nb;
    p->topic_name = std::string(sub.value()->topic_name());
    p->msg_type = type;
    p->dmw_sub = std::move(sub.value());
    p->binding_id = g_next_binding_id.fetch_add(1, std::memory_order_relaxed);

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = p;
    p->entity_backing = eb;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [p](dmw::WaitSet& ws) -> Result<dmw::WaitableRegistration> {
        auto guard = acquire_payload_native(p, &SubscriptionPayload::dmw_sub, "Subscription is closed");
        if (!guard) return Result<dmw::WaitableRegistration>::failure(std::move(guard.error()));
        return ws.add(*guard.value());
    };
    wb->dispatch_fn = [p, fn = std::move(dispatch_fn)]() {
        auto guard = acquire_payload_native(p, &SubscriptionPayload::dmw_sub, "Subscription is closed");
        if (!guard || !fn || !p->node || !p->node->context) return;
        // Reserve max_sample_bytes receive backing before destructive take; backpressure if full.
        auto lease = p->node->context->ledger.reserve(
            0, p->node->context->options.max_sample_bytes, false);
        if (!lease) return;
        fn(*guard.value(),
           AdmissionLeaseAccess::from_lease(p->node->context, std::move(lease.value())));
    };
    nb->register_waitable(wb);

    eb->on_close_async = [p]() -> bool {
        {
            std::lock_guard<std::mutex> lock(p->native_mutex);
            p->closing = true;
        }
        if (p->node) p->node->unregister_waitable(p->binding_id);
        std::unique_ptr<dmw::Subscriber> to_destroy;
        bool completed_sync = true;
        {
            std::lock_guard<std::mutex> lock(p->native_mutex);
            if (p->active_native_ops == 0) {
                to_destroy = std::move(p->dmw_sub);
                completed_sync = true;
            } else {
                p->close_deferred = true;
                completed_sync = false;
            }
        }
        to_destroy.reset();
        return completed_sync;
    };
    return Result<std::shared_ptr<void>>::success(std::move(eb));
}

std::string_view subscription_topic_name(const Entity& entity) noexcept {
    auto eb = EntityAccess::get(entity);
    if (!eb || !eb->payload) return {};
    return std::static_pointer_cast<SubscriptionPayload>(eb->payload)->topic_name;
}

dmw::MessageType subscription_message_type(const Entity& entity) {
    auto eb = EntityAccess::get(entity);
    return *std::static_pointer_cast<SubscriptionPayload>(eb->payload)->msg_type;
}

Result<Qos> subscription_actual_qos(const Entity& entity) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<SubscriptionPayload>(eb->payload) : nullptr;
    auto guard = acquire_payload_native(p, &SubscriptionPayload::dmw_sub, "Subscription is closed");
    if (!guard) return Result<Qos>::failure(std::move(guard.error()));
    return guard.value()->actual_qos();
}

Result<std::size_t> subscription_matched_publisher_count(const Entity& entity) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<SubscriptionPayload>(eb->payload) : nullptr;
    auto guard = acquire_payload_native(p, &SubscriptionPayload::dmw_sub, "Subscription is closed");
    if (!guard) return Result<std::size_t>::failure(std::move(guard.error()));
    return guard.value()->matched_publisher_count();
}

Result<std::shared_ptr<Event>> subscription_create_event(
    const Entity& entity, dmw::EventType type, std::function<void(const dmw::EventInfo&)> cb) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<SubscriptionPayload>(eb->payload) : nullptr;
    auto guard = acquire_payload_native(p, &SubscriptionPayload::dmw_sub, "Subscription is closed");
    if (!guard) return Result<std::shared_ptr<Event>>::failure(std::move(guard.error()));
    auto ev = guard.value()->create_event(type);
    if (!ev) return Result<std::shared_ptr<Event>>::failure(std::move(ev.error()));
    return wrap_dmw_event(p->node, std::move(ev.value()), std::move(cb));
}

// ---------------- Client / Service raw bridge ----------------

Result<std::shared_ptr<void>> node_create_client_backing(
    Node& node, const dmw::ServiceType& type, std::string_view service_name, const Qos& qos,
    RawResponseReaderFn reader_fn) {
    auto nb = NodeAccess::backing(node);
    if (!nb || node.is_closed() || !nb->dmw_node) {
        return Result<std::shared_ptr<void>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    auto cli = nb->dmw_node->create_client(type, service_name, qos);
    if (!cli) return Result<std::shared_ptr<void>>::failure(std::move(cli.error()));

    auto p = std::make_shared<ClientPayload>();
    p->node = nb;
    p->dmw_client = std::move(cli.value());
    p->reader_fn = std::move(reader_fn);
    p->binding_id = g_next_binding_id.fetch_add(1, std::memory_order_relaxed);

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = p;
    p->entity_backing = eb;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [p](dmw::WaitSet& ws) -> Result<dmw::WaitableRegistration> {
        auto guard = acquire_payload_native(p, &ClientPayload::dmw_client, "Client is closed");
        if (!guard) return Result<dmw::WaitableRegistration>::failure(std::move(guard.error()));
        return ws.add(*guard.value());
    };
    wb->dispatch_fn = [p]() {
        auto guard = acquire_payload_native(p, &ClientPayload::dmw_client, "Client is closed");
        if (!guard || !p->reader_fn) return;
        for (int i = 0; i < 32 && !guard.value().is_closing(); ++i) {
            dmw::RequestId rid{};
            std::shared_ptr<const void> resp;
            std::size_t measured_bytes = 0;
            auto taken = p->reader_fn(*guard.value(), rid, resp, measured_bytes);
            if (!taken || !taken.value()) break;

            std::optional<ClientPayload::PendingCall> matched_call;
            bool stage_early = false;
            std::uint64_t snapshot_epoch = 0;
            {
                std::lock_guard<std::mutex> lock(p->mutex);
                if (p->closed_state) break;
                const auto now = std::chrono::steady_clock::now();
                auto it = p->op_by_request_id.find(rid);
                if (it != p->op_by_request_id.end()) {
                    const std::uint64_t op_id = it->second;
                    p->op_by_request_id.erase(it);
                    auto pit = p->pending_by_op.find(op_id);
                    if (pit != p->pending_by_op.end()) {
                        matched_call.emplace(std::move(pit->second));
                        p->pending_by_op.erase(pit);
                    }
                    p->record_tombstone_locked(rid);
                } else if (!p->is_tombstoned_locked(rid, now) &&
                           !p->active_send_epochs.empty() &&
                           p->early_responses.size() < ClientPayload::kMaxEarlyResponses) {
                    stage_early = true;
                    snapshot_epoch = p->next_send_epoch - 1;
                }
            }
            if (matched_call) {
                matched_call->op_reg.unregister();
                matched_call->lease.release();
                if (matched_call->future && matched_call->commit_fn) {
                    matched_call->commit_fn(
                        matched_call->future,
                        Result<std::shared_ptr<const void>>::success(std::move(resp)));
                }
            } else if (stage_early && p->node && p->node->context) {
                auto er_lease = p->node->context->ledger.reserve(0, measured_bytes, false);
                if (er_lease) {
                    std::lock_guard<std::mutex> lock(p->mutex);
                    if (!p->closed_state && !p->active_send_epochs.empty() &&
                        p->early_responses.size() < ClientPayload::kMaxEarlyResponses &&
                        *p->active_send_epochs.begin() <= snapshot_epoch) {
                        p->early_responses.push_back(ClientPayload::EarlyResponse{
                            rid, std::move(resp), snapshot_epoch, std::move(er_lease.value())});
                    }
                }
            }
        }
    };
    nb->register_waitable(wb);

    eb->on_close_async = [p]() -> bool {
        bool pinned_for_interrupt = false;
        dmw::Client* raw_for_interrupt = nullptr;
        {
            std::lock_guard<std::mutex> lock(p->native_mutex);
            p->closing = true;
            if (p->dmw_client) {
                ++p->active_native_ops;
                pinned_for_interrupt = true;
                raw_for_interrupt = p->dmw_client.get();
            }
        }
        if (pinned_for_interrupt && raw_for_interrupt) {
            (void)raw_for_interrupt->interrupt_waits();
        }
        if (p->node) p->node->unregister_waitable(p->binding_id);

        const bool ctx_down = p->node && p->node->context && p->node->context->is_shutdown();
        const Error close_err = ctx_down
            ? Error(ErrorCode::ContextShutdown, "Context shut down before Client response arrived")
            : Error(ErrorCode::ParentDestroyed, "Client closed");

        std::map<std::uint64_t, ClientPayload::PendingCall> to_fail;
        {
            std::lock_guard<std::mutex> lock(p->mutex);
            p->closed_state = true;
            if (!p->close_error) p->close_error = close_err;
            to_fail.swap(p->pending_by_op);
            p->op_by_request_id.clear();
            p->early_responses.clear();
            p->tombstones.clear();
            p->tombstone_index.clear();
        }
        for (auto& [_, call] : to_fail) {
            call.op_reg.unregister();
            call.lease.release();
            if (call.future && call.commit_fn) {
                call.commit_fn(
                    call.future, Result<std::shared_ptr<const void>>::failure(close_err));
            }
        }
        std::unique_ptr<dmw::Client> to_destroy;
        bool completed_sync = true;
        {
            std::lock_guard<std::mutex> lock(p->native_mutex);
            if (pinned_for_interrupt) {
                --p->active_native_ops;
            }
            if (p->active_native_ops == 0) {
                to_destroy = std::move(p->dmw_client);
                completed_sync = true;
            } else {
                p->close_deferred = true;
                completed_sync = false;
            }
        }
        to_destroy.reset();
        return completed_sync;
    };
    return Result<std::shared_ptr<void>>::success(std::move(eb));
}

Result<bool> client_service_is_ready(const Entity& entity) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<ClientPayload>(eb->payload) : nullptr;
    auto guard = acquire_payload_native(p, &ClientPayload::dmw_client, "Client is closed");
    if (!guard) return Result<bool>::failure(std::move(guard.error()));
    return guard.value()->service_is_available();
}

Result<bool> client_wait_for_service(const Entity& entity, WaitTimeout timeout) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<ClientPayload>(eb->payload) : nullptr;
    auto guard = acquire_payload_native(p, &ClientPayload::dmw_client, "Client is closed");
    if (!guard) return Result<bool>::failure(std::move(guard.error()));
    auto token = guard.value()->prepare_availability_wait();
    if (!token) return Result<bool>::failure(std::move(token.error()));
    if (guard.value().is_closing()) {
        return Result<bool>::failure(Error(ErrorCode::ParentDestroyed, "Client is closed"));
    }
    auto res = guard.value()->wait_for_service(timeout, token.value());
    if (!res && res.error().code() == ErrorCode::Interrupted && guard.value().is_closing()) {
        return Result<bool>::failure(
            Error(ErrorCode::ParentDestroyed, "Client closed during wait_for_service"));
    }
    return res;
}

Result<AdmissionLeaseHandle> client_admit_call(
    const Entity& entity, std::size_t measured_request_bytes) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<ClientPayload>(eb->payload) : nullptr;
    if (!p || !p->node || !p->node->context) {
        return Result<AdmissionLeaseHandle>::failure(
            Error(ErrorCode::ParentDestroyed, "Client is closed"));
    }
    if (p->node->context->is_shutdown()) {
        return Result<AdmissionLeaseHandle>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    {
        std::lock_guard<std::mutex> lock(p->native_mutex);
        if (p->closing || !p->dmw_client) {
            return Result<AdmissionLeaseHandle>::failure(
                Error(ErrorCode::ParentDestroyed, "Client is closed"));
        }
    }
    auto exec = attached_executor_of(p->node);
    if (!exec) {
        return Result<AdmissionLeaseHandle>::failure(Error(
            ErrorCode::InvalidState,
            "Node must be attached to an active Executor before Client::call_async"));
    }
    if (!exec->is_accepting_work()) {
        if (p->node->context->is_shutdown()) {
            return Result<AdmissionLeaseHandle>::failure(
                Error(ErrorCode::ContextShutdown, "Context is shut down"));
        }
        return Result<AdmissionLeaseHandle>::failure(
            Error(ErrorCode::InvalidState, "Executor is stopping or stopped"));
    }
    {
        std::lock_guard<std::mutex> lock(p->mutex);
        if (p->closed_state) {
            return Result<AdmissionLeaseHandle>::failure(
                p->close_error.value_or(Error(ErrorCode::ParentDestroyed, "Client is closed")));
        }
        if (p->pending_by_op.size() >= p->node->context->options.max_pending_operations_per_entity) {
            return Result<AdmissionLeaseHandle>::failure(
                Error(ErrorCode::ResourceExhausted, "Client per-entity pending limit reached"));
        }
    }
    // Prepay 1 op + request snapshot bytes + prepaid response backing (max_sample_bytes).
    // Request snapshot bytes are returned immediately after synchronous write_request completes.
    auto lease = p->node->context->ledger.reserve_pair(
        1, measured_request_bytes, p->node->context->options.max_sample_bytes, false);
    if (!lease) return Result<AdmissionLeaseHandle>::failure(std::move(lease.error()));
    return Result<AdmissionLeaseHandle>::success(
        AdmissionLeaseAccess::from_lease(p->node->context, std::move(lease.value())));
}

Result<void> client_send_async_raw(
    const Entity& entity,
    const void* request_ptr,
    AdmissionLeaseHandle reservation,
    WaitTimeout operation_timeout,
    std::shared_ptr<FutureStateBase> future_state,
    RawResponseCommitFn commit_fn) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<ClientPayload>(eb->payload) : nullptr;
    auto guard = acquire_payload_native(p, &ClientPayload::dmw_client, "Client is closed");
    if (!guard) return Result<void>::failure(std::move(guard.error()));

    auto exec = attached_executor_of(p->node);
    if (!exec) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidState,
            "Node must be attached to an active Executor before Client::call_async"));
    }

    std::uint64_t op_id = 0;
    {
        std::lock_guard<std::mutex> lock(p->mutex);
        if (p->closed_state) {
            return Result<void>::failure(
                p->close_error.value_or(Error(ErrorCode::ParentDestroyed, "Client is closed")));
        }
        if (p->pending_by_op.size() >= p->node->context->options.max_pending_operations_per_entity) {
            return Result<void>::failure(
                Error(ErrorCode::ResourceExhausted, "Client per-entity pending limit reached"));
        }
        op_id = p->next_op_id++;
    }

    auto take_call = [weak_p = std::weak_ptr<ClientPayload>(p), op_id](
                         bool record_tombstone) -> std::optional<ClientPayload::PendingCall> {
        auto cp = weak_p.lock();
        if (!cp) return std::nullopt;
        std::lock_guard<std::mutex> lock(cp->mutex);
        auto it = cp->pending_by_op.find(op_id);
        if (it == cp->pending_by_op.end()) return std::nullopt;
        ClientPayload::PendingCall call = std::move(it->second);
        if (call.has_request_id) {
            cp->op_by_request_id.erase(call.request_id);
            if (record_tombstone) cp->record_tombstone_locked(call.request_id);
        }
        cp->pending_by_op.erase(it);
        return call;
    };

    auto hook_id = exec->try_register_stop_hook([take_call](Error stop_err) {
        if (auto call = take_call(true)) {
            call->op_reg.unregister();
            call->lease.release();
            if (call->future && call->commit_fn) {
                call->commit_fn(
                    call->future,
                    Result<std::shared_ptr<const void>>::failure(std::move(stop_err)));
            }
        }
    });
    if (!hook_id) {
        return Result<void>::failure(std::move(hook_id.error()));
    }
    auto op_reg = ActionNativeGuardAccess::make_op_reg(exec, hook_id.value(), p->node);

    future_state->set_owner(
        p->node->context, exec,
        [weak_exec = std::weak_ptr<ExecutorBacking>(exec)]() {
            if (auto e = weak_exec.lock()) (void)e->wake();
        },
        [weak_exec = std::weak_ptr<ExecutorBacking>(exec)](std::function<void()> cb) {
            auto e = weak_exec.lock();
            if (!e) {
                return Result<void>::failure(
                    Error(ErrorCode::InvalidState, "Executor no longer exists"));
            }
            return e->post_control_checked(std::move(cb));
        },
        [take_call]() {
            if (auto call = take_call(true)) {
                call->op_reg.unregister();
                call->lease.release();
            }
        });

    if (operation_timeout.kind() != WaitTimeout::Kind::Infinite) {
        op_reg.schedule_deadline(operation_timeout, [take_call]() {
            if (auto call = take_call(true)) {
                call->op_reg.unregister();
                call->lease.release();
                if (call->future && call->commit_fn) {
                    call->commit_fn(
                        call->future,
                        Result<std::shared_ptr<const void>>::failure(
                            Error(ErrorCode::Timeout, "Service call_async operation timed out")));
                }
            }
        });
    }

    auto lease = AdmissionLeaseAccess::take_lease(reservation);
    std::uint64_t send_epoch = 0;
    {
        std::lock_guard<std::mutex> lock(p->mutex);
        if (p->closed_state) {
            return Result<void>::failure(
                p->close_error.value_or(Error(ErrorCode::ParentDestroyed, "Client is closed")));
        }
        send_epoch = p->next_send_epoch++;
        p->active_send_epochs.insert(send_epoch);
        p->pending_by_op.emplace(
            op_id, ClientPayload::PendingCall{op_id, future_state, commit_fn, std::move(lease),
                                              std::move(op_reg), false, {}});
    }

    auto sent = guard.value()->write_request(request_ptr);

    std::optional<ClientPayload::PendingCall> failed_call;
    std::optional<ClientPayload::PendingCall> matched_call;
    std::shared_ptr<const void> early_match;
    const std::size_t response_backing = p->node->context->options.max_sample_bytes;
    {
        std::lock_guard<std::mutex> lock(p->mutex);
        p->active_send_epochs.erase(send_epoch);
        auto it = p->pending_by_op.find(op_id);
        if (!sent) {
            if (it != p->pending_by_op.end()) {
                failed_call.emplace(std::move(it->second));
                p->pending_by_op.erase(it);
            }
            p->prune_early_responses_locked();
        } else if (it != p->pending_by_op.end()) {
            // Release caller request snapshot bytes immediately; keep prepaid response backing.
            it->second.lease.shrink_bytes(response_backing);
            const dmw::RequestId rid = sent.value();
            for (auto eit = p->early_responses.begin(); eit != p->early_responses.end(); ++eit) {
                if (eit->request_id == rid && send_epoch <= eit->max_candidate_epoch) {
                    early_match = std::move(eit->response);
                    p->early_responses.erase(eit);
                    matched_call.emplace(std::move(it->second));
                    p->pending_by_op.erase(it);
                    p->record_tombstone_locked(rid);
                    break;
                }
            }
            if (!matched_call) {
                it->second.has_request_id = true;
                it->second.request_id = rid;
                p->op_by_request_id[rid] = op_id;
            }
            p->prune_early_responses_locked();
        } else {
            p->prune_early_responses_locked();
        }
    }

    guard.value().release();

    if (!sent) {
        if (failed_call) {
            failed_call->op_reg.unregister();
            failed_call->lease.release();
        }
        return Result<void>::failure(std::move(sent.error()));
    }
    if (matched_call) {
        matched_call->op_reg.unregister();
        matched_call->lease.release();
        if (matched_call->future && matched_call->commit_fn) {
            matched_call->commit_fn(
                matched_call->future,
                Result<std::shared_ptr<const void>>::success(std::move(early_match)));
        }
    }
    (void)exec->wake();
    return Result<void>::success();
}

Result<std::shared_ptr<void>> node_create_service_backing(
    Node& node, const dmw::ServiceType& type, std::string_view service_name, const Qos& qos,
    const dmw::ServerOptions& options, RawServerDispatchFn dispatch_fn) {
    auto nb = NodeAccess::backing(node);
    if (!nb || node.is_closed() || !nb->dmw_node) {
        return Result<std::shared_ptr<void>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    auto srv = nb->dmw_node->create_server(type, service_name, qos, options);
    if (!srv) return Result<std::shared_ptr<void>>::failure(std::move(srv.error()));

    auto p = std::make_shared<ServicePayload>();
    p->node = nb;
    p->dmw_server = std::move(srv.value());
    p->binding_id = g_next_binding_id.fetch_add(1, std::memory_order_relaxed);

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = p;
    p->entity_backing = eb;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [p](dmw::WaitSet& ws) -> Result<dmw::WaitableRegistration> {
        auto guard = acquire_service_guard(p);
        if (!guard) return Result<dmw::WaitableRegistration>::failure(std::move(guard.error()));
        return ws.add(*guard.value());
    };
    wb->dispatch_fn = [p, fn = std::move(dispatch_fn)]() {
        auto guard = acquire_service_guard(p);
        if (!guard || !fn || !p->node || !p->node->context) return;
        // Jointly reserve Executor ordinary protocol ticket + Context ordinary receive storage.
        auto exec = attached_executor_of(p->node);
        std::optional<ExecutorBacking::ProtocolWorkTicket> ticket;
        if (exec) {
            auto t = exec->reserve_protocol_ticket(AdmissionLedger::WorkClass::Ordinary);
            if (!t) return;
            ticket.emplace(std::move(t.value()));
        }
        auto lease = p->node->context->ledger.reserve(
            1, p->node->context->options.max_sample_bytes, false);
        if (!lease) return;
        fn(*guard.value(),
           AdmissionLeaseAccess::from_lease(p->node->context, std::move(lease.value())));
    };
    nb->register_waitable(wb);

    eb->on_close_async = [p]() -> bool {
        {
            std::lock_guard<std::mutex> lock(p->native_mutex);
            p->closing = true;
        }
        if (p->node) p->node->unregister_waitable(p->binding_id);
        std::unique_ptr<dmw::Server> to_destroy;
        bool completed_sync = true;
        {
            std::lock_guard<std::mutex> lock(p->native_mutex);
            if (p->active_native_ops == 0) {
                to_destroy = std::move(p->dmw_server);
                completed_sync = true;
            } else {
                p->close_deferred = true;
                completed_sync = false;
            }
        }
        to_destroy.reset();
        return completed_sync;
    };
    return Result<std::shared_ptr<void>>::success(std::move(eb));
}

Result<ServiceNativeGuard> service_acquire_native(const Entity& entity) {
    auto eb = EntityAccess::get(entity);
    if (!eb) {
        return Result<ServiceNativeGuard>::failure(
            Error(ErrorCode::ParentDestroyed, "Service is closed"));
    }
    auto p = std::static_pointer_cast<ServicePayload>(eb->payload);
    return acquire_service_guard(p);
}

void server_schedule_retry(
    const Entity& entity, std::chrono::steady_clock::time_point due, std::function<void()> work) {
    auto eb = EntityAccess::get(entity);
    auto p = eb ? std::static_pointer_cast<ServicePayload>(eb->payload) : nullptr;
    if (!p || !p->node) return;
    if (auto exec = attached_executor_of(p->node)) {
        exec->schedule_deadline(due, std::move(work));
    }
}

// ---------------- Action Client / Server raw bridge ----------------

namespace {

Result<ActionClientNativeGuard> acquire_action_client_guard(
    const std::shared_ptr<ActionClientPayload>& p) {
    if (!p || !p->node || !p->node->context) {
        return Result<ActionClientNativeGuard>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
    }
    if (p->node->context->is_shutdown()) {
        return Result<ActionClientNativeGuard>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    std::lock_guard<std::mutex> lock(p->native_mutex);
    if (p->closing || !p->dmw_client) {
        return Result<ActionClientNativeGuard>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
    }
    ++p->active_native_ops;
    return Result<ActionClientNativeGuard>::success(
        ActionNativeGuardAccess::make_client_guard(p, p->dmw_client.get()));
}

Result<ActionServerNativeGuard> acquire_action_server_guard(
    const std::shared_ptr<ActionServerPayload>& p) {
    if (!p || !p->node || !p->node->context) {
        return Result<ActionServerNativeGuard>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionServer is closed"));
    }
    if (p->node->context->is_shutdown()) {
        return Result<ActionServerNativeGuard>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    std::lock_guard<std::mutex> lock(p->native_mutex);
    if (p->closing || !p->dmw_server) {
        return Result<ActionServerNativeGuard>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionServer is closed"));
    }
    ++p->active_native_ops;
    return Result<ActionServerNativeGuard>::success(
        ActionNativeGuardAccess::make_server_guard(p, p->dmw_server.get()));
}

}  // namespace

ActionClientNativeGuard::~ActionClientNativeGuard() noexcept {
    release();
}

ActionClientNativeGuard::ActionClientNativeGuard(ActionClientNativeGuard&& other) noexcept
: payload_(std::move(other.payload_)), raw_(std::exchange(other.raw_, nullptr)) {}

ActionClientNativeGuard& ActionClientNativeGuard::operator=(
    ActionClientNativeGuard&& other) noexcept {
    if (this != &other) {
        release();
        payload_ = std::move(other.payload_);
        raw_ = std::exchange(other.raw_, nullptr);
    }
    return *this;
}

bool ActionClientNativeGuard::is_closing() const noexcept {
    if (!payload_) return true;
    auto p = std::static_pointer_cast<ActionClientPayload>(payload_);
    std::lock_guard<std::mutex> lock(p->native_mutex);
    return p->closing || !p->dmw_client;
}

void ActionClientNativeGuard::release() noexcept {
    if (!payload_) return;
    std::shared_ptr<void> owned = std::move(payload_);
    auto p = std::static_pointer_cast<ActionClientPayload>(owned);
    raw_ = nullptr;
    std::unique_ptr<dmw::ActionClient> to_destroy;
    std::shared_ptr<EntityBacking> eb;
    {
        std::lock_guard<std::mutex> lock(p->native_mutex);
        --p->active_native_ops;
        if (p->active_native_ops == 0 && p->close_deferred) {
            to_destroy = std::move(p->dmw_client);
            eb = p->entity_backing.lock();
        }
    }
    to_destroy.reset();
    if (eb) {
        eb->finish_close(std::nullopt);
    }
}

ActionServerNativeGuard::~ActionServerNativeGuard() noexcept {
    release();
}

ActionServerNativeGuard::ActionServerNativeGuard(ActionServerNativeGuard&& other) noexcept
: payload_(std::move(other.payload_)), raw_(std::exchange(other.raw_, nullptr)) {}

ActionServerNativeGuard& ActionServerNativeGuard::operator=(
    ActionServerNativeGuard&& other) noexcept {
    if (this != &other) {
        release();
        payload_ = std::move(other.payload_);
        raw_ = std::exchange(other.raw_, nullptr);
    }
    return *this;
}

bool ActionServerNativeGuard::is_closing() const noexcept {
    if (!payload_) return true;
    auto p = std::static_pointer_cast<ActionServerPayload>(payload_);
    std::lock_guard<std::mutex> lock(p->native_mutex);
    return p->closing || !p->dmw_server;
}

void ActionServerNativeGuard::release() noexcept {
    if (!payload_) return;
    std::shared_ptr<void> owned = std::move(payload_);
    auto p = std::static_pointer_cast<ActionServerPayload>(owned);
    raw_ = nullptr;
    std::unique_ptr<dmw::ActionServer> to_destroy;
    std::function<void(dmw::ActionServer&)> cleanup;
    AdmissionLedger::Lease lease;
    std::shared_ptr<EntityBacking> eb;
    {
        std::lock_guard<std::mutex> lock(p->native_mutex);
        --p->active_native_ops;
        if (p->active_native_ops == 0 && p->close_deferred) {
            to_destroy = std::move(p->dmw_server);
            cleanup = std::move(p->on_close_cleanup);
            lease = std::move(p->cancel_slot_lease);
            eb = p->entity_backing.lock();
        }
    }
    if (cleanup && to_destroy) {
        try {
            cleanup(*to_destroy);
        } catch (...) {
        }
    }
    to_destroy.reset();
    lease.release();
    if (eb) {
        eb->finish_close(std::nullopt);
    }
}

ExecutorOpRegistration::~ExecutorOpRegistration() noexcept {
    unregister();
}

ExecutorOpRegistration::ExecutorOpRegistration(ExecutorOpRegistration&& other) noexcept
: exec_backing_(std::move(other.exec_backing_)),
  node_backing_(std::move(other.node_backing_)),
  stop_hook_id_(std::exchange(other.stop_hook_id_, 0)),
  deadline_seq_(std::exchange(other.deadline_seq_, 0)),
  counts_active_work_(std::exchange(other.counts_active_work_, false)) {}

ExecutorOpRegistration& ExecutorOpRegistration::operator=(
    ExecutorOpRegistration&& other) noexcept {
    if (this != &other) {
        unregister();
        exec_backing_ = std::move(other.exec_backing_);
        node_backing_ = std::move(other.node_backing_);
        stop_hook_id_ = std::exchange(other.stop_hook_id_, 0);
        deadline_seq_ = std::exchange(other.deadline_seq_, 0);
        counts_active_work_ = std::exchange(other.counts_active_work_, false);
    }
    return *this;
}

void ExecutorOpRegistration::schedule_deadline(
    WaitTimeout timeout, std::function<void()> on_timeout) {
    if (timeout.kind() == WaitTimeout::Kind::Infinite || !on_timeout) return;
    auto exec = std::static_pointer_cast<ExecutorBacking>(exec_backing_.lock());
    if (!exec) return;
    if (deadline_seq_ != 0) {
        exec->cancel_deadline(deadline_seq_);
        deadline_seq_ = 0;
    }
    const auto due = (timeout.kind() == WaitTimeout::Kind::Poll)
                         ? std::chrono::steady_clock::now()
                         : (std::chrono::steady_clock::now() + timeout.duration());
    deadline_seq_ = exec->schedule_deadline(due, std::move(on_timeout));
}

void ExecutorOpRegistration::wake() noexcept {
    if (auto exec = std::static_pointer_cast<ExecutorBacking>(exec_backing_.lock())) {
        (void)exec->wake();
    }
}

void ExecutorOpRegistration::unregister() noexcept {
    const auto hook_id = std::exchange(stop_hook_id_, 0);
    const auto deadline_seq = std::exchange(deadline_seq_, 0);
    const bool dec_work = std::exchange(counts_active_work_, false);
    if (dec_work) {
        if (auto nb = std::static_pointer_cast<NodeBacking>(node_backing_.lock())) {
            nb->active_work_count.fetch_sub(1, std::memory_order_acq_rel);
        }
    }
    node_backing_.reset();
    if (hook_id == 0 && deadline_seq == 0) {
        exec_backing_.reset();
        return;
    }
    if (auto exec = std::static_pointer_cast<ExecutorBacking>(exec_backing_.lock())) {
        if (hook_id != 0) exec->unregister_stop_hook(hook_id);
        if (deadline_seq != 0) exec->cancel_deadline(deadline_seq);
    }
    exec_backing_.reset();
}

Result<std::shared_ptr<void>> node_create_action_client_backing(
    Node& node, const dmw::ActionType& type, std::string_view action_name,
    const dmw::ActionClientOptions& options,
    std::function<void(dmw::ActionClient&)> dispatch_fn,
    std::function<void(Error)> on_close_fail_pending) {
    auto nb = NodeAccess::backing(node);
    if (!nb || node.is_closed() || !nb->dmw_node) {
        return Result<std::shared_ptr<void>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    auto ac = nb->dmw_node->create_action_client(type, action_name, options);
    if (!ac) return Result<std::shared_ptr<void>>::failure(std::move(ac.error()));

    auto p = std::make_shared<ActionClientPayload>();
    p->node = nb;
    p->dmw_client = std::move(ac.value());
    p->binding_id = g_next_binding_id.fetch_add(1, std::memory_order_relaxed);
    p->on_close_fail_pending = std::move(on_close_fail_pending);

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = p;
    p->entity_backing = eb;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [p](dmw::WaitSet& ws) -> Result<dmw::WaitableRegistration> {
        auto guard = acquire_action_client_guard(p);
        if (!guard) {
            return Result<dmw::WaitableRegistration>::failure(std::move(guard.error()));
        }
        return ws.add(*guard.value());
    };
    wb->dispatch_fn = [p, fn = std::move(dispatch_fn)]() {
        auto guard = acquire_action_client_guard(p);
        if (guard && fn) fn(*guard.value());
    };
    nb->register_waitable(wb);

    eb->on_close_async = [p]() -> bool {
        std::function<void(Error)> fail_pending;
        bool pinned_for_interrupt = false;
        dmw::ActionClient* raw_for_interrupt = nullptr;
        {
            std::lock_guard<std::mutex> lock(p->native_mutex);
            p->closing = true;
            fail_pending = std::move(p->on_close_fail_pending);
            if (p->dmw_client) {
                ++p->active_native_ops;
                pinned_for_interrupt = true;
                raw_for_interrupt = p->dmw_client.get();
            }
        }
        if (pinned_for_interrupt && raw_for_interrupt) {
            (void)raw_for_interrupt->interrupt_waits();
        }
        if (p->node) p->node->unregister_waitable(p->binding_id);
        if (fail_pending) {
            const bool ctx_down = p->node && p->node->context && p->node->context->is_shutdown();
            const Error err = ctx_down
                ? Error(ErrorCode::ContextShutdown,
                        "Context shut down before ActionClient operation completed")
                : Error(ErrorCode::ParentDestroyed,
                        "ActionClient closed before operation completed");
            try {
                fail_pending(err);
            } catch (...) {
            }
        }
        std::unique_ptr<dmw::ActionClient> to_destroy;
        bool completed_sync = true;
        {
            std::lock_guard<std::mutex> lock(p->native_mutex);
            if (pinned_for_interrupt) {
                --p->active_native_ops;
            }
            if (p->active_native_ops == 0) {
                to_destroy = std::move(p->dmw_client);
                completed_sync = true;
            } else {
                p->close_deferred = true;
                completed_sync = false;
            }
        }
        to_destroy.reset();
        return completed_sync;
    };
    return Result<std::shared_ptr<void>>::success(std::move(eb));
}

Result<bool> action_client_wait_for_server(const Entity& entity, WaitTimeout timeout) {
    auto guard = action_client_acquire_native(entity);
    if (!guard) {
        return Result<bool>::failure(std::move(guard.error()));
    }
    auto token = guard.value()->prepare_availability_wait();
    if (!token) return Result<bool>::failure(std::move(token.error()));
    if (guard.value().is_closing()) {
        return Result<bool>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
    }
    auto res = guard.value()->wait_for_server(timeout, token.value());
    if (!res && res.error().code() == ErrorCode::Interrupted && guard.value().is_closing()) {
        return Result<bool>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionClient closed during wait_for_server"));
    }
    return res;
}

Result<void> action_client_check_admissible(const Entity& entity) {
    auto eb = EntityAccess::get(entity);
    if (!eb) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
    }
    auto p = std::static_pointer_cast<ActionClientPayload>(eb->payload);
    if (!p || !p->node || !p->node->context) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
    }
    if (p->node->context->is_shutdown()) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    {
        std::lock_guard<std::mutex> lock(p->native_mutex);
        if (p->closing || !p->dmw_client) {
            return Result<void>::failure(
                Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
        }
    }
    auto exec = attached_executor_of(p->node);
    if (!exec) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidState, "Node must be attached to an active Executor"));
    }
    if (!exec->is_accepting_work()) {
        if (p->node->context->is_shutdown()) {
            return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
        }
        return Result<void>::failure(
            Error(ErrorCode::InvalidState, "Executor is stopping or stopped"));
    }
    return Result<void>::success();
}

Result<AdmissionLeaseHandle> action_client_admit_op(
    const Entity& entity, std::size_t measured_request_bytes, bool is_control,
    std::size_t current_pending_count) {
    auto eb = EntityAccess::get(entity);
    if (!eb) {
        return Result<AdmissionLeaseHandle>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
    }
    auto p = std::static_pointer_cast<ActionClientPayload>(eb->payload);
    if (!p || !p->node || !p->node->context) {
        return Result<AdmissionLeaseHandle>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
    }
    if (p->node->context->is_shutdown()) {
        return Result<AdmissionLeaseHandle>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    {
        std::lock_guard<std::mutex> lock(p->native_mutex);
        if (p->closing || !p->dmw_client) {
            return Result<AdmissionLeaseHandle>::failure(
                Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
        }
    }
    auto exec = attached_executor_of(p->node);
    if (!exec) {
        return Result<AdmissionLeaseHandle>::failure(
            Error(ErrorCode::InvalidState, "Node must be attached to an active Executor"));
    }
    if (!exec->is_accepting_work()) {
        if (p->node->context->is_shutdown()) {
            return Result<AdmissionLeaseHandle>::failure(
                Error(ErrorCode::ContextShutdown, "Context is shut down"));
        }
        return Result<AdmissionLeaseHandle>::failure(
            Error(ErrorCode::InvalidState, "Executor is stopping or stopped"));
    }
    if (!is_control &&
        current_pending_count >= p->node->context->options.max_pending_operations_per_entity) {
        return Result<AdmissionLeaseHandle>::failure(
            Error(ErrorCode::ResourceExhausted, "ActionClient per-entity pending limit reached"));
    }
    const std::size_t resp_backing = is_control
        ? p->node->context->options.max_control_sample_bytes
        : p->node->context->options.max_sample_bytes;
    auto lease = p->node->context->ledger.reserve_pair(
        1, measured_request_bytes, resp_backing, is_control);
    if (!lease) {
        return Result<AdmissionLeaseHandle>::failure(std::move(lease.error()));
    }
    return Result<AdmissionLeaseHandle>::success(
        AdmissionLeaseAccess::from_lease(p->node->context, std::move(lease.value())));
}

std::size_t action_client_response_backing_bytes(
    const Entity& entity, bool is_control) noexcept {
    auto eb = EntityAccess::get(entity);
    if (!eb || !eb->payload) return 0;
    auto p = std::static_pointer_cast<ActionClientPayload>(eb->payload);
    if (!p || !p->node || !p->node->context) return 0;
    return is_control ? p->node->context->options.max_control_sample_bytes
                      : p->node->context->options.max_sample_bytes;
}

Result<ActionClientNativeGuard> action_client_acquire_native(const Entity& entity) {
    auto eb = EntityAccess::get(entity);
    if (!eb) {
        return Result<ActionClientNativeGuard>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
    }
    auto p = std::static_pointer_cast<ActionClientPayload>(eb->payload);
    return acquire_action_client_guard(p);
}

Result<ExecutorOpRegistration> action_client_prepare_op(
    const Entity& entity,
    const std::shared_ptr<FutureStateBase>& state,
    std::function<void()> on_cancel,
    std::function<void(Error)> on_executor_stop) {
    auto eb = EntityAccess::get(entity);
    if (!eb) {
        return Result<ExecutorOpRegistration>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
    }
    auto p = std::static_pointer_cast<ActionClientPayload>(eb->payload);
    if (!p || !p->node || !p->node->context) {
        return Result<ExecutorOpRegistration>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
    }
    if (p->node->context->is_shutdown()) {
        return Result<ExecutorOpRegistration>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    {
        std::lock_guard<std::mutex> lock(p->native_mutex);
        if (p->closing || !p->dmw_client) {
            return Result<ExecutorOpRegistration>::failure(
                Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
        }
    }
    auto exec = attached_executor_of(p->node);
    if (!exec) {
        return Result<ExecutorOpRegistration>::failure(
            Error(ErrorCode::InvalidState, "Node must be attached to an Executor"));
    }
    auto hook_id = exec->try_register_stop_hook(std::move(on_executor_stop));
    if (!hook_id) {
        return Result<ExecutorOpRegistration>::failure(std::move(hook_id.error()));
    }
    state->set_owner(
        p->node->context, exec,
        [weak_exec = std::weak_ptr<ExecutorBacking>(exec)]() {
            if (auto e = weak_exec.lock()) (void)e->wake();
        },
        [weak_exec = std::weak_ptr<ExecutorBacking>(exec)](std::function<void()> cb) {
            auto e = weak_exec.lock();
            if (!e) {
                return Result<void>::failure(Error(ErrorCode::InvalidState, "Executor gone"));
            }
            return e->post_control_checked(std::move(cb));
        },
        std::move(on_cancel));
    return Result<ExecutorOpRegistration>::success(
        ActionNativeGuardAccess::make_op_reg(exec, hook_id.value(), p->node));
}

void entity_wake_executor(const Entity& entity) noexcept {
    auto eb = EntityAccess::get(entity);
    if (!eb || !eb->payload) return;
    auto p = std::static_pointer_cast<ActionClientPayload>(eb->payload);
    if (!p || !p->node) return;
    if (auto exec = attached_executor_of(p->node)) (void)exec->wake();
}

Result<std::shared_ptr<void>> node_create_action_server_backing(
    Node& node, const dmw::ActionType& type, std::string_view action_name,
    const dmw::ActionServerOptions& options,
    std::function<void(dmw::ActionServer&)> dispatch_fn,
    std::function<void(dmw::ActionServer&)> on_close_cleanup) {
    auto nb = NodeAccess::backing(node);
    if (!nb || node.is_closed() || !nb->dmw_node || !nb->context) {
        return Result<std::shared_ptr<void>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    // Validate worst-case Cancel/Status envelope for max_goal_records against
    // max_control_sample_bytes before reserving native or ledger resources (DCLCPP §3.4).
    constexpr std::size_t kWorstCaseGoalRecordEnvelopeBytes = 32;
    const std::size_t max_ctrl = nb->context->options.max_control_sample_bytes;
    if (options.max_goal_records == 0 ||
        options.max_goal_records > max_ctrl / kWorstCaseGoalRecordEnvelopeBytes) {
        return Result<std::shared_ptr<void>>::failure(Error(
            ErrorCode::InvalidArgument,
            "ActionServer max_goal_records worst-case Cancel/Status envelope exceeds max_control_sample_bytes"));
    }
    auto cancel_lease = nb->context->ledger.reserve_cancel_server_slot();
    if (!cancel_lease) {
        return Result<std::shared_ptr<void>>::failure(std::move(cancel_lease.error()));
    }
    auto as = nb->dmw_node->create_action_server(type, action_name, options);
    if (!as) return Result<std::shared_ptr<void>>::failure(std::move(as.error()));

    auto p = std::make_shared<ActionServerPayload>();
    p->node = nb;
    p->dmw_server = std::move(as.value());
    p->cancel_slot_lease = std::move(cancel_lease.value());
    p->binding_id = g_next_binding_id.fetch_add(1, std::memory_order_relaxed);
    p->on_close_cleanup = std::move(on_close_cleanup);

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = p;
    p->entity_backing = eb;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->is_action_server = true;
    wb->attach_fn = [p](dmw::WaitSet& ws) -> Result<dmw::WaitableRegistration> {
        auto guard = acquire_action_server_guard(p);
        if (!guard) {
            return Result<dmw::WaitableRegistration>::failure(std::move(guard.error()));
        }
        return ws.add(*guard.value());
    };
    wb->dispatch_fn = [p, fn = std::move(dispatch_fn)]() {
        auto guard = acquire_action_server_guard(p);
        if (guard && fn) fn(*guard.value());
    };
    nb->register_waitable(wb);

    eb->on_close_async = [p]() -> bool {
        {
            std::lock_guard<std::mutex> lock(p->native_mutex);
            p->closing = true;
        }
        if (p->node) p->node->unregister_waitable(p->binding_id);
        std::unique_ptr<dmw::ActionServer> to_destroy;
        std::function<void(dmw::ActionServer&)> cleanup;
        AdmissionLedger::Lease lease;
        bool completed_sync = true;
        {
            std::lock_guard<std::mutex> lock(p->native_mutex);
            if (p->active_native_ops == 0) {
                to_destroy = std::move(p->dmw_server);
                cleanup = std::move(p->on_close_cleanup);
                lease = std::move(p->cancel_slot_lease);
                completed_sync = true;
            } else {
                p->close_deferred = true;
                completed_sync = false;
            }
        }
        if (cleanup && to_destroy) {
            try {
                cleanup(*to_destroy);
            } catch (...) {
            }
        }
        to_destroy.reset();
        lease.release();
        return completed_sync;
    };
    return Result<std::shared_ptr<void>>::success(std::move(eb));
}

Result<ActionServerNativeGuard> action_server_acquire_native(const Entity& entity) {
    auto eb = EntityAccess::get(entity);
    if (!eb) {
        return Result<ActionServerNativeGuard>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionServer is closed"));
    }
    auto p = std::static_pointer_cast<ActionServerPayload>(eb->payload);
    return acquire_action_server_guard(p);
}

Result<GoalStorageLeaseHandle> action_server_reserve_goal_storage(
    const Entity& entity, std::size_t bytes) {
    auto eb = EntityAccess::get(entity);
    if (!eb) {
        return Result<GoalStorageLeaseHandle>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionServer is closed"));
    }
    auto p = std::static_pointer_cast<ActionServerPayload>(eb->payload);
    if (!p || !p->node || !p->node->context) {
        return Result<GoalStorageLeaseHandle>::failure(
            Error(ErrorCode::ParentDestroyed, "ActionServer is closed"));
    }
    auto lease = p->node->context->goal_storage.reserve(p->binding_id, bytes);
    if (!lease) {
        return Result<GoalStorageLeaseHandle>::failure(std::move(lease.error()));
    }
    return Result<GoalStorageLeaseHandle>::success(
        GoalStorageLeaseAccess::from_lease(p->node->context, std::move(lease.value())));
}

bool entity_is_on_owner_thread(const Entity& entity) noexcept {
    auto p = payload_of<ActionServerPayload>(entity);
    if (!p || !p->node) return false;
    auto exec = attached_executor_of(p->node);
    if (!exec) return false;
    return ActiveSpinScope::is_in_executor_spin(exec.get());
}

Result<void> entity_post_to_owner(const Entity& entity, std::function<void()> work) {
    auto p = payload_of<ActionServerPayload>(entity);
    if (!p || !p->node) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "ActionServer is closed"));
    }
    auto exec = attached_executor_of(p->node);
    if (!exec) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidState, "ActionServer Node is not attached to an Executor"));
    }
    return exec->post(std::move(work));
}

}  // namespace api_private

}  // namespace dclcpp
