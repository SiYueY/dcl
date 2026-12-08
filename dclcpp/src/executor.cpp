#include "internal.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace dclcpp {

struct SingleThreadedExecutor::Backing {
    std::shared_ptr<ExecutorBacking> impl;
};

ExecutorBacking::~ExecutorBacking() noexcept {
    try {
        (void)shutdown(WaitTimeout::infinite());
    } catch (...) {
    }
}

Result<void> ExecutorBacking::wake() noexcept {
    if (wake_guard) {
        return wake_guard->trigger();
    }
    return Result<void>::success();
}

void ExecutorBacking::ProtocolWorkTicket::release() noexcept {
    if (!active) return;
    active = false;
    if (auto e = exec.lock()) {
        std::lock_guard<std::mutex> lock(e->mutex);
        if (e->protocol_work_used > 0) --e->protocol_work_used;
        if (kind == AdmissionLedger::WorkClass::Ordinary) {
            if (e->ordinary_protocol_work_used > 0) --e->ordinary_protocol_work_used;
        } else if (kind == AdmissionLedger::WorkClass::Cancel) {
            if (e->cancel_protocol_work_used > 0) --e->cancel_protocol_work_used;
        }
    }
    exec.reset();
}

Result<ExecutorBacking::ProtocolWorkTicket> ExecutorBacking::reserve_protocol_ticket(
    AdmissionLedger::WorkClass kind) {
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::Stopping || state == State::Stopped) {
            return Result<ProtocolWorkTicket>::failure(
                Error(ErrorCode::InvalidState, "Executor is stopping or stopped"));
        }
        bool ok = protocol_work_used < options.max_protocol_work;
        if (ok && kind == AdmissionLedger::WorkClass::Ordinary) {
            ok = ordinary_protocol_work_used <
                 (options.max_protocol_work - options.reserved_goal_cancel_work);
        }
        if (ok && kind != AdmissionLedger::WorkClass::Cancel) {
            const std::size_t non_cancel_used = protocol_work_used - cancel_protocol_work_used;
            ok = non_cancel_used < (options.max_protocol_work - options.reserved_cancel_work);
        }
        if (ok) {
            ++protocol_work_used;
            if (kind == AdmissionLedger::WorkClass::Ordinary) {
                ++ordinary_protocol_work_used;
            } else if (kind == AdmissionLedger::WorkClass::Cancel) {
                ++cancel_protocol_work_used;
            }
            return Result<ProtocolWorkTicket>::success(
                ProtocolWorkTicket(weak_from_this(), kind));
        }
    }
    return Result<ProtocolWorkTicket>::failure(
        Error(ErrorCode::ResourceExhausted, "Executor protocol work capacity exhausted"));
}

Result<void> ExecutorBacking::post(std::function<void()> work) {
    if (!work) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Posted work must not be empty"));
    }
    if (!context || context->is_shutdown()) {
        return Result<void>::failure(Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto leased = context->ledger.reserve(1, 0, false);
    if (!leased) {
        return Result<void>::failure(std::move(leased.error()));
    }
    auto shared_lease = std::make_shared<AdmissionLedger::Lease>(std::move(leased.value()));
    auto wrapped = [fn = std::move(work), shared_lease]() mutable {
        struct Guard {
            std::shared_ptr<AdmissionLedger::Lease> l;
            ~Guard() noexcept {
                if (l) l->release();
            }
        } g{std::move(shared_lease)};
        fn();
    };
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::Stopping || state == State::Stopped ||
            (context && context->is_shutdown())) {
            return Result<void>::failure(
                Error(ErrorCode::InvalidState, "Executor is stopping or stopped"));
        }
        user_queue.push_back(std::move(wrapped));
    }
    (void)wake();
    return Result<void>::success();
}

void ExecutorBacking::post_control(std::function<void()> work) noexcept {
    if (!work) return;
    try {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (state == State::Stopped) return;
            control_queue.push_back(std::move(work));
        }
        (void)wake();
    } catch (...) {
    }
}

