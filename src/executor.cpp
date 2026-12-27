#include "utils.hpp"
#include "executor.hpp"

#include "callback_scope.hpp"
#include "client.hpp"
#include "node.hpp"
#include "waitable.hpp"

#include <fastdds/dds/core/condition/WaitSet.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace dds {

namespace {

eprosima::fastrtps::Duration_t to_duration(dclcpp::Duration duration) {
    if (duration.count() <= 0) return eprosima::fastrtps::Duration_t(0, 0);
    return eprosima::fastrtps::Duration_t(
        static_cast<int32_t>(duration.count() / 1000000000LL),
        static_cast<uint32_t>(duration.count() % 1000000000LL));
}

}  // namespace

struct Executor::Schedule {
    std::vector<std::weak_ptr<Waitable>> waitables;
    std::vector<std::weak_ptr<Client>> clients;
    eprosima::fastdds::dds::WaitSet waitset;
};

Executor::~Executor() = default;

std::shared_ptr<Executor> Executor::acquire(const std::shared_ptr<Context>& ctx) {
    if (!ctx) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context unavailable");
    ;
    std::lock_guard<std::mutex> lock(ctx->mu_);
    if (ctx->closed_) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
    ;
    ;
    if (ctx->executor_ && !ctx->executor_->is_closed()) return ctx->executor_;
    auto exec = std::shared_ptr<Executor>(new Executor());
    exec->context_ = ctx;
    ctx->executor_ = exec;
    return exec;
}

void Executor::invalidate_schedule() noexcept {
    try {
        schedule_.reset();
        cursor_ = 0;
    } catch (...) {
    }
}

void Executor::ensure_schedule() {
    if (schedule_) return;
    auto schedule = std::make_shared<Schedule>();
    (void)schedule->waitset.attach_condition(guard_);
    for (auto& node : nodes_) {
        if (!node) continue;
        for (auto& waitable : node->waitables()) {
            if (!waitable) continue;
            waitable->add_to_wait_set(schedule->waitset);
            schedule->waitables.emplace_back(waitable);
        }
        for (auto& client : node->clients()) {
            if (client) schedule->clients.emplace_back(client);
        }
    }
    schedule_ = std::move(schedule);
}

void Executor::wake() noexcept {
    try {
        auto ctx = context_.lock();
        if (!ctx) return;
        std::lock_guard<std::mutex> lock(ctx->mu_);
        if (!ctx->spin_owned_ || closed_.load() || stopped_.load()) return;
        (void)guard_.set_trigger_value(true);
    } catch (...) {
    }
}

void Executor::add_node(const std::shared_ptr<Node>& node) {
    auto ctx = context_.lock();
    auto self = shared_from_this();
    if (!ctx || !node)
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "node must not be null");
    ;
    if (in_callback())
        throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "add node from callback");
    ;
    std::lock_guard<std::mutex> lock(ctx->mu_);
    if (ctx->closed_) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
    ;
    if (ctx->maintenance_ || ctx->spin_owned_)
        throw dclcpp::Error(dclcpp::ErrorCode::PreconditionNotMet, "context busy or spinning");
    ;
    if (!node->is_usable())
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "node is closed");
    ;
    if (node->context().lock() != ctx)
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "node belongs to different context");
    ;
    if (node->executor())
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "node already attached");
    ;
    if (closed_.load())
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "executor is closed");
    ;
    node->attach_executor(self);
    nodes_.push_back(node);
    invalidate_schedule();
}

void Executor::remove_node(const std::shared_ptr<Node>& node) {
    auto ctx = context_.lock();
    auto self = shared_from_this();
    if (!ctx || !node)
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "node must not be null");
    ;
    if (in_callback())
        throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "remove node from callback");
    ;
    std::vector<std::shared_ptr<Client>> clients;
    {
        std::lock_guard<std::mutex> lock(ctx->mu_);
        if (ctx->closed_)
            throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
        ;
        if (ctx->maintenance_ || ctx->spin_owned_)
            throw dclcpp::Error(dclcpp::ErrorCode::PreconditionNotMet, "context busy or spinning");
        ;
        auto it = std::find(nodes_.begin(), nodes_.end(), node);
        if (it == nodes_.end() || node->executor() != self) {
            throw dclcpp::Error(dclcpp::ErrorCode::PreconditionNotMet, "node not attached");
            ;
        }
        nodes_.erase(it);
        node->release_executor();
        invalidate_schedule();
        for (auto& client : node->clients())
            if (client) clients.push_back(client);
    }
    for (auto& client : clients)
        client->terminalize_pending(
            dclcpp::RequestState::Cancelled, dclcpp::ErrorCode::Cancelled,
            "node removed from executor");
}

