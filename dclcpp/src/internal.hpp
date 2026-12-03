#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <dclcpp/application.hpp>
#include <dclcpp/clock.hpp>
#include <dclcpp/context.hpp>
#include <dclcpp/entity.hpp>
#include <dclcpp/event.hpp>
#include <dclcpp/executor.hpp>
#include <dclcpp/future.hpp>
#include <dclcpp/generic.hpp>
#include <dclcpp/logger.hpp>
#include <dclcpp/node.hpp>
#include <dclcpp/options.hpp>
#include <dclcpp/parameter.hpp>
#include <dclcpp/timer.hpp>
#include <dclcpp/private/runtime_bridge.hpp>

#include <dmw/action_client.hpp>
#include <dmw/action_server.hpp>
#include <dmw/client.hpp>
#include <dmw/clock.hpp>
#include <dmw/context.hpp>
#include <dmw/event.hpp>
#include <dmw/generic_publisher.hpp>
#include <dmw/generic_subscriber.hpp>
#include <dmw/graph_event.hpp>
#include <dmw/guard_condition.hpp>
#include <dmw/node.hpp>
#include <dmw/publisher.hpp>
#include <dmw/server.hpp>
#include <dmw/subscriber.hpp>
#include <dmw/time_jump_event.hpp>
#include <dmw/timer.hpp>
#include <dmw/wait_set.hpp>

namespace dclcpp {

// Thread-local spin owner guard to prevent recursive spin or self-blocking within
// any active spin owner of the same Context (DCLCPP §3.1 / §3.2 / §3.3).
struct ActiveSpinScope {
    const void* context_ptr{nullptr};
    const void* executor_ptr{nullptr};
    ActiveSpinScope* prev{nullptr};

    ActiveSpinScope(const void* ctx, const void* exec) noexcept;
    ~ActiveSpinScope() noexcept;

    static bool is_in_context_spin(const void* ctx) noexcept;
    static bool is_in_executor_spin(const void* exec) noexcept;
};

struct AdmissionLedger {
    std::mutex mutex;
    ContextOptions options;
    std::size_t pending_ops{0};
    std::size_t pending_payload_bytes{0};
    std::size_t reserved_cancel_servers{0};

    explicit AdmissionLedger(const ContextOptions& opts) : options(opts) {}

    struct Lease {
        AdmissionLedger* ledger{nullptr};
        std::size_t ops{0};
        std::size_t bytes{0};
        bool cancel_server{false};

        Lease() noexcept = default;
        Lease(AdmissionLedger* l, std::size_t o, std::size_t b, bool cs = false) noexcept
        : ledger(l), ops(o), bytes(b), cancel_server(cs) {}
        ~Lease() noexcept { release(); }
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&& other) noexcept
        : ledger(std::exchange(other.ledger, nullptr)),
          ops(std::exchange(other.ops, 0)),
          bytes(std::exchange(other.bytes, 0)),
          cancel_server(std::exchange(other.cancel_server, false)) {}
        Lease& operator=(Lease&& other) noexcept {
            if (this != &other) {
                release();
                ledger = std::exchange(other.ledger, nullptr);
                ops = std::exchange(other.ops, 0);
                bytes = std::exchange(other.bytes, 0);
                cancel_server = std::exchange(other.cancel_server, false);
            }
            return *this;
        }
        void release() noexcept {
            if (!ledger) return;
            std::lock_guard<std::mutex> lock(ledger->mutex);
            ledger->pending_ops = (ops <= ledger->pending_ops) ? (ledger->pending_ops - ops) : 0;
            ledger->pending_payload_bytes =
                (bytes <= ledger->pending_payload_bytes) ? (ledger->pending_payload_bytes - bytes) : 0;
            if (cancel_server && ledger->reserved_cancel_servers > 0) {
                --ledger->reserved_cancel_servers;
            }
            ledger = nullptr;
            ops = 0;
            bytes = 0;
            cancel_server = false;
        }
    };

    Result<Lease> reserve(std::size_t ops, std::size_t bytes, bool is_control = false) {
        std::lock_guard<std::mutex> lock(mutex);
        const std::size_t max_sample =
            is_control ? options.max_control_sample_bytes : options.max_sample_bytes;
        if (bytes > max_sample) {
            return Result<Lease>::failure(
                Error(ErrorCode::ResourceExhausted, "Sample exceeds max_sample_bytes"));
        }
        if (ops > options.max_pending_operations - pending_ops) {
            return Result<Lease>::failure(
                Error(ErrorCode::ResourceExhausted, "Context pending operations exhausted"));
        }
        if (bytes > options.max_pending_payload_bytes - pending_payload_bytes) {
            return Result<Lease>::failure(
                Error(ErrorCode::ResourceExhausted, "Context pending payload bytes exhausted"));
        }
        pending_ops += ops;
        pending_payload_bytes += bytes;
        return Result<Lease>::success(Lease(this, ops, bytes, false));
    }