Result<void> ExecutorBacking::post_control_checked(std::function<void()> work) {
    if (!work) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Control work must not be empty"));
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::Stopping || state == State::Stopped ||
            (context && context->is_shutdown())) {
            return Result<void>::failure(
                Error(ErrorCode::InvalidState, "Executor is stopping or stopped"));
        }
        control_queue.push_back(std::move(work));
    }
    (void)wake();
    return Result<void>::success();
}

bool ExecutorBacking::is_accepting_work() const noexcept {
    if (context && context->is_shutdown()) return false;
    std::lock_guard<std::mutex> lock(mutex);
    return state == State::Created || state == State::Running;
}

void ExecutorBacking::register_stop_hook(std::function<void()> hook) {
    if (!hook) return;
    bool invoke_now = false;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::Stopping || state == State::Stopped) {
            invoke_now = true;
        } else {
            const std::uint64_t id = next_stop_hook_id++;
            stop_hooks.emplace(id, [h = std::move(hook)](const Error&) { h(); });
        }
    }
    if (invoke_now) {
        try {
            hook();
        } catch (...) {
        }
    }
}

Result<std::uint64_t> ExecutorBacking::try_register_stop_hook(std::function<void(Error)> hook) {
    if (!hook) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::InvalidArgument, "Stop hook must not be empty"));
    }
    if (context && context->is_shutdown()) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    std::lock_guard<std::mutex> lock(mutex);
    if (state == State::Stopping || state == State::Stopped) {
        return Result<std::uint64_t>::failure(
            Error(ErrorCode::InvalidState, "Executor is stopping or stopped"));
    }
    const std::uint64_t id = next_stop_hook_id++;
    stop_hooks.emplace(id, std::move(hook));
    return Result<std::uint64_t>::success(id);
}

void ExecutorBacking::unregister_stop_hook(std::uint64_t id) noexcept {
    if (id == 0) return;
    std::lock_guard<std::mutex> lock(mutex);
    stop_hooks.erase(id);
}

std::uint64_t ExecutorBacking::schedule_deadline(
    std::chrono::steady_clock::time_point due, std::function<void()> fn) {
    if (!fn) return 0;
    std::uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::Stopped) return 0;
        seq = next_deadline_seq++;
        deadlines.push_back(DeadlineTask{due, seq, std::move(fn)});
    }
    (void)wake();
    return seq;
}

void ExecutorBacking::cancel_deadline(std::uint64_t seq) noexcept {
    if (seq == 0) return;
    std::lock_guard<std::mutex> lock(mutex);
    deadlines.erase(
        std::remove_if(deadlines.begin(), deadlines.end(),
                       [seq](const DeadlineTask& task) { return task.seq == seq; }),
        deadlines.end());
}

Result<void> ExecutorBacking::add_node(const std::shared_ptr<NodeBacking>& node) {
    if (!node) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "Node must not be null"));
    }
    if (node->context.get() != context.get()) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Node belongs to a different Context"));
    }
    std::vector<std::shared_ptr<WaitableBinding>> node_waitables;
    std::uint64_t new_gen = 0;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::Stopping || state == State::Stopped) {
            return Result<void>::failure(
                Error(ErrorCode::InvalidState, "Executor is stopping or stopped"));
        }
        std::lock_guard<std::mutex> nlock(node->mutex);
        if (auto existing = node->attached_executor.lock()) {
            return Result<void>::failure(
                Error(ErrorCode::Busy, "Node is already attached to an Executor"));
        }
        std::size_t action_servers_needed = 0;
        for (const auto& wb : node->waitables) {
            if (wb->is_action_server) ++action_servers_needed;
        }
        if (reserved_cancel_servers + action_servers_needed > options.reserved_cancel_work) {
            return Result<void>::failure(Error(
                ErrorCode::ResourceExhausted,
                "Executor reserved_cancel_work exhausted for ActionServer attach"));
        }
        reserved_cancel_servers += action_servers_needed;
        new_gen = ++node->attachment_generation;
        node->attached_executor = weak_from_this();
        node_waitables = node->waitables;
        attached_nodes.push_back(node);
    }

    for (const auto& wb : node_waitables) {
        attach_waitable_from_node(node, wb);
    }
    (void)new_gen;
    (void)wake();
    return Result<void>::success();
}

