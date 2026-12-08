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
#include <dclcpp/serialization.hpp>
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
    enum class WorkClass { Ordinary, Control, Cancel };
    std::mutex mutex;
    ContextOptions options;
    std::size_t pending_ops{0}, pending_payload_bytes{0};
    std::size_t ordinary_ops{0}, ordinary_bytes{0};
    std::size_t cancel_ops{0}, cancel_bytes{0};
    std::size_t reserved_cancel_servers{0};

    explicit AdmissionLedger(const ContextOptions& opts) : options(opts) {}

    struct Lease {
        AdmissionLedger* ledger{nullptr};
        std::size_t ops{0}, bytes{0};
        WorkClass kind{WorkClass::Ordinary};
        bool cancel_server{false};

        Lease() noexcept = default;
        Lease(AdmissionLedger* l, std::size_t o, std::size_t b,
              WorkClass k = WorkClass::Ordinary, bool cs = false) noexcept
        : ledger(l), ops(o), bytes(b), kind(k), cancel_server(cs) {}
        ~Lease() noexcept { release(); }
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&& other) noexcept
        : ledger(std::exchange(other.ledger, nullptr)),
          ops(std::exchange(other.ops, 0)), bytes(std::exchange(other.bytes, 0)),
          kind(other.kind), cancel_server(std::exchange(other.cancel_server, false)) {}
        Lease& operator=(Lease&& other) noexcept {
            if (this != &other) {
                release();
                ledger = std::exchange(other.ledger, nullptr);
                ops = std::exchange(other.ops, 0);
                bytes = std::exchange(other.bytes, 0);
                kind = other.kind;
                cancel_server = std::exchange(other.cancel_server, false);
            }
            return *this;
        }
        void shrink_bytes(std::size_t new_bytes) noexcept {
            if (!ledger || new_bytes >= bytes) return;
            const std::size_t delta = bytes - new_bytes;
            std::lock_guard<std::mutex> lock(ledger->mutex);
            ledger->pending_payload_bytes -= delta;
            if (kind == WorkClass::Ordinary) {
                ledger->ordinary_bytes -= delta;
            } else if (kind == WorkClass::Cancel) {
                ledger->cancel_bytes -= delta;
            }
            bytes = new_bytes;
        }
        void release() noexcept {
            if (!ledger) return;
            std::lock_guard<std::mutex> lock(ledger->mutex);
            ledger->pending_ops -= ops;
            ledger->pending_payload_bytes -= bytes;
            if (kind == WorkClass::Ordinary) {
                ledger->ordinary_ops -= ops;
                ledger->ordinary_bytes -= bytes;
            } else if (kind == WorkClass::Cancel) {
                ledger->cancel_ops -= ops;
                ledger->cancel_bytes -= bytes;
            }
            if (cancel_server) --ledger->reserved_cancel_servers;
            ledger = nullptr;
            ops = bytes = 0;
            cancel_server = false;
        }
    };

    Result<Lease> reserve(std::size_t ops, std::size_t bytes, bool is_control = false) {
        const auto kind = is_control ? WorkClass::Control : WorkClass::Ordinary;
        Denial denied;
        {
            std::lock_guard<std::mutex> lock(mutex);
            denied = check(ops, bytes, kind);
            if (denied == Denial::None) {
                commit(ops, bytes, kind);
                return Result<Lease>::success(Lease(this, ops, bytes, kind));
            }
        }
        // Error strings may allocate. No allocator/provider/native/user code
        // runs while the admission counter lock is held.
        return failure(denied);
    }

    Result<Lease> reserve_pair(
        std::size_t ops, std::size_t first_sample_bytes, std::size_t second_sample_bytes,
        bool is_control = false) {
        const auto kind = is_control ? WorkClass::Control : WorkClass::Ordinary;
        Denial denied;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const auto single = kind == WorkClass::Ordinary ? options.max_sample_bytes
                                                            : options.max_control_sample_bytes;
            if (first_sample_bytes > single || second_sample_bytes > single) {
                denied = Denial::Sample;
            } else if (first_sample_bytes >
                       std::numeric_limits<std::size_t>::max() - second_sample_bytes) {
                denied = Denial::Bytes;
            } else {
                const std::size_t total_bytes = first_sample_bytes + second_sample_bytes;
                denied = check_aggregate(ops, total_bytes, kind);
                if (denied == Denial::None) {
                    commit(ops, total_bytes, kind);
                    return Result<Lease>::success(Lease(this, ops, total_bytes, kind));
                }
            }
        }
        return failure(denied);
    }

    Result<Lease> reserve_cancel_server_slot() {
        Denial denied;
        {
            std::lock_guard<std::mutex> lock(mutex);
            denied = reserved_cancel_servers >= options.reserved_cancel_operations
                         ? Denial::CancelServers
                         : check(1, options.max_control_sample_bytes, WorkClass::Cancel);
            if (denied == Denial::None) {
                commit(1, options.max_control_sample_bytes, WorkClass::Cancel);
                ++reserved_cancel_servers;
                return Result<Lease>::success(
                    Lease(this, 1, options.max_control_sample_bytes, WorkClass::Cancel, true));
            }
        }
        return failure(denied);
    }

