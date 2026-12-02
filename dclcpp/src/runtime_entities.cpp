#include "internal.hpp"

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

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
    std::unique_ptr<dmw::Publisher> dmw_pub;
    std::string topic_name;
    std::optional<dmw::MessageType> msg_type;
};

struct SubscriptionPayload {
    std::shared_ptr<NodeBacking> node;
    std::unique_ptr<dmw::Subscriber> dmw_sub;
    std::string topic_name;
    std::optional<dmw::MessageType> msg_type;
    std::uint64_t binding_id{0};
};

struct GenericPubPayload {
    std::shared_ptr<NodeBacking> node;
    std::unique_ptr<dmw::GenericPublisher> dmw_pub;
};

struct GenericSubPayload {
    std::shared_ptr<NodeBacking> node;
    std::unique_ptr<dmw::GenericSubscriber> dmw_sub;
    std::uint64_t binding_id{0};
};

struct ClientPayload {
    struct PendingCall {
        std::uint64_t op_id{0};
        std::shared_ptr<api_private::FutureStateBase> future;
        api_private::RawResponseCommitFn commit_fn;
        AdmissionLedger::Lease lease;
        bool has_request_id{false};
        dmw::RequestId request_id{};
    };

    struct EarlyResponse {
        dmw::RequestId request_id{};
        std::shared_ptr<const void> response;
    };

    std::shared_ptr<NodeBacking> node;
    std::unique_ptr<dmw::Client> dmw_client;
    api_private::RawResponseReaderFn reader_fn;
    std::uint64_t binding_id{0};

    std::mutex mutex;
    std::uint64_t next_op_id{1};
    std::size_t inflight_sends{0};
    std::map<std::uint64_t, PendingCall> pending_by_op;
    std::unordered_map<dmw::RequestId, std::uint64_t, dmw::RequestIdHash> op_by_request_id;
    std::vector<EarlyResponse> early_responses;
};

struct ServicePayload {
    std::shared_ptr<NodeBacking> node;
    std::unique_ptr<dmw::Server> dmw_server;
    std::uint64_t binding_id{0};
};

struct ActionClientPayload {
    std::shared_ptr<NodeBacking> node;
    std::unique_ptr<dmw::ActionClient> dmw_client;
    std::uint64_t binding_id{0};
};

struct ActionServerPayload {
    std::shared_ptr<NodeBacking> node;
    std::unique_ptr<dmw::ActionServer> dmw_server;
    AdmissionLedger::Lease cancel_slot_lease;
    std::uint64_t binding_id{0};
};

// Static interface registry (S3-04)
struct InterfaceRegistry {
    std::mutex mutex;
    std::map<std::string, InterfaceInfo> entries;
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

// ---------------- GenericPublisher / GenericSubscription / Interface Registry ----------------

Result<void> GenericPublisher::publish(const SerializedSample& sample) {
    auto p = payload_of<GenericPubPayload>(*this);
    if (!p || !p->dmw_pub) {
        return Result<void>::failure(
            Error(ErrorCode::ParentDestroyed, "GenericPublisher is closed"));
    }
    return p->dmw_pub->write(sample);
}

Result<Qos> GenericPublisher::actual_qos() const {
    auto p = payload_of<GenericPubPayload>(*this);
    if (!p || !p->dmw_pub) {
        return Result<Qos>::failure(
            Error(ErrorCode::ParentDestroyed, "GenericPublisher is closed"));
    }
    return p->dmw_pub->actual_qos();
}

Result<Qos> GenericSubscription::actual_qos() const {
    auto p = payload_of<GenericSubPayload>(*this);
    if (!p || !p->dmw_sub) {
        return Result<Qos>::failure(
            Error(ErrorCode::ParentDestroyed, "GenericSubscription is closed"));
    }
    return p->dmw_sub->actual_qos();
}

Result<std::shared_ptr<GenericPublisher>> Node::create_generic_publisher(
    std::string_view topic_name, const RuntimeType& runtime_type, const Qos& qos) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->dmw_node) {
        return Result<std::shared_ptr<GenericPublisher>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    auto gpub = nb->dmw_node->create_generic_publisher(runtime_type, topic_name, qos);
    if (!gpub) {
        return Result<std::shared_ptr<GenericPublisher>>::failure(std::move(gpub.error()));
    }
    auto p = std::make_shared<GenericPubPayload>();
    p->node = nb;
    p->dmw_pub = std::move(gpub.value());

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = p;
    nb->context->register_entity(eb);
    nb->register_child(eb);
    eb->on_close = [p]() { p->dmw_pub.reset(); };

    auto facade = std::shared_ptr<GenericPublisher>(new GenericPublisher());
    EntityAccess::set(*facade, std::move(eb));
    return Result<std::shared_ptr<GenericPublisher>>::success(std::move(facade));
}