void Executor::forget_node(const std::shared_ptr<Node>& node) noexcept {
    try {
        auto it = std::find(nodes_.begin(), nodes_.end(), node);
        if (it != nodes_.end()) nodes_.erase(it);
        invalidate_schedule();
    } catch (...) {
    }
}

void Executor::shutdown_from_context() noexcept {
    closed_.store(true);
    stopped_.store(false);
    (void)guard_.set_trigger_value(false);
    invalidate_schedule();
    nodes_.clear();
}

std::vector<std::shared_ptr<Client>> Executor::clients() const {
    std::vector<std::shared_ptr<Client>> result;
    for (auto& node : nodes_) {
        for (auto& client : node->clients())
            if (client) result.push_back(client);
    }
    return result;
}

void Executor::terminalize_stopped_clients(const std::vector<std::shared_ptr<Client>>& clients) {
    for (auto& client : clients) {
        if (!client) continue;
        client->terminalize_pending(
            dclcpp::RequestState::Stopped, dclcpp::ErrorCode::NotEnabled, "executor stopped");
    }
}

std::optional<std::chrono::steady_clock::time_point> Executor::sweep_deadlines(
    const std::vector<std::shared_ptr<Client>>& clients) {
    const auto current = std::chrono::steady_clock::now();
    std::optional<std::chrono::steady_clock::time_point> next_deadline;
    for (auto& client : clients) {
        if (!client || !client->has_pending()) continue;
        auto candidate = client->sweep_deadlines(current);
        if (candidate && (!next_deadline || *candidate < *next_deadline)) {
            next_deadline = candidate;
        }
    }
    return next_deadline;
}

void Executor::request_stop() {
    auto ctx = context_.lock();
    if (!ctx) return;
    eprosima::fastrtps::types::ReturnCode_t trigger_rc =
        eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
    bool trigger_attempted = false;
    {
        std::lock_guard<std::mutex> lock(ctx->mu_);
        if (stopped_.load()) return;
        stopped_.store(true);
        if (ctx->spin_owned_) {
            trigger_attempted = true;
            trigger_rc = guard_.set_trigger_value(true);
        }
    }
    terminalize_stopped_clients(clients());
    if (trigger_attempted && trigger_rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
        throw dclcpp::Error(
            Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(trigger_rc())),
            "guard trigger failed");
        ;
    }
}

void Executor::reset_stop() {
    auto ctx = context_.lock();
    if (!ctx) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "executor is closed");
    ;
    if (in_callback())
        throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "reset_stop from callback");
    ;
    std::lock_guard<std::mutex> lock(ctx->mu_);
    if (ctx->closed_) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
    ;
    if (ctx->maintenance_ || ctx->spin_owned_)
        throw dclcpp::Error(dclcpp::ErrorCode::PreconditionNotMet, "context busy or spinning");
    ;
    stopped_.store(false);
    (void)guard_.set_trigger_value(false);
}

void Executor::close() {
    auto ctx = context_.lock();
    if (!ctx) return;
    if (in_callback())
        throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "executor close from callback");
    ;
    std::vector<std::shared_ptr<Client>> clients;
    {
        std::lock_guard<std::mutex> lock(ctx->mu_);
        if (ctx->closed_)
            throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
        ;
        if (ctx->maintenance_ || ctx->spin_owned_)
            throw dclcpp::Error(dclcpp::ErrorCode::PreconditionNotMet, "context busy or spinning");
        ;
        if (closed_.load()) return;
        closed_.store(true);
        invalidate_schedule();
        for (auto& node : nodes_) {
            node->release_executor();
            for (auto& client : node->clients())
                if (client) clients.push_back(client);
        }
        nodes_.clear();
        if (ctx->executor_.get() == this) ctx->executor_.reset();
    }
    for (auto& client : clients)
        client->terminalize_pending(
            dclcpp::RequestState::Cancelled, dclcpp::ErrorCode::Cancelled, "executor closed");
}