bool ExecutorBacking::is_node_attached_to_this(const std::shared_ptr<NodeBacking>& node) const noexcept {
    if (!node) return false;
    std::lock_guard<std::mutex> nlock(node->mutex);
    auto cur = node->attached_executor.lock();
    return cur.get() == this;
}

Result<void> ExecutorBacking::remove_node(
    const std::shared_ptr<NodeBacking>& node, bool allow_busy) {
    if (!node) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "Node must not be null"));
    }
    std::vector<std::uint64_t> binding_ids;
    {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = std::find(attached_nodes.begin(), attached_nodes.end(), node);
        if (it == attached_nodes.end()) {
            return Result<void>::failure(
                Error(ErrorCode::NotFound, "Node is not attached to this Executor"));
        }
        if (!allow_busy && node->active_work_count.load(std::memory_order_acquire) > 0) {
            return Result<void>::failure(Error(
                ErrorCode::Busy,
                "Cannot remove Node while active pending operations remain on this attachment"));
        }
        attached_nodes.erase(it);
        std::lock_guard<std::mutex> nlock(node->mutex);
        ++node->attachment_generation;
        node->attached_executor.reset();
        for (const auto& wb : node->waitables) {
            binding_ids.push_back(wb->binding_id);
            if (wb->is_action_server && reserved_cancel_servers > 0) {
                --reserved_cancel_servers;
            }
        }
    }
    for (std::uint64_t id : binding_ids) {
        detach_waitable(id);
    }
    (void)wake();
    return Result<void>::success();
}

void ExecutorBacking::attach_waitable_from_node(
    const std::shared_ptr<NodeBacking>& node, const std::shared_ptr<WaitableBinding>& binding) {
    if (!binding || !binding->attach_fn || !wait_set) return;
    std::uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> nlock(node->mutex);
        gen = node->attachment_generation;
    }
    auto reg = binding->attach_fn(*wait_set);
    if (!reg) return;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::Stopped) {
            (void)wait_set->remove(reg.value());
            return;
        }
        registered_waitables[binding->binding_id] =
            RegisteredWaitable{node, binding, reg.value(), gen};
    }
    (void)wake();
}

void ExecutorBacking::detach_waitable(std::uint64_t binding_id) {
    std::optional<dmw::WaitableRegistration> reg;
    {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = registered_waitables.find(binding_id);
        if (it != registered_waitables.end()) {
            reg = it->second.registration;
            registered_waitables.erase(it);
        }
    }
    if (reg && wait_set) {
        (void)wait_set->remove(*reg);
    }
}

bool ExecutorBacking::run_control_and_deadlines_once() {
    bool did_any = false;
    std::vector<std::function<void()>> batch;
    {
        std::lock_guard<std::mutex> lock(mutex);
        const std::size_t cap = std::max<std::size_t>(1, options.max_dispatch_per_spin);
        while (!control_queue.empty() && batch.size() < cap) {
            batch.push_back(std::move(control_queue.front()));
            control_queue.pop_front();
        }
        const auto now = std::chrono::steady_clock::now();
        for (auto it = deadlines.begin(); it != deadlines.end();) {
            if (it->due <= now && batch.size() < cap) {
                batch.push_back(std::move(it->fn));
                it = deadlines.erase(it);
            } else {
                ++it;
            }
        }
        if (state != State::Stopping && state != State::Stopped) {
            while (!user_queue.empty() && batch.size() < cap) {
                batch.push_back(std::move(user_queue.front()));
                user_queue.pop_front();
            }
        }
    }
    for (auto& fn : batch) {
        did_any = true;
        try {
            fn();
        } catch (...) {
        }
    }
    return did_any;
}