    Result<Lease> reserve_cancel_server_slot() {
        std::lock_guard<std::mutex> lock(mutex);
        if (reserved_cancel_servers >= options.reserved_cancel_operations) {
            return Result<Lease>::failure(Error(
                ErrorCode::ResourceExhausted,
                "Context reserved_cancel_operations exhausted for ActionServer"));
        }
        ++reserved_cancel_servers;
        return Result<Lease>::success(Lease(this, 0, 0, true));
    }
};

enum class EntityLifecycle { Open, Closing, Closed, FaultRetained };

struct WaitableBinding {
    std::uint64_t binding_id{0};
    std::uint64_t node_id{0};
    std::uint64_t generation{0};
    std::function<Result<dmw::WaitableRegistration>(dmw::WaitSet&)> attach_fn;
    std::function<void()> dispatch_fn;
    bool is_action_server{false};
};

// Public aliases inside src/ via friend structs EntityAccess / ContextAccess.
struct EntityAccess {
    using Backing = Entity::Backing;
    static std::shared_ptr<Backing> get(const Entity& e) noexcept { return e.backing_; }
    static void set(Entity& e, std::shared_ptr<Backing> b) noexcept {
        e.backing_ = std::move(b);
    }
};

struct ContextAccess {
    using Backing = Context::Backing;
    static std::shared_ptr<Backing> get(const Context& c) noexcept { return c.backing_; }
    static std::shared_ptr<Context> make(std::shared_ptr<Backing> b) {
        auto c = std::shared_ptr<Context>(new Context());
        c->backing_ = std::move(b);
        return c;
    }
};

using EntityBacking = EntityAccess::Backing;
using ContextBacking = ContextAccess::Backing;

struct Entity::Backing : std::enable_shared_from_this<EntityBacking> {
    std::weak_ptr<ContextBacking> context;
    std::uint64_t entity_id{0};
    mutable std::mutex mutex;
    std::condition_variable cv;
    EntityLifecycle state{EntityLifecycle::Open};
    std::optional<Error> first_error;
    std::function<void()> on_close;
    std::shared_ptr<void> payload;  // Concrete per-entity internal state

    ~Backing() noexcept = default;

    Result<void> close();
    Result<void> wait_closed(WaitTimeout timeout);
    bool is_closed() const noexcept;
    dmw::ShutdownInfo shutdown_info() const;
    void finish_close(std::optional<Error> fault = std::nullopt) noexcept;
};

struct ExecutorBacking;
struct NodeBacking;

struct Context::Backing : std::enable_shared_from_this<ContextBacking> {
    ContextOptions options;
    std::unique_ptr<dmw::Context> dmw_context;
    AdmissionLedger ledger;

    mutable std::mutex mutex;
    std::condition_variable cv;
    bool shutdown_requested{false};
    bool shutdown_complete{false};
    std::optional<Error> first_error;
    std::uint64_t next_entity_id{1};
    std::vector<std::weak_ptr<EntityBacking>> entities;
    std::vector<std::weak_ptr<ExecutorBacking>> executors;

    Backing(ContextOptions opts, std::unique_ptr<dmw::Context> ctx)
    : options(std::move(opts)), dmw_context(std::move(ctx)), ledger(options) {}

    ~Backing() noexcept;

    std::uint64_t register_entity(const std::shared_ptr<EntityBacking>& backing);
    void register_executor(const std::shared_ptr<ExecutorBacking>& exec);
    Result<void> request_shutdown();
    Result<void> shutdown(WaitTimeout timeout);
    bool is_shutdown() const noexcept;
    dmw::ShutdownInfo shutdown_info() const;
};

struct NodeBacking : std::enable_shared_from_this<NodeBacking> {
    std::shared_ptr<ContextBacking> context;
    std::unique_ptr<dmw::Node> dmw_node;
    std::shared_ptr<Clock> default_clock;
    NodeOptions options;
    std::string name;
    std::string node_namespace;
    std::string fqn;
    std::uint64_t node_id{0};

    mutable std::mutex mutex;
    std::weak_ptr<ExecutorBacking> attached_executor;
    std::uint64_t attachment_generation{0};
    std::vector<std::shared_ptr<WaitableBinding>> waitables;
    std::vector<std::weak_ptr<EntityBacking>> child_entities;

    struct ParamCbEntry {
        std::uint64_t id{0};
        ParameterCallback on_set;
        ParameterEventCallback post_set;
    };
    std::uint64_t next_cb_id{1};
    std::vector<ParamCbEntry> on_set_callbacks;
    std::vector<ParamCbEntry> post_set_callbacks;

    // Per-Node Parameter MutationCoordinator (DCLCPP §4.3)
    bool parameter_mutation_active{false};
    std::thread::id parameter_mutation_owner{};
    std::function<void(const dmw::ParameterChangeSet&)> parameter_event_publish_fn;
    std::vector<std::shared_ptr<Entity>> owned_extension_entities;