Result<std::shared_ptr<GenericSubscription>> Node::create_generic_subscription(
    std::string_view topic_name, const RuntimeType& runtime_type, const Qos& qos,
    std::function<void(std::shared_ptr<const SerializedSample>)> callback) {
    auto nb = NodeAccess::backing(*this);
    if (!nb || is_closed() || !nb->dmw_node) {
        return Result<std::shared_ptr<GenericSubscription>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
    }
    if (!callback) {
        return Result<std::shared_ptr<GenericSubscription>>::failure(
            Error(ErrorCode::InvalidArgument, "GenericSubscription callback must not be empty"));
    }
    auto gsub = nb->dmw_node->create_generic_subscriber(runtime_type, topic_name, qos);
    if (!gsub) {
        return Result<std::shared_ptr<GenericSubscription>>::failure(std::move(gsub.error()));
    }

    auto p = std::make_shared<GenericSubPayload>();
    p->node = nb;
    p->dmw_sub = std::move(gsub.value());
    p->binding_id = g_next_binding_id.fetch_add(1, std::memory_order_relaxed);

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = p;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [p](dmw::WaitSet& ws) { return ws.add(*p->dmw_sub); };
    wb->dispatch_fn = [p, cb = std::move(callback)]() {
        if (!p->dmw_sub) return;
        auto sample = std::make_shared<SerializedSample>();
        auto read_res = p->dmw_sub->read(*sample);
        if (read_res && read_res.value()) {
            cb(std::move(sample));
        }
    };
    nb->register_waitable(wb);

    eb->on_close = [p]() {
        if (p->node) p->node->unregister_waitable(p->binding_id);
        p->dmw_sub.reset();
    };

    auto facade = std::shared_ptr<GenericSubscription>(new GenericSubscription());
    EntityAccess::set(*facade, std::move(eb));
    return Result<std::shared_ptr<GenericSubscription>>::success(std::move(facade));
}

Result<std::vector<InterfaceInfo>> list_interfaces() {
    auto& reg = interface_registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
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
    return Result<InterfaceInfo>::success(it->second);
}

// ---------------- AsyncParametersClient (stubbed until rcl_interfaces provider linked) ----------------

Result<std::shared_ptr<AsyncParametersClient>> AsyncParametersClient::create(
    std::shared_ptr<Node> node, std::string_view remote_node_name) {
    if (!node || node->is_closed()) {
        return Result<std::shared_ptr<AsyncParametersClient>>::failure(
            Error(ErrorCode::InvalidArgument, "Valid open Node is required"));
    }
    if (remote_node_name.empty()) {
        return Result<std::shared_ptr<AsyncParametersClient>>::failure(
            Error(ErrorCode::InvalidName, "remote_node_name must not be empty"));
    }
    auto nb = NodeAccess::backing(*node);
    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    nb->context->register_entity(eb);
    nb->register_child(eb);
    auto facade = std::shared_ptr<AsyncParametersClient>(new AsyncParametersClient());
    EntityAccess::set(*facade, std::move(eb));
    return Result<std::shared_ptr<AsyncParametersClient>>::success(std::move(facade));
}

Result<bool> AsyncParametersClient::wait_for_service(WaitTimeout) const {
    if (is_closed()) {
        return Result<bool>::failure(
            Error(ErrorCode::ParentDestroyed, "AsyncParametersClient is closed"));
    }
    return Result<bool>::success(false);
}