bool ExecutorBacking::run_one_spin_iteration(
    std::optional<std::chrono::steady_clock::time_point> caller_deadline,
    bool poll_only,
    const std::shared_ptr<api_private::FutureStateBase>& stop_future,
    bool& did_work,
    Result<void>& error_out) {
    did_work = false;
    if (stop_future && stop_future->ready()) return false;

    if (run_control_and_deadlines_once()) {
        did_work = true;
        return true;
    }

    if (stop_future && stop_future->ready()) return false;

    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::Stopping || state == State::Stopped) {
            return false;
        }
    }

    // Compute wait timeout = min(caller_deadline, earliest scheduled deadline).
    WaitTimeout effective = poll_only ? WaitTimeout::poll() : WaitTimeout::infinite();
    std::optional<std::chrono::steady_clock::time_point> earliest;
    if (caller_deadline) earliest = caller_deadline;
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& d : deadlines) {
            if (!earliest || d.due < *earliest) earliest = d.due;
        }
    }
    if (!poll_only && earliest) {
        const auto now = std::chrono::steady_clock::now();
        if (*earliest <= now) {
            effective = WaitTimeout::poll();
        } else {
            auto ft = WaitTimeout::finite(
                std::chrono::duration_cast<std::chrono::nanoseconds>(*earliest - now));
            effective = ft ? ft.value() : WaitTimeout::poll();
        }
    }

    auto waited = wait_set->wait(effective);
    if (!waited) {
        if (waited.error().code() == ErrorCode::ContextShutdown) {
            std::lock_guard<std::mutex> lock(mutex);
            if (state != State::Stopped) state = State::Stopping;
            return false;
        }
        error_out = Result<void>::failure(waited.error());
        return false;
    }

    if (waited.value().status() == dmw::WaitStatus::Ready) {
        std::vector<std::function<void()>> to_dispatch;
        {
            std::lock_guard<std::mutex> lock(mutex);
            std::vector<std::pair<std::uint64_t, std::function<void()>>> eligible;
            for (const auto& entry : waited.value().ready()) {
                if (entry.registration == wake_registration) {
                    continue;
                }
                for (const auto& [bid, rw] : registered_waitables) {
                    if (rw.registration == entry.registration) {
                        bool gen_ok = true;
                        if (auto nb = rw.node.lock()) {
                            std::lock_guard<std::mutex> nlock(nb->mutex);
                            gen_ok = (nb->attachment_generation == rw.generation);
                        } else {
                            gen_ok = false;
                        }
                        if (gen_ok && rw.binding && rw.binding->dispatch_fn) {
                            eligible.emplace_back(bid, rw.binding->dispatch_fn);
                        }
                        break;
                    }
                }
            }
            if (!eligible.empty()) {
                const std::size_t n = eligible.size();
                const std::size_t start = round_robin_cursor % n;
                const std::size_t cap = std::min<std::size_t>(n, options.max_dispatch_per_spin);
                for (std::size_t i = 0; i < cap; ++i) {
                    to_dispatch.push_back(std::move(eligible[(start + i) % n].second));
                }
                round_robin_cursor = (start + cap) % n;
            }
        }
        for (auto& fn : to_dispatch) {
            did_work = true;
            try {
                fn();
            } catch (...) {
            }
        }
    }

    // Drain any control work posted by wake or dispatch.
    if (run_control_and_deadlines_once()) {
        did_work = true;
    }
    return true;
}