    void register_waitable(const std::shared_ptr<WaitableBinding>& binding);
    void unregister_waitable(std::uint64_t binding_id);
    void register_child(const std::shared_ptr<EntityBacking>& child);
};

Result<void> wire_node_parameter_extensions(const std::shared_ptr<Node>& node);

struct ExecutorBacking : std::enable_shared_from_this<ExecutorBacking> {
    enum class State { Created, Running, Stopping, Stopped };

    struct DeadlineTask {
        std::chrono::steady_clock::time_point due;
        std::uint64_t seq{0};
        std::function<void()> fn;
    };

    struct RegisteredWaitable {
        std::weak_ptr<NodeBacking> node;
        std::shared_ptr<WaitableBinding> binding;
        dmw::WaitableRegistration registration;
        std::uint64_t generation{0};
    };

    std::shared_ptr<ContextBacking> context;
    ExecutorOptions options;
    std::unique_ptr<dmw::WaitSet> wait_set;
    std::unique_ptr<dmw::GuardCondition> wake_guard;
    dmw::WaitableRegistration wake_registration;

    mutable std::mutex mutex;
    std::condition_variable cv;
    State state{State::Created};
    bool spin_claimed{false};
    std::thread::id owner_thread{};
    std::size_t reserved_cancel_servers{0};

    std::vector<std::shared_ptr<NodeBacking>> attached_nodes;
    std::map<std::uint64_t, RegisteredWaitable> registered_waitables;
    std::size_t round_robin_cursor{0};

    std::deque<std::function<void()>> control_queue;
    std::deque<std::function<void()>> user_queue;
    std::vector<std::function<void()>> on_stop_hooks;
    std::uint64_t next_deadline_seq{1};
    std::vector<DeadlineTask> deadlines;

    ExecutorBacking(
        std::shared_ptr<ContextBacking> ctx,
        ExecutorOptions opts,
        std::unique_ptr<dmw::WaitSet> ws,
        std::unique_ptr<dmw::GuardCondition> guard,
        dmw::WaitableRegistration guard_reg)
    : context(std::move(ctx)),
      options(opts),
      wait_set(std::move(ws)),
      wake_guard(std::move(guard)),
      wake_registration(std::move(guard_reg)) {}

    ~ExecutorBacking() noexcept;

    Result<void> add_node(const std::shared_ptr<NodeBacking>& node);
    Result<void> remove_node(const std::shared_ptr<NodeBacking>& node);
    void attach_waitable_from_node(
        const std::shared_ptr<NodeBacking>& node,
        const std::shared_ptr<WaitableBinding>& binding);
    void detach_waitable(std::uint64_t binding_id);

    Result<void> wake() noexcept;
    Result<void> post(std::function<void()> work);
    void post_control(std::function<void()> work) noexcept;
    Result<void> post_control_checked(std::function<void()> work);
    void register_stop_hook(std::function<void()> hook);
    void schedule_deadline(std::chrono::steady_clock::time_point due, std::function<void()> fn);
    Result<void> request_shutdown();
    Result<void> shutdown(WaitTimeout timeout);

    Result<void> spin();
    Result<bool> spin_once(WaitTimeout timeout);
    Result<bool> spin_until_future_complete(
        const std::shared_ptr<api_private::FutureStateBase>& state, WaitTimeout timeout);

private:
    bool run_control_and_deadlines_once();
    bool run_one_spin_iteration(
        std::optional<std::chrono::steady_clock::time_point> caller_deadline,
        bool poll_only,
        const std::shared_ptr<api_private::FutureStateBase>& stop_future,
        bool& did_work,
        Result<void>& error_out);
    void drain_stopping_locked(
        std::unique_lock<std::mutex>& lock,
        std::optional<std::chrono::steady_clock::time_point> deadline);
};

struct NodeAccess {
    static std::shared_ptr<NodeBacking> backing(const Node& n) noexcept {
        auto eb = EntityAccess::get(n);
        if (!eb) return nullptr;
        return std::static_pointer_cast<NodeBacking>(eb->payload);
    }
    static std::shared_ptr<Node> make(std::shared_ptr<EntityBacking> eb) {
        auto n = std::shared_ptr<Node>(new Node());
        EntityAccess::set(*n, std::move(eb));
        return n;
    }
};

struct ClockPayload {
    std::shared_ptr<ContextBacking> context;
    std::unique_ptr<dmw::Clock> dmw_clock;
};

struct ClockAccess {
    static std::shared_ptr<Clock> make(std::shared_ptr<EntityBacking> eb) {
        auto c = std::shared_ptr<Clock>(new Clock());
        EntityAccess::set(*c, std::move(eb));
        return c;
    }
};

Result<void> validate_context_options(const ContextOptions& opts);
Result<void> validate_executor_options(const ExecutorOptions& opts);

}  // namespace dclcpp