bool Executor::spin(bool once, dclcpp::Duration timeout) {
    auto ctx = context_.lock();
    if (!ctx) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "executor is closed");
    ;
    if (in_callback())
        throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "spin from callback");
    ;
    if (once) Context::validate_timeout(timeout, true);
    {
        std::lock_guard<std::mutex> lock(ctx->mu_);
        if (ctx->closed_)
            throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context is closed");
        ;
        ;
        if (closed_.load())
            throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "executor is closed");
        ;
        if (ctx->maintenance_)
            throw dclcpp::Error(
                dclcpp::ErrorCode::PreconditionNotMet, "context maintenance in progress");
        ;
        if (ctx->spin_owned_)
            throw dclcpp::Error(dclcpp::ErrorCode::PreconditionNotMet, "another spin is active");
        ;
        if (stopped_.load()) return false;
        ctx->spin_owned_ = true;
    }
    auto release = [&]() noexcept {
        try {
            std::lock_guard<std::mutex> lock(ctx->mu_);
            ctx->spin_owned_ = false;
            ctx->cv_.notify_all();
        } catch (...) {
        }
    };
    std::vector<std::shared_ptr<Waitable>> waitables;
    std::vector<std::shared_ptr<Client>> clients;
    bool progress = false;
    try {
        ensure_schedule();
        {
            const auto schedule = schedule_;
            waitables.reserve(schedule->waitables.size());
            for (auto& weak_waitable : schedule->waitables) {
                if (auto waitable = weak_waitable.lock()) waitables.push_back(std::move(waitable));
            }
            clients.reserve(schedule->clients.size());
            for (auto& weak_client : schedule->clients) {
                if (auto client = weak_client.lock()) clients.push_back(std::move(client));
            }
            const auto idle_deadline = once ? Context::deadline_after(timeout)
                                            : std::chrono::steady_clock::time_point::max();
            for (;;) {
                {
                    std::lock_guard<std::mutex> lock(ctx->mu_);
                    if (stopped_.load()) break;
                    (void)guard_.set_trigger_value(false);
                }
                const auto next_deadline = sweep_deadlines(clients);
                if (once && progress) break;
                const auto current = std::chrono::steady_clock::now();
                if (once && current >= idle_deadline) break;
                dclcpp::Duration wait = std::chrono::milliseconds(100);
                if (next_deadline) {
                    if (*next_deadline <= current) {
                        wait = dclcpp::Duration::zero();
                    } else {
                        const auto remaining =
                            std::chrono::duration_cast<dclcpp::Duration>(*next_deadline - current);
                        if (remaining < wait) wait = remaining;
                    }
                }
                if (once) {
                    const auto idle_remaining =
                        std::chrono::duration_cast<dclcpp::Duration>(idle_deadline - current);
                    if (idle_remaining <= dclcpp::Duration::zero()) break;
                    if (idle_remaining < wait) wait = idle_remaining;
                }
                eprosima::fastdds::dds::ConditionSeq active;
                const auto rc = schedule->waitset.wait(active, to_duration(wait));
                if (rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK &&
                    rc != eprosima::fastrtps::types::ReturnCode_t::RETCODE_TIMEOUT) {
                    throw dclcpp::Error(
                        Enum::from_underlying<dclcpp::ErrorCode>(static_cast<int32_t>(rc())),
                        "WaitSet wait failed");
                    ;
                }
                bool handled = false;
                for (std::size_t i = 0; i < waitables.size(); ++i) {
                    const std::size_t idx = (cursor_ + i) % waitables.size();
                    auto& waitable = waitables[idx];
                    if (stopped_.load()) break;
                    if (!waitable || !waitable->is_usable() || !waitable->is_ready()) continue;
                    if (waitable->execute()) {
                        handled = true;
                        progress = true;
                    }
                    cursor_ = (idx + 1) % waitables.size();
                    if (once && progress) break;
                }
                if (once && progress) break;
                if (!handled) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        if (stopped_.load()) terminalize_stopped_clients(clients);
        release();
        waitables.clear();
        clients.clear();
        ctx->drain_cleanup_if_idle();
        return progress;
    } catch (...) {
        release();
        waitables.clear();
        clients.clear();
        ctx->drain_cleanup_if_idle();
        throw;
    }
}
}  // namespace dds