Result<Future<rcl_interfaces::srv::GetParameters::Response>>
AsyncParametersClient::get_parameters(const std::vector<std::string>&, WaitTimeout) {
    return Result<Future<rcl_interfaces::srv::GetParameters::Response>>::failure(
        Error(ErrorCode::Unsupported, "rcl_interfaces provider not attached"));
}

Result<Future<rcl_interfaces::srv::GetParameterTypes::Response>>
AsyncParametersClient::get_parameter_types(const std::vector<std::string>&, WaitTimeout) {
    return Result<Future<rcl_interfaces::srv::GetParameterTypes::Response>>::failure(
        Error(ErrorCode::Unsupported, "rcl_interfaces provider not attached"));
}

Result<Future<rcl_interfaces::srv::DescribeParameters::Response>>
AsyncParametersClient::describe_parameters(const std::vector<std::string>&, WaitTimeout) {
    return Result<Future<rcl_interfaces::srv::DescribeParameters::Response>>::failure(
        Error(ErrorCode::Unsupported, "rcl_interfaces provider not attached"));
}

Result<Future<rcl_interfaces::srv::ListParameters::Response>>
AsyncParametersClient::list_parameters(const std::vector<std::string>&, std::uint64_t, WaitTimeout) {
    return Result<Future<rcl_interfaces::srv::ListParameters::Response>>::failure(
        Error(ErrorCode::Unsupported, "rcl_interfaces provider not attached"));
}

Result<Future<rcl_interfaces::srv::SetParameters::Response>>
AsyncParametersClient::set_parameters(const std::vector<Parameter>&, WaitTimeout) {
    return Result<Future<rcl_interfaces::srv::SetParameters::Response>>::failure(
        Error(ErrorCode::Unsupported, "rcl_interfaces provider not attached"));
}

Result<Future<rcl_interfaces::srv::SetParametersAtomically::Response>>
AsyncParametersClient::set_parameters_atomically(const std::vector<Parameter>&, WaitTimeout) {
    return Result<Future<rcl_interfaces::srv::SetParametersAtomically::Response>>::failure(
        Error(ErrorCode::Unsupported, "rcl_interfaces provider not attached"));
}

// ---------------- api_private runtime bridge for templates ----------------

namespace api_private {

void register_interface_provider(
    std::string canonical_name, int kind, std::string provider_id,
    std::optional<std::string> schema_digest) {
    auto& reg = interface_registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    InterfaceInfo info;
    info.canonical_name = canonical_name;
    info.kind = static_cast<InterfaceKind>(kind);
    info.provider_id = std::move(provider_id);
    info.schema_digest = std::move(schema_digest);
    reg.entries[std::move(canonical_name)] = std::move(info);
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
    nb->context->register_entity(eb);
    nb->register_child(eb);
    eb->on_close = [p]() { p->dmw_pub.reset(); };
    return Result<std::shared_ptr<void>>::success(std::move(eb));
}

Result<void> publisher_publish_raw(
    const Entity& entity, const void* msg, std::size_t measured_bytes) {
    auto p = payload_of<PublisherPayload>(entity);
    if (!p || !p->dmw_pub || !p->node || !p->node->context) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "Publisher is closed"));
    }
    auto lease = p->node->context->ledger.reserve(1, measured_bytes, false);
    if (!lease) return Result<void>::failure(std::move(lease.error()));
    return p->dmw_pub->write(msg);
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
    auto p = payload_of<PublisherPayload>(entity);
    if (!p || !p->dmw_pub) {
        return Result<Qos>::failure(Error(ErrorCode::ParentDestroyed, "Publisher is closed"));
    }
    return p->dmw_pub->actual_qos();
}

Result<std::size_t> publisher_matched_subscriber_count(const Entity& entity) {
    auto p = payload_of<PublisherPayload>(entity);
    if (!p || !p->dmw_pub) {
        return Result<std::size_t>::failure(
            Error(ErrorCode::ParentDestroyed, "Publisher is closed"));
    }
    return p->dmw_pub->matched_subscriber_count();
}