void ExecutorBacking::drain_stopping_locked(
    std::unique_lock<std::mutex>& lock,
    std::optional<std::chrono::steady_clock::time_point> deadline) {
    // First fail any registered pending operations (with cancelled()==false) so their
    // control callbacks can drain cleanly before STOPPED.
    if (!stop_hooks.empty()) {
        std::map<std::uint64_t, std::function<void(Error)>> hooks;
        hooks.swap(stop_hooks);
        const bool ctx_down = context && context->is_shutdown();
        const Error stop_err = ctx_down
            ? Error(ErrorCode::ContextShutdown, "Context shut down before operation completed")
            : Error(ErrorCode::Interrupted, "Executor stopped before operation completed");
        lock.unlock();
        for (auto& [_, h] : hooks) {
            try {
                if (h) h(stop_err);
            } catch (...) {
            }
        }
        lock.lock();
    }
    while (true) {
        if (deadline && std::chrono::steady_clock::now() >= *deadline) break;
        bool has_control = !control_queue.empty();
        if (!has_control) break;
        std::deque<std::function<void()>> batch;
        batch.swap(control_queue);
        lock.unlock();
        for (auto& fn : batch) {
            try {
                fn();
            } catch (...) {
            }
        }
        lock.lock();
    }
    user_queue.clear();
    deadlines.clear();
    if (control_queue.empty()) {
        state = State::Stopped;
    }
}

Result<void> ExecutorBacking::request_shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::Stopped) return Result<void>::success();
        state = State::Stopping;
    }
    (void)wake();
    cv.notify_all();
    return Result<void>::success();
}

Result<void> ExecutorBacking::shutdown(WaitTimeout timeout) {
    if (ActiveSpinScope::is_in_context_spin(context.get())) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidState,
            "Cannot call Executor::shutdown inside an active spin owner of the same Context"));
    }
    const auto has_deadline = (timeout.kind() == WaitTimeout::Kind::Finite);
    const std::optional<std::chrono::steady_clock::time_point> deadline =
        has_deadline ? std::make_optional(std::chrono::steady_clock::now() + timeout.duration())
                     : std::nullopt;

    (void)request_shutdown();

    std::unique_lock<std::mutex> lock(mutex);
    if (state == State::Stopped) return Result<void>::success();

    if (spin_claimed) {
        const auto done = [&] { return !spin_claimed || state == State::Stopped; };
        if (timeout.kind() == WaitTimeout::Kind::Poll) {
            if (!done()) {
                return Result<void>::failure(
                    Error(ErrorCode::Timeout, "Executor spin owner is still active"));
            }
        } else if (timeout.kind() == WaitTimeout::Kind::Infinite) {
            cv.wait(lock, done);
        } else {
            if (!cv.wait_until(lock, *deadline, done)) {
                return Result<void>::failure(
                    Error(ErrorCode::Timeout, "Timed out waiting for Executor shutdown"));
            }
        }
    }

    if (state != State::Stopped) {
        // Acquire control-only owner to drain remaining control work safely.
        spin_claimed = true;
        owner_thread = std::this_thread::get_id();
        {
            ActiveSpinScope scope(context.get(), this);
            drain_stopping_locked(lock, deadline);
        }
        spin_claimed = false;
        owner_thread = {};
        cv.notify_all();
    }

    if (state != State::Stopped) {
        return Result<void>::failure(
            Error(ErrorCode::Timeout, "Executor shutdown deadline reached while STOPPING"));
    }

    // Detach waitables from WaitSet but keep Node objects usable for safe re-attach.
    auto regs = std::move(registered_waitables);
    registered_waitables.clear();
    auto nodes = std::move(attached_nodes);
    attached_nodes.clear();
    reserved_cancel_servers = 0;
    lock.unlock();

    for (auto& n : nodes) {
        std::lock_guard<std::mutex> nlock(n->mutex);
        ++n->attachment_generation;
        n->attached_executor.reset();
    }
    if (wait_set) {
        for (auto& [_, rw] : regs) {
            (void)wait_set->remove(rw.registration);
        }
        (void)wait_set->remove(wake_registration);
    }
    return Result<void>::success();
}