private:
    enum class Denial { None, Sample, Operations, Bytes, OrdinaryOperations,
                        OrdinaryBytes, CancelOperations, CancelBytes, CancelServers };

    Denial check(std::size_t ops, std::size_t bytes, WorkClass kind) const noexcept {
        const auto single = kind == WorkClass::Ordinary ? options.max_sample_bytes
                                                       : options.max_control_sample_bytes;
        if (bytes > single) return Denial::Sample;
        return check_aggregate(ops, bytes, kind);
    }

    Denial check_aggregate(std::size_t ops, std::size_t bytes, WorkClass kind) const noexcept {
        if (ops > options.max_pending_operations - pending_ops) return Denial::Operations;
        if (bytes > options.max_pending_payload_bytes - pending_payload_bytes) return Denial::Bytes;
        if (kind == WorkClass::Ordinary) {
            if (ops > options.max_pending_operations - options.reserved_control_operations - ordinary_ops)
                return Denial::OrdinaryOperations;
            if (bytes > options.max_pending_payload_bytes - options.reserved_control_payload_bytes - ordinary_bytes)
                return Denial::OrdinaryBytes;
        }
        if (kind != WorkClass::Cancel) {
            if (ops > options.max_pending_operations - options.reserved_cancel_operations -
                          (pending_ops - cancel_ops)) return Denial::CancelOperations;
            const auto reserved = options.reserved_cancel_operations * options.max_control_sample_bytes;
            if (bytes > options.max_pending_payload_bytes - reserved -
                            (pending_payload_bytes - cancel_bytes)) return Denial::CancelBytes;
        }
        return Denial::None;
    }

    void commit(std::size_t ops, std::size_t bytes, WorkClass kind) noexcept {
        pending_ops += ops;
        pending_payload_bytes += bytes;
        if (kind == WorkClass::Ordinary) {
            ordinary_ops += ops;
            ordinary_bytes += bytes;
        } else if (kind == WorkClass::Cancel) {
            cancel_ops += ops;
            cancel_bytes += bytes;
        }
    }

    static Result<Lease> failure(Denial denied) {
        const char* message = "Context admission capacity exhausted";
        switch (denied) {
            case Denial::Sample: message = "Sample exceeds its owned byte limit"; break;
            case Denial::Operations: message = "Context pending operations exhausted"; break;
            case Denial::Bytes: message = "Context pending payload bytes exhausted"; break;
            case Denial::OrdinaryOperations: message = "Ordinary work cannot consume control operation reserves"; break;
            case Denial::OrdinaryBytes: message = "Ordinary work cannot consume control payload reserves"; break;
            case Denial::CancelOperations: message = "Non-Cancel work cannot consume Cancel operation reserves"; break;
            case Denial::CancelBytes: message = "Non-Cancel work cannot consume Cancel payload reserves"; break;
            case Denial::CancelServers: message = "Context Cancel slots exhausted for ActionServer"; break;
            case Denial::None: break;
        }
        return Result<Lease>::failure(Error(ErrorCode::ResourceExhausted, message));
    }
};

struct GoalStorageLedger {
    std::mutex mutex;
    std::size_t max_context_bytes{0};
    std::size_t max_per_server_bytes{0};
    std::size_t context_used_bytes{0};
    std::map<std::uint64_t, std::size_t> server_used_bytes;

    GoalStorageLedger(std::size_t ctx_max, std::size_t srv_max)
    : max_context_bytes(ctx_max), max_per_server_bytes(srv_max) {}

    struct Lease {
        GoalStorageLedger* ledger{nullptr};
        std::uint64_t server_id{0};
        std::size_t bytes{0};