Result<std::shared_ptr<Event>> publisher_create_event(
    const Entity& entity, dmw::EventType type, std::function<void(const dmw::EventInfo&)> cb) {
    auto p = payload_of<PublisherPayload>(entity);
    if (!p || !p->dmw_pub) {
        return Result<std::shared_ptr<Event>>::failure(
            Error(ErrorCode::ParentDestroyed, "Publisher is closed"));
    }
    auto ev = p->dmw_pub->create_event(type);
    if (!ev) return Result<std::shared_ptr<Event>>::failure(std::move(ev.error()));
    return wrap_dmw_event(p->node, std::move(ev.value()), std::move(cb));
}

Result<bool> publisher_wait_for_all_acked(const Entity& entity, WaitTimeout timeout) {
    auto p = payload_of<PublisherPayload>(entity);
    if (!p || !p->dmw_pub) {
        return Result<bool>::failure(Error(ErrorCode::ParentDestroyed, "Publisher is closed"));
    }
    return p->dmw_pub->wait_for_all_acked(timeout);
}

Result<void> publisher_assert_liveliness(const Entity& entity) {
    auto p = payload_of<PublisherPayload>(entity);
    if (!p || !p->dmw_pub) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "Publisher is closed"));
    }
    return p->dmw_pub->assert_liveliness();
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
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [p](dmw::WaitSet& ws) { return ws.add(*p->dmw_sub); };
    wb->dispatch_fn = [p, fn = std::move(dispatch_fn)]() {
        if (p->dmw_sub && fn) fn(*p->dmw_sub);
    };
    nb->register_waitable(wb);

    eb->on_close = [p]() {
        if (p->node) p->node->unregister_waitable(p->binding_id);
        p->dmw_sub.reset();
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
    auto p = payload_of<SubscriptionPayload>(entity);
    if (!p || !p->dmw_sub) {
        return Result<Qos>::failure(Error(ErrorCode::ParentDestroyed, "Subscription is closed"));
    }
    return p->dmw_sub->actual_qos();
}

Result<std::size_t> subscription_matched_publisher_count(const Entity& entity) {
    auto p = payload_of<SubscriptionPayload>(entity);
    if (!p || !p->dmw_sub) {
        return Result<std::size_t>::failure(
            Error(ErrorCode::ParentDestroyed, "Subscription is closed"));
    }
    return p->dmw_sub->matched_publisher_count();
}

Result<std::shared_ptr<Event>> subscription_create_event(
    const Entity& entity, dmw::EventType type, std::function<void(const dmw::EventInfo&)> cb) {
    auto p = payload_of<SubscriptionPayload>(entity);
    if (!p || !p->dmw_sub) {
        return Result<std::shared_ptr<Event>>::failure(
            Error(ErrorCode::ParentDestroyed, "Subscription is closed"));
    }
    auto ev = p->dmw_sub->create_event(type);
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
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [p](dmw::WaitSet& ws) { return ws.add(*p->dmw_client); };
    wb->dispatch_fn = [p]() {
        if (!p->dmw_client || !p->reader_fn) return;
        for (int i = 0; i < 32; ++i) {
            dmw::RequestId rid{};
            std::shared_ptr<const void> resp;
            auto taken = p->reader_fn(*p->dmw_client, rid, resp);
            if (!taken || !taken.value()) break;

            std::shared_ptr<FutureStateBase> fut;
            RawResponseCommitFn commit_fn;
            {
                std::lock_guard<std::mutex> lock(p->mutex);
                auto it = p->op_by_request_id.find(rid);
                if (it != p->op_by_request_id.end()) {
                    const std::uint64_t op_id = it->second;
                    p->op_by_request_id.erase(it);
                    auto pit = p->pending_by_op.find(op_id);
                    if (pit != p->pending_by_op.end()) {
                        fut = std::move(pit->second.future);
                        commit_fn = std::move(pit->second.commit_fn);
                        p->pending_by_op.erase(pit);
                    }
                } else if (p->inflight_sends > 0 && p->early_responses.size() < 64) {
                    p->early_responses.push_back(ClientPayload::EarlyResponse{rid, std::move(resp)});
                }
            }
            if (fut && commit_fn) {
                commit_fn(fut, Result<std::shared_ptr<const void>>::success(std::move(resp)));
            }
        }
    };
    nb->register_waitable(wb);

    eb->on_close = [p]() {
        if (p->node) p->node->unregister_waitable(p->binding_id);
        std::vector<std::pair<std::shared_ptr<FutureStateBase>, RawResponseCommitFn>> to_fail;
        {
            std::lock_guard<std::mutex> lock(p->mutex);
            for (auto& [_, call] : p->pending_by_op) {
                to_fail.emplace_back(std::move(call.future), std::move(call.commit_fn));
            }
            p->pending_by_op.clear();
            p->op_by_request_id.clear();
            p->early_responses.clear();
        }
        for (auto& [fut, fn] : to_fail) {
            if (fut && fn) {
                fn(fut, Result<std::shared_ptr<const void>>::failure(
                            Error(ErrorCode::ParentDestroyed, "Client closed")));
            }
        }
        p->dmw_client.reset();
    };
    return Result<std::shared_ptr<void>>::success(std::move(eb));
}