Result<void> ExecutorBacking::spin() {
    if (ActiveSpinScope::is_in_context_spin(context.get())) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidState, "Recursive spin within same Context is forbidden"));
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::Stopping || state == State::Stopped) {
            return Result<void>::failure(
                Error(ErrorCode::Interrupted, "Executor is stopping or stopped"));
        }
        if (spin_claimed) {
            return Result<void>::failure(
                Error(ErrorCode::Busy, "Executor already has an active spin owner"));
        }
        spin_claimed = true;
        owner_thread = std::this_thread::get_id();
        state = State::Running;
    }

    Result<void> outcome = Result<void>::success();
    {
        ActiveSpinScope scope(context.get(), this);
        while (true) {
            bool did_work = false;
            Result<void> err = Result<void>::success();
            if (!run_one_spin_iteration(std::nullopt, false, nullptr, did_work, err)) {
                if (!err) outcome = std::move(err);
                break;
            }
        }
    }

    {
        std::unique_lock<std::mutex> lock(mutex);
        if (state == State::Stopping) {
            ActiveSpinScope scope(context.get(), this);
            drain_stopping_locked(lock, std::nullopt);
        } else if (state == State::Running) {
            state = State::Created;
        }
        spin_claimed = false;
        owner_thread = {};
    }
    cv.notify_all();
    return outcome;
}

Result<bool> ExecutorBacking::spin_once(WaitTimeout timeout) {
    if (ActiveSpinScope::is_in_context_spin(context.get())) {
        return Result<bool>::failure(
            Error(ErrorCode::InvalidState, "Recursive spin_once within same Context is forbidden"));
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::Stopping || state == State::Stopped) {
            return Result<bool>::failure(
                Error(ErrorCode::Interrupted, "Executor is stopping or stopped"));
        }
        if (spin_claimed) {
            return Result<bool>::failure(
                Error(ErrorCode::Busy, "Executor already has an active spin owner"));
        }
        spin_claimed = true;
        owner_thread = std::this_thread::get_id();
        state = State::Running;
    }

    const bool poll_only = (timeout.kind() == WaitTimeout::Kind::Poll);
    const std::optional<std::chrono::steady_clock::time_point> deadline =
        (timeout.kind() == WaitTimeout::Kind::Finite)
            ? std::make_optional(std::chrono::steady_clock::now() + timeout.duration())
            : std::nullopt;

    bool did_work = false;
    Result<void> err = Result<void>::success();
    {
        ActiveSpinScope scope(context.get(), this);
        (void)run_one_spin_iteration(deadline, poll_only, nullptr, did_work, err);
    }

    bool stopped_or_stopping = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        if (state == State::Stopping) {
            stopped_or_stopping = true;
            ActiveSpinScope scope(context.get(), this);
            drain_stopping_locked(lock, std::nullopt);
        } else if (state == State::Running) {
            state = State::Created;
        }
        spin_claimed = false;
        owner_thread = {};
    }
    cv.notify_all();
    if (!err) return Result<bool>::failure(std::move(err.error()));
    if (stopped_or_stopping && !did_work) {
        if (context && context->is_shutdown()) {
            return Result<bool>::failure(
                Error(ErrorCode::ContextShutdown, "Context shut down during spin_once"));
        }
        return Result<bool>::failure(
            Error(ErrorCode::Interrupted, "Executor stopped during spin_once"));
    }
    return Result<bool>::success(did_work);
}

