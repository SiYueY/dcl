#include "internal.hpp"

#include <chrono>

namespace dclcpp {

namespace {

thread_local ActiveSpinScope* g_active_spin_top = nullptr;

}  // namespace

ActiveSpinScope::ActiveSpinScope(const void* ctx, const void* exec) noexcept
: context_ptr(ctx), executor_ptr(exec), prev(g_active_spin_top) {
    g_active_spin_top = this;
}

ActiveSpinScope::~ActiveSpinScope() noexcept {
    g_active_spin_top = prev;
}

bool ActiveSpinScope::is_in_context_spin(const void* ctx) noexcept {
    if (!ctx) return false;
    for (auto* cur = g_active_spin_top; cur != nullptr; cur = cur->prev) {
        if (cur->context_ptr == ctx) return true;
    }
    return false;
}

bool ActiveSpinScope::is_in_executor_spin(const void* exec) noexcept {
    if (!exec) return false;
    for (auto* cur = g_active_spin_top; cur != nullptr; cur = cur->prev) {
        if (cur->executor_ptr == exec) return true;
    }
    return false;
}

Result<void> Entity::Backing::close() {
    std::function<void()> close_cb;
    std::function<bool()> async_close_cb;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == EntityLifecycle::Closed || state == EntityLifecycle::FaultRetained) {
            return Result<void>::success();
        }
        if (state == EntityLifecycle::Closing) {
            return Result<void>::success();
        }
        state = EntityLifecycle::Closing;
        close_cb = std::move(on_close);
        async_close_cb = std::move(on_close_async);
    }
    try {
        bool completed_sync = true;
        if (async_close_cb) {
            completed_sync = async_close_cb();
        } else if (close_cb) {
            close_cb();
        }
        if (completed_sync) {
            finish_close(std::nullopt);
        }
    } catch (const std::bad_alloc&) {
        finish_close(Error(ErrorCode::ResourceExhausted, "Allocation failed during entity close"));
        throw;
    } catch (const std::exception& e) {
        finish_close(Error(ErrorCode::ProtocolFault, e.what()));
    } catch (...) {
        finish_close(Error(ErrorCode::ProtocolFault, "Unknown exception during entity close"));
    }
    return Result<void>::success();
}

void Entity::Backing::finish_close(std::optional<Error> fault) noexcept {
    std::optional<Error> ctx_fault;
    if (auto ctx = context.lock()) {
        const auto info = ctx->shutdown_info();
        if (info.state == dmw::ShutdownState::FaultRetained) {
            ctx_fault = info.first_error.value_or(
                Error(ErrorCode::ProtocolFault, "Context entered FaultRetained"));
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (state == EntityLifecycle::Closed || state == EntityLifecycle::FaultRetained) {
            return;
        }
        if (fault && !first_error) first_error = *fault;
        if (ctx_fault && !first_error) first_error = *ctx_fault;
        state = first_error ? EntityLifecycle::FaultRetained : EntityLifecycle::Closed;
    }
    cv.notify_all();
}

Result<void> Entity::Backing::wait_closed(WaitTimeout timeout) {
    if (auto ctx = context.lock()) {
        if (ActiveSpinScope::is_in_context_spin(ctx.get())) {
            return Result<void>::failure(Error(
                ErrorCode::InvalidState,
                "Cannot call Entity::wait_closed inside an active spin owner of the same Context"));
        }
    }
    std::unique_lock<std::mutex> lock(mutex);
    const auto is_done = [&] {
        return state == EntityLifecycle::Closed || state == EntityLifecycle::FaultRetained;
    };
    if (!is_done()) {
        if (timeout.kind() == WaitTimeout::Kind::Poll) {
            return Result<void>::failure(Error(ErrorCode::Timeout, "Entity is not closed yet"));
        }
        if (timeout.kind() == WaitTimeout::Kind::Infinite) {
            cv.wait(lock, is_done);
        } else {
            const auto deadline = std::chrono::steady_clock::now() + timeout.duration();
            if (!cv.wait_until(lock, deadline, is_done)) {
                return Result<void>::failure(
                    Error(ErrorCode::Timeout, "Timed out waiting for Entity close"));
            }
        }
    }
    if (state == EntityLifecycle::FaultRetained) {
        return Result<void>::failure(first_error.value_or(
            Error(ErrorCode::ProtocolFault, "Entity closed in FaultRetained state")));
    }
    return Result<void>::success();
}

bool Entity::Backing::is_closed() const noexcept {
    std::lock_guard<std::mutex> lock(mutex);
    return state == EntityLifecycle::Closed || state == EntityLifecycle::FaultRetained;
}

dmw::ShutdownInfo Entity::Backing::shutdown_info() const {
    if (auto ctx = context.lock()) {
        auto info = ctx->shutdown_info();
        std::lock_guard<std::mutex> lock(mutex);
        if (state == EntityLifecycle::FaultRetained) {
            info.state = dmw::ShutdownState::FaultRetained;
            if (!info.first_error && first_error) info.first_error = first_error;
        }
        return info;
    }
    std::lock_guard<std::mutex> lock(mutex);
    dmw::ShutdownInfo info{};
    if (state == EntityLifecycle::Open) info.state = dmw::ShutdownState::Active;
    else if (state == EntityLifecycle::Closing) info.state = dmw::ShutdownState::ShuttingDown;
    else if (state == EntityLifecycle::Closed) info.state = dmw::ShutdownState::Destroyed;
    else info.state = dmw::ShutdownState::FaultRetained;
    info.first_error = first_error;
    info.retained_native_roots = 0;
    return info;
}

Entity::~Entity() noexcept {
    if (backing_) {
        try {
            (void)backing_->close();
        } catch (...) {
        }
    }
}

Result<void> Entity::close() {
    if (!backing_) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Entity has no backing"));
    }
    return backing_->close();
}

Result<void> Entity::wait_closed(WaitTimeout timeout) {
    if (!backing_) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Entity has no backing"));
    }
    return backing_->wait_closed(timeout);
}

bool Entity::is_closed() const noexcept {
    return !backing_ || backing_->is_closed();
}

dmw::ShutdownInfo Entity::shutdown_info() const {
    if (!backing_) {
        return dmw::ShutdownInfo{dmw::ShutdownState::Destroyed, std::nullopt, 0};
    }
    return backing_->shutdown_info();
}

namespace api_private {

void attach_entity_backing(Entity& entity, std::shared_ptr<void> backing) noexcept {
    EntityAccess::set(entity, std::static_pointer_cast<EntityBacking>(std::move(backing)));
}

std::shared_ptr<void> get_entity_backing(const Entity& entity) noexcept {
    return EntityAccess::get(entity);
}

}  // namespace api_private

}  // namespace dclcpp