Result<bool> client_service_is_ready(const Entity& entity) {
    auto p = payload_of<ClientPayload>(entity);
    if (!p || !p->dmw_client) {
        return Result<bool>::failure(Error(ErrorCode::ParentDestroyed, "Client is closed"));
    }
    return p->dmw_client->service_is_available();
}

Result<bool> client_wait_for_service(const Entity& entity, WaitTimeout timeout) {
    auto p = payload_of<ClientPayload>(entity);
    if (!p || !p->dmw_client) {
        return Result<bool>::failure(Error(ErrorCode::ParentDestroyed, "Client is closed"));
    }
    return p->dmw_client->wait_for_service(timeout);
}

Result<void> client_send_async_raw(
    const Entity& entity,
    const void* request_ptr,
    std::size_t measured_bytes,
    WaitTimeout operation_timeout,
    std::shared_ptr<FutureStateBase> future_state,
    RawResponseCommitFn commit_fn) {
    auto p = payload_of<ClientPayload>(entity);
    if (!p || !p->dmw_client || !p->node || !p->node->context) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "Client is closed"));
    }
    auto exec = attached_executor_of(p->node);
    if (!exec) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidState,
            "Node must be attached to an active Executor before Client::call_async"));
    }
    auto lease = p->node->context->ledger.reserve(1, measured_bytes, false);
    if (!lease) return Result<void>::failure(std::move(lease.error()));

    std::uint64_t op_id = 0;
    {
        std::lock_guard<std::mutex> lock(p->mutex);
        if (p->pending_by_op.size() >= p->node->context->options.max_pending_operations_per_entity) {
            return Result<void>::failure(
                Error(ErrorCode::ResourceExhausted, "Client per-entity pending limit reached"));
        }
        op_id = p->next_op_id++;
        ++p->inflight_sends;
        p->pending_by_op.emplace(
            op_id, ClientPayload::PendingCall{op_id, future_state, commit_fn,
                                              std::move(lease.value()), false, {}});
    }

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
        [weak_p = std::weak_ptr<ClientPayload>(p), op_id]() {
            if (auto cp = weak_p.lock()) {
                std::lock_guard<std::mutex> lock(cp->mutex);
                auto it = cp->pending_by_op.find(op_id);
                if (it != cp->pending_by_op.end()) {
                    if (it->second.has_request_id) {
                        cp->op_by_request_id.erase(it->second.request_id);
                    }
                    cp->pending_by_op.erase(it);
                }
            }
        });
    exec->register_stop_hook([weak_p = std::weak_ptr<ClientPayload>(p), op_id]() {
        if (auto cp = weak_p.lock()) {
            std::shared_ptr<FutureStateBase> fs;
            RawResponseCommitFn cf;
            {
                std::lock_guard<std::mutex> lock(cp->mutex);
                auto it = cp->pending_by_op.find(op_id);
                if (it == cp->pending_by_op.end()) return;
                fs = std::move(it->second.future);
                cf = std::move(it->second.commit_fn);
                if (it->second.has_request_id) {
                    cp->op_by_request_id.erase(it->second.request_id);
                }
                cp->pending_by_op.erase(it);
            }
            if (fs && cf) {
                cf(fs, Result<std::shared_ptr<const void>>::failure(
                    Error(ErrorCode::Interrupted, "Executor stopped before response arrived")));
            }
        }
    });

    auto sent = p->dmw_client->write_request(request_ptr);

    std::shared_ptr<const void> early_match;
    bool already_removed = false;
    {
        std::lock_guard<std::mutex> lock(p->mutex);
        --p->inflight_sends;
        auto it = p->pending_by_op.find(op_id);
        if (!sent) {
            if (it != p->pending_by_op.end()) p->pending_by_op.erase(it);
            if (p->inflight_sends == 0) p->early_responses.clear();
            return Result<void>::failure(std::move(sent.error()));
        }
        if (it == p->pending_by_op.end()) {
            already_removed = true;
        } else {
            const dmw::RequestId rid = sent.value();
            // Check if response arrived early while send_request was in flight!
            for (auto eit = p->early_responses.begin(); eit != p->early_responses.end(); ++eit) {
                if (eit->request_id == rid) {
                    early_match = std::move(eit->response);
                    p->early_responses.erase(eit);
                    p->pending_by_op.erase(it);
                    break;
                }
            }
            if (!early_match) {
                it->second.has_request_id = true;
                it->second.request_id = rid;
                p->op_by_request_id[rid] = op_id;
            }
        }
        if (p->inflight_sends == 0) p->early_responses.clear();
    }

    if (early_match && !already_removed) {
        commit_fn(future_state, Result<std::shared_ptr<const void>>::success(std::move(early_match)));
        return Result<void>::success();
    }

    if (operation_timeout.kind() != WaitTimeout::Kind::Infinite) {
        const auto due = (operation_timeout.kind() == WaitTimeout::Kind::Poll)
                             ? std::chrono::steady_clock::now()
                             : (std::chrono::steady_clock::now() + operation_timeout.duration());
        exec->schedule_deadline(due, [weak_p = std::weak_ptr<ClientPayload>(p), op_id]() {
            auto cp = weak_p.lock();
            if (!cp) return;
            std::shared_ptr<FutureStateBase> fut;
            RawResponseCommitFn fn;
            {
                std::lock_guard<std::mutex> lock(cp->mutex);
                auto it = cp->pending_by_op.find(op_id);
                if (it != cp->pending_by_op.end()) {
                    if (it->second.has_request_id) {
                        cp->op_by_request_id.erase(it->second.request_id);
                    }
                    fut = std::move(it->second.future);
                    fn = std::move(it->second.commit_fn);
                    cp->pending_by_op.erase(it);
                }
            }
            if (fut && fn) {
                fn(fut, Result<std::shared_ptr<const void>>::failure(
                            Error(ErrorCode::Timeout, "Service call_async operation timed out")));
            }
        });
    }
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
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [p](dmw::WaitSet& ws) { return ws.add(*p->dmw_server); };
    wb->dispatch_fn = [p, fn = std::move(dispatch_fn)]() {
        if (p->dmw_server && fn) fn(*p->dmw_server);
    };
    nb->register_waitable(wb);

    eb->on_close = [p]() {
        if (p->node) p->node->unregister_waitable(p->binding_id);
        p->dmw_server.reset();
    };
    return Result<std::shared_ptr<void>>::success(std::move(eb));
}