Result<bool> ExecutorBacking::spin_until_future_complete(
    const std::shared_ptr<api_private::FutureStateBase>& future_state, WaitTimeout timeout) {
    if (!future_state) {
        return Result<bool>::failure(Error(ErrorCode::InvalidArgument, "Future is invalid"));
    }
    // Only accept Futures belonging to this Executor.
    auto f_exec = future_state->executor_backing().lock();
    if (!f_exec || f_exec.get() != this) {
        return Result<bool>::failure(
            Error(ErrorCode::InvalidArgument, "Future does not belong to this Executor"));
    }
    if (ActiveSpinScope::is_in_context_spin(context.get())) {
        return Result<bool>::failure(Error(
            ErrorCode::InvalidState,
            "Recursive spin_until_future_complete within same Context is forbidden"));
    }
    if (future_state->ready()) {
        return Result<bool>::success(true);
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == State::Stopping || state == State::Stopped) {
            return Result<bool>::failure(
                Error(ErrorCode::Interrupted, "Executor is stopping or stopped"));
        }
        if (spin_claimed) {
            return Result<bool>::failure(
                Error(ErrorCode::Busy, "Executor already has an active spin owner"));
        }
        spin_claimed = true;
        owner_thread = std::this_thread::get_id();
        state = State::Running;
    }

    const bool poll_only = (timeout.kind() == WaitTimeout::Kind::Poll);
    const std::optional<std::chrono::steady_clock::time_point> deadline =
        (timeout.kind() == WaitTimeout::Kind::Finite)
            ? std::make_optional(std::chrono::steady_clock::now() + timeout.duration())
            : std::nullopt;

    Result<void> err = Result<void>::success();
    {
        ActiveSpinScope scope(context.get(), this);
        while (!future_state->ready()) {
            if (deadline && std::chrono::steady_clock::now() >= *deadline) break;
            bool did_work = false;
            const bool cont = run_one_spin_iteration(deadline, poll_only, future_state, did_work, err);
            if (future_state->ready()) break;
            if (!cont || poll_only) break;
        }
    }

    bool stopped_or_stopping = false;
    {
        std::unique_lock<std::mutex> lock(mutex);
        if (state == State::Stopping) {
            stopped_or_stopping = true;
            ActiveSpinScope scope(context.get(), this);
            drain_stopping_locked(lock, std::nullopt);
        } else if (state == State::Running) {
            state = State::Created;
        }
        spin_claimed = false;
        owner_thread = {};
    }
    cv.notify_all();

    if (future_state->ready()) return Result<bool>::success(true);
    if (!err) return Result<bool>::failure(std::move(err.error()));
    if (stopped_or_stopping) {
        if (context && context->is_shutdown()) {
            return Result<bool>::failure(Error(
                ErrorCode::ContextShutdown, "Context shut down before Future completed"));
        }
        return Result<bool>::failure(
            Error(ErrorCode::Interrupted, "Executor stopped before Future completed"));
    }
    return Result<bool>::success(false);
}

Result<std::shared_ptr<SingleThreadedExecutor>> SingleThreadedExecutor::create(
    std::shared_ptr<Context> context, const ExecutorOptions& options) {
    if (!context) {
        return Result<std::shared_ptr<SingleThreadedExecutor>>::failure(
            Error(ErrorCode::InvalidArgument, "Context must not be null"));
    }
    auto valid = validate_executor_options(options);
    if (!valid) {
        return Result<std::shared_ptr<SingleThreadedExecutor>>::failure(std::move(valid.error()));
    }
    auto ctx_backing = ContextAccess::get(*context);
    if (!ctx_backing || !ctx_backing->dmw_context || ctx_backing->is_shutdown()) {
        return Result<std::shared_ptr<SingleThreadedExecutor>>::failure(
            Error(ErrorCode::ContextShutdown, "Context is shut down"));
    }
    auto ws = ctx_backing->dmw_context->create_wait_set();
    if (!ws) {
        return Result<std::shared_ptr<SingleThreadedExecutor>>::failure(std::move(ws.error()));
    }
    auto guard = ctx_backing->dmw_context->create_guard_condition();
    if (!guard) {
        return Result<std::shared_ptr<SingleThreadedExecutor>>::failure(std::move(guard.error()));
    }
    auto reg = ws.value()->add(*guard.value());
    if (!reg) {
        return Result<std::shared_ptr<SingleThreadedExecutor>>::failure(std::move(reg.error()));
    }

    auto exec_impl = std::make_shared<ExecutorBacking>(
        ctx_backing, options, std::move(ws.value()), std::move(guard.value()), reg.value());
    ctx_backing->register_executor(exec_impl);

    auto facade = std::shared_ptr<SingleThreadedExecutor>(new SingleThreadedExecutor());
    facade->backing_ = std::make_shared<Backing>();
    facade->backing_->impl = std::move(exec_impl);
    return Result<std::shared_ptr<SingleThreadedExecutor>>::success(std::move(facade));
}