        Lease() noexcept = default;
        Lease(GoalStorageLedger* l, std::uint64_t sid, std::size_t b) noexcept
        : ledger(l), server_id(sid), bytes(b) {}
        ~Lease() noexcept { release(); }
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&& other) noexcept
        : ledger(std::exchange(other.ledger, nullptr)),
          server_id(std::exchange(other.server_id, 0)),
          bytes(std::exchange(other.bytes, 0)) {}
        Lease& operator=(Lease&& other) noexcept {
            if (this != &other) {
                release();
                ledger = std::exchange(other.ledger, nullptr);
                server_id = std::exchange(other.server_id, 0);
                bytes = std::exchange(other.bytes, 0);
            }
            return *this;
        }
        void release() noexcept {
            if (!ledger) return;
            std::lock_guard<std::mutex> lock(ledger->mutex);
            ledger->context_used_bytes -= bytes;
            auto it = ledger->server_used_bytes.find(server_id);
            if (it != ledger->server_used_bytes.end()) {
                it->second -= bytes;
                if (it->second == 0) ledger->server_used_bytes.erase(it);
            }
            ledger = nullptr;
            server_id = 0;
            bytes = 0;
        }
    };

    Result<Lease> reserve(std::uint64_t server_id, std::size_t bytes) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            const std::size_t srv_used = server_used_bytes[server_id];
            if (bytes <= max_context_bytes - context_used_bytes &&
                bytes <= max_per_server_bytes - srv_used) {
                context_used_bytes += bytes;
                server_used_bytes[server_id] = srv_used + bytes;
                return Result<Lease>::success(Lease(this, server_id, bytes));
            }
            if (srv_used == 0) server_used_bytes.erase(server_id);
        }
        return Result<Lease>::failure(
            Error(ErrorCode::ResourceExhausted, "ActionServer goal storage budget exhausted"));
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
    std::function<bool()> on_close_async;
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
    GoalStorageLedger goal_storage;

    mutable std::mutex mutex;
    std::condition_variable cv;
    bool shutdown_requested{false};
    bool shutdown_complete{false};
    std::optional<Error> first_error;
    std::uint64_t next_entity_id{1};
    std::vector<std::weak_ptr<EntityBacking>> entities;
    std::vector<std::weak_ptr<ExecutorBacking>> executors;

    Backing(ContextOptions opts, std::unique_ptr<dmw::Context> ctx)
    : options(std::move(opts)),
      dmw_context(std::move(ctx)),
      ledger(options),
      goal_storage(options.max_goal_storage_bytes, options.max_goal_storage_bytes_per_server) {}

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
    std::atomic<std::size_t> active_work_count{0};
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
    std::size_t protocol_work_used{0};
    std::size_t ordinary_protocol_work_used{0};
    std::size_t cancel_protocol_work_used{0};

    struct ProtocolWorkTicket {
        std::weak_ptr<ExecutorBacking> exec;
        AdmissionLedger::WorkClass kind{AdmissionLedger::WorkClass::Ordinary};
        bool active{false};

        ProtocolWorkTicket() noexcept = default;
        ProtocolWorkTicket(std::weak_ptr<ExecutorBacking> e, AdmissionLedger::WorkClass k) noexcept
        : exec(std::move(e)), kind(k), active(true) {}
        ~ProtocolWorkTicket() noexcept { release(); }
        ProtocolWorkTicket(const ProtocolWorkTicket&) = delete;
        ProtocolWorkTicket& operator=(const ProtocolWorkTicket&) = delete;
        ProtocolWorkTicket(ProtocolWorkTicket&& other) noexcept
        : exec(std::move(other.exec)), kind(other.kind), active(std::exchange(other.active, false)) {}
        ProtocolWorkTicket& operator=(ProtocolWorkTicket&& other) noexcept {
            if (this != &other) {
                release();
                exec = std::move(other.exec);
                kind = other.kind;
                active = std::exchange(other.active, false);
            }
            return *this;
        }
        void release() noexcept;
    };

    Result<ProtocolWorkTicket> reserve_protocol_ticket(AdmissionLedger::WorkClass kind);

    std::vector<std::shared_ptr<NodeBacking>> attached_nodes;
    std::map<std::uint64_t, RegisteredWaitable> registered_waitables;
    std::size_t round_robin_cursor{0};

    std::deque<std::function<void()>> control_queue;
    std::deque<std::function<void()>> user_queue;
    std::uint64_t next_stop_hook_id{1};
    std::map<std::uint64_t, std::function<void(Error)>> stop_hooks;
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
    Result<void> remove_node(const std::shared_ptr<NodeBacking>& node, bool allow_busy = false);
    bool is_node_attached_to_this(const std::shared_ptr<NodeBacking>& node) const noexcept;
    void attach_waitable_from_node(
        const std::shared_ptr<NodeBacking>& node,
        const std::shared_ptr<WaitableBinding>& binding);
    void detach_waitable(std::uint64_t binding_id);

    Result<void> wake() noexcept;
    Result<void> post(std::function<void()> work);
    void post_control(std::function<void()> work) noexcept;
    Result<void> post_control_checked(std::function<void()> work);
    bool is_accepting_work() const noexcept;
    void register_stop_hook(std::function<void()> hook);
    Result<std::uint64_t> try_register_stop_hook(std::function<void(Error)> hook);
    void unregister_stop_hook(std::uint64_t id) noexcept;
    std::uint64_t schedule_deadline(
        std::chrono::steady_clock::time_point due, std::function<void()> fn);
    void cancel_deadline(std::uint64_t seq) noexcept;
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