void server_schedule_retry(
    const Entity& entity, std::chrono::steady_clock::time_point due, std::function<void()> work) {
    auto p = payload_of<ServicePayload>(entity);
    if (!p || !p->node) return;
    if (auto exec = attached_executor_of(p->node)) {
        exec->schedule_deadline(due, std::move(work));
    }
}

// ---------------- Action Client / Server raw bridge ----------------

Result<std::shared_ptr<void>> node_create_action_client_backing(
    Node& node, const dmw::ActionType& type, std::string_view action_name,
    const dmw::ActionClientOptions& options,
    std::function<void(dmw::ActionClient&)> dispatch_fn) {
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

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = p;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->attach_fn = [p](dmw::WaitSet& ws) { return ws.add(*p->dmw_client); };
    wb->dispatch_fn = [p, fn = std::move(dispatch_fn)]() {
        if (p->dmw_client && fn) fn(*p->dmw_client);
    };
    nb->register_waitable(wb);

    eb->on_close = [p]() {
        if (p->node) p->node->unregister_waitable(p->binding_id);
        p->dmw_client.reset();
    };
    return Result<std::shared_ptr<void>>::success(std::move(eb));
}

Result<bool> action_client_wait_for_server(const Entity& entity, WaitTimeout timeout) {
    auto p = payload_of<ActionClientPayload>(entity);
    if (!p || !p->dmw_client) {
        return Result<bool>::failure(Error(ErrorCode::ParentDestroyed, "ActionClient is closed"));
    }
    return p->dmw_client->wait_for_server(timeout);
}