SingleThreadedExecutor::~SingleThreadedExecutor() noexcept {
    if (backing_ && backing_->impl) {
        try {
            (void)backing_->impl->request_shutdown();
        } catch (...) {
        }
    }
}

Result<void> SingleThreadedExecutor::add_node(std::shared_ptr<Node> node) {
    if (!backing_ || !backing_->impl) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Executor has no backing"));
    }
    if (!node) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "Node must not be null"));
    }
    return backing_->impl->add_node(NodeAccess::backing(*node));
}

Result<void> SingleThreadedExecutor::remove_node(const std::shared_ptr<Node>& node) {
    if (!backing_ || !backing_->impl) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Executor has no backing"));
    }
    if (!node) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "Node must not be null"));
    }
    return backing_->impl->remove_node(NodeAccess::backing(*node));
}

Result<void> SingleThreadedExecutor::spin() {
    if (!backing_ || !backing_->impl) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Executor has no backing"));
    }
    return backing_->impl->spin();
}

Result<bool> SingleThreadedExecutor::spin_once(WaitTimeout timeout) {
    if (!backing_ || !backing_->impl) {
        return Result<bool>::failure(Error(ErrorCode::InvalidState, "Executor has no backing"));
    }
    return backing_->impl->spin_once(timeout);
}

Result<void> SingleThreadedExecutor::wake() {
    if (!backing_ || !backing_->impl) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Executor has no backing"));
    }
    return backing_->impl->wake();
}

Result<void> SingleThreadedExecutor::request_shutdown() {
    if (!backing_ || !backing_->impl) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Executor has no backing"));
    }
    return backing_->impl->request_shutdown();
}

Result<void> SingleThreadedExecutor::shutdown(WaitTimeout timeout) {
    if (!backing_ || !backing_->impl) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Executor has no backing"));
    }
    return backing_->impl->shutdown(timeout);
}

Result<void> SingleThreadedExecutor::post(std::function<void()> work) {
    if (!backing_ || !backing_->impl) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Executor has no backing"));
    }
    return backing_->impl->post(std::move(work));
}

namespace api_private {

Result<bool> spin_until_future_complete_erased(
    SingleThreadedExecutor& executor,
    const std::shared_ptr<FutureStateBase>& state,
    WaitTimeout timeout) {
    if (!executor.backing_ || !executor.backing_->impl) {
        return Result<bool>::failure(Error(ErrorCode::InvalidState, "Executor has no backing"));
    }
    return executor.backing_->impl->spin_until_future_complete(state, timeout);
}

Result<void> bind_future_to_executor(
    SingleThreadedExecutor& executor,
    const std::shared_ptr<FutureStateBase>& state,
    std::function<void()> on_cancel,
    std::function<void()> on_executor_stop) {
    if (!executor.backing_ || !executor.backing_->impl) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Executor has no backing"));
    }
    if (!state) {
        return Result<void>::failure(Error(ErrorCode::InvalidArgument, "Future state is null"));
    }
    auto exec = executor.backing_->impl;
    state->set_owner(
        exec->context, exec,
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
        std::move(on_cancel));
    if (on_executor_stop) {
        exec->register_stop_hook(std::move(on_executor_stop));
    }
    return Result<void>::success();
}

}  // namespace api_private

}  // namespace dclcpp