dmw::ActionClient* action_client_dmw(const Entity& entity) noexcept {
    auto p = payload_of<ActionClientPayload>(entity);
    return p ? p->dmw_client.get() : nullptr;
}

Result<void> entity_prepare_async_future(
    const Entity& entity,
    const std::shared_ptr<FutureStateBase>& state,
    std::function<void()> on_cancel) {
    auto eb = EntityAccess::get(entity);
    if (!eb || eb->is_closed()) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "Entity is closed"));
    }
    auto ctx = eb->context.lock();
    if (!ctx || ctx->is_shutdown()) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    std::shared_ptr<NodeBacking> nb;
    if (auto p = std::static_pointer_cast<ActionClientPayload>(eb->payload)) nb = p->node;
    auto exec = attached_executor_of(nb);
    if (!exec) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidState, "Node must be attached to an Executor"));
    }
    state->set_owner(
        ctx, exec,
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
    return Result<void>::success();
}

Result<void> entity_schedule_deadline(
    const Entity& entity, WaitTimeout timeout, std::function<void()> on_timeout) {
    if (timeout.kind() == WaitTimeout::Kind::Infinite) return Result<void>::success();
    auto p = payload_of<ActionClientPayload>(entity);
    if (!p || !p->node) {
        return Result<void>::failure(Error(ErrorCode::ParentDestroyed, "Entity is closed"));
    }
    auto exec = attached_executor_of(p->node);
    if (!exec) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidState, "Node is not attached to an Executor"));
    }
    const auto due = (timeout.kind() == WaitTimeout::Kind::Poll)
                         ? std::chrono::steady_clock::now()
                         : (std::chrono::steady_clock::now() + timeout.duration());
    exec->schedule_deadline(due, std::move(on_timeout));
    return Result<void>::success();
}

void entity_wake_executor(const Entity& entity) noexcept {
    auto p = payload_of<ActionClientPayload>(entity);
    if (!p || !p->node) return;
    if (auto exec = attached_executor_of(p->node)) (void)exec->wake();
}

Result<std::shared_ptr<void>> node_create_action_server_backing(
    Node& node, const dmw::ActionType& type, std::string_view action_name,
    const dmw::ActionServerOptions& options,
    std::function<void(dmw::ActionServer&)> dispatch_fn,
    std::function<void()> on_close_cleanup) {
    auto nb = NodeAccess::backing(node);
    if (!nb || node.is_closed() || !nb->dmw_node || !nb->context) {
        return Result<std::shared_ptr<void>>::failure(
            Error(ErrorCode::ParentDestroyed, "Node is closed"));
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

    auto eb = std::make_shared<EntityBacking>();
    eb->context = nb->context;
    eb->payload = p;
    nb->context->register_entity(eb);
    nb->register_child(eb);

    auto wb = std::make_shared<WaitableBinding>();
    wb->binding_id = p->binding_id;
    wb->node_id = nb->node_id;
    wb->is_action_server = true;
    wb->attach_fn = [p](dmw::WaitSet& ws) { return ws.add(*p->dmw_server); };
    wb->dispatch_fn = [p, fn = std::move(dispatch_fn)]() {
        if (p->dmw_server && fn) fn(*p->dmw_server);
    };
    nb->register_waitable(wb);

    eb->on_close = [p, cleanup = std::move(on_close_cleanup)]() {
        if (p->node) p->node->unregister_waitable(p->binding_id);
        if (cleanup) {
            try {
                cleanup();
            } catch (...) {
            }
        }
        p->dmw_server.reset();
        p->cancel_slot_lease.release();
    };
    return Result<std::shared_ptr<void>>::success(std::move(eb));
}

dmw::ActionServer* action_server_dmw(const Entity& entity) noexcept {
    auto p = payload_of<ActionServerPayload>(entity);
    return p ? p->dmw_server.get() : nullptr;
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
