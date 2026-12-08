#include "internal.hpp"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <vector>

namespace dclcpp {

namespace api_private {

constexpr std::size_t kMaxDoneCallbacksPerFuture = 64;

struct FutureStateBase::Impl {
    mutable std::mutex mutex;
    mutable std::condition_variable cv;
    bool terminal{false};
    bool is_cancelled{false};
    std::weak_ptr<void> context_backing;
    std::weak_ptr<void> executor_backing;
    std::function<void()> wake_fn;
    std::function<Result<void>(std::function<void()>)> post_fn;
    std::function<void()> on_cancel_fn;
    std::vector<std::function<void()>> callbacks;
};

FutureStateBase::FutureStateBase() : impl(std::make_unique<Impl>()) {}

FutureStateBase::~FutureStateBase() noexcept = default;

bool FutureStateBase::ready() const noexcept {
    if (!impl) return false;
    std::lock_guard<std::mutex> lock(impl->mutex);
    return impl->terminal;
}

bool FutureStateBase::cancelled() const noexcept {
    if (!impl) return false;
    std::lock_guard<std::mutex> lock(impl->mutex);
    return impl->terminal && impl->is_cancelled;
}

void FutureStateBase::set_owner(
    std::weak_ptr<void> context_backing,
    std::weak_ptr<void> executor_backing,
    std::function<void()> wake_fn,
    std::function<Result<void>(std::function<void()>)> post_fn,
    std::function<void()> on_cancel_fn) {
    std::lock_guard<std::mutex> lock(impl->mutex);
    impl->context_backing = std::move(context_backing);
    impl->executor_backing = std::move(executor_backing);
    impl->wake_fn = std::move(wake_fn);
    impl->post_fn = std::move(post_fn);
    impl->on_cancel_fn = std::move(on_cancel_fn);
}

std::weak_ptr<void> FutureStateBase::executor_backing() const noexcept {
    std::lock_guard<std::mutex> lock(impl->mutex);
    return impl->executor_backing;
}

std::weak_ptr<void> FutureStateBase::context_backing() const noexcept {
    std::lock_guard<std::mutex> lock(impl->mutex);
    return impl->context_backing;
}

bool FutureStateBase::commit_terminal(bool is_cancelled, std::function<void()> store_result) {
    std::vector<std::function<void()>> cbs;
    std::function<void()> wake;
    std::function<Result<void>(std::function<void()>)> post;
    {
        std::lock_guard<std::mutex> lock(impl->mutex);
        if (impl->terminal) return false;
        if (store_result) store_result();
        impl->terminal = true;
        impl->is_cancelled = is_cancelled;
        cbs.swap(impl->callbacks);
        wake = impl->wake_fn;
        post = impl->post_fn;
    }
    impl->cv.notify_all();
    if (wake) {
        try {
            wake();
        } catch (...) {
        }
    }
    for (auto& cb : cbs) {
        if (post) {
            (void)post(std::move(cb));
        } else {
            try {
                cb();
            } catch (...) {
            }
        }
    }
    return true;
}

Result<bool> FutureStateBase::cancel() {
    std::function<void()> on_cancel;
    {
        std::lock_guard<std::mutex> lock(impl->mutex);
        if (impl->terminal) return Result<bool>::success(false);
        on_cancel = impl->on_cancel_fn;
    }
    const bool won = commit_terminal(true, {});
    if (won && on_cancel) {
        try {
            on_cancel();
        } catch (...) {
        }
    }
    return Result<bool>::success(won);
}

Result<bool> FutureStateBase::wait(WaitTimeout timeout) const {
    {
        std::lock_guard<std::mutex> lock(impl->mutex);
        if (impl->terminal) return Result<bool>::success(true);
        if (auto ctx = impl->context_backing.lock()) {
            if (ActiveSpinScope::is_in_context_spin(ctx.get()) &&
                timeout.kind() != WaitTimeout::Kind::Poll) {
                return Result<bool>::failure(Error(
                    ErrorCode::InvalidState,
                    "Cannot block on pending Future inside an active spin owner of the same Context"));
            }
        }
    }
    if (timeout.kind() == WaitTimeout::Kind::Poll) {
        std::lock_guard<std::mutex> lock(impl->mutex);
        return Result<bool>::success(impl->terminal);
    }
    std::unique_lock<std::mutex> lock(impl->mutex);
    if (timeout.kind() == WaitTimeout::Kind::Infinite) {
        impl->cv.wait(lock, [&] { return impl->terminal; });
        return Result<bool>::success(true);
    }
    const auto deadline = std::chrono::steady_clock::now() + timeout.duration();
    const bool done = impl->cv.wait_until(lock, deadline, [&] { return impl->terminal; });
    return Result<bool>::success(done);
}

Result<void> FutureStateBase::add_done_callback(std::function<void()> callback) {
    if (!callback) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Done callback must not be empty"));
    }
    std::shared_ptr<ContextBacking> ctx;
    {
        std::lock_guard<std::mutex> lock(impl->mutex);
        ctx = std::static_pointer_cast<ContextBacking>(impl->context_backing.lock());
    }
    std::shared_ptr<AdmissionLedger::Lease> cb_lease;
    if (ctx) {
        auto leased = ctx->ledger.reserve(1, 0, false);
        if (!leased) {
            return Result<void>::failure(std::move(leased.error()));
        }
        cb_lease = std::make_shared<AdmissionLedger::Lease>(std::move(leased.value()));
    }
    auto wrapped_cb = [cb = std::move(callback), cb_lease]() mutable {
        struct Guard {
            std::shared_ptr<AdmissionLedger::Lease> l;
            ~Guard() noexcept {
                if (l) l->release();
            }
        } g{std::move(cb_lease)};
        cb();
    };
    std::function<Result<void>(std::function<void()>)> post;
    bool already_terminal = false;
    {
        std::lock_guard<std::mutex> lock(impl->mutex);
        if (impl->terminal) {
            already_terminal = true;
            post = impl->post_fn;
        } else {
            if (impl->callbacks.size() >= kMaxDoneCallbacksPerFuture) {
                return Result<void>::failure(
                    Error(ErrorCode::ResourceExhausted, "Per-Future callback limit (64) exceeded"));
            }
            impl->callbacks.push_back(std::move(wrapped_cb));
            return Result<void>::success();
        }
    }
    if (already_terminal) {
        if (!post) {
            return Result<void>::failure(
                Error(ErrorCode::InvalidState, "Future owner is unavailable for done callback"));
        }
        auto r = post(std::move(wrapped_cb));
        if (!r) {
            return Result<void>::failure(Error(
                ErrorCode::InvalidState, "Future owner stopped; cannot schedule done callback"));
        }
    }
    return Result<void>::success();
}

}  // namespace api_private

struct Future<void>::State : api_private::FutureStateBase {
    Result<void> outcome{Result<void>::failure(Error(ErrorCode::InvalidState, "Pending"))};
};

bool Future<void>::valid() const noexcept { return static_cast<bool>(state_); }

bool Future<void>::ready() const noexcept { return state_ && state_->ready(); }

bool Future<void>::cancelled() const noexcept { return state_ && state_->cancelled(); }

Result<bool> Future<void>::cancel() {
    if (!state_) {
        return Result<bool>::failure(Error(ErrorCode::InvalidState, "Future is invalid"));
    }
    return state_->cancel();
}

Result<bool> Future<void>::wait(WaitTimeout timeout) const {
    if (!state_) {
        return Result<bool>::failure(Error(ErrorCode::InvalidState, "Future is invalid"));
    }
    return state_->wait(timeout);
}

Result<void> Future<void>::get(WaitTimeout timeout) const {
    if (!state_) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Future is invalid"));
    }
    auto waited = state_->wait(timeout);
    if (!waited) return Result<void>::failure(std::move(waited.error()));
    if (!waited.value()) {
        return Result<void>::failure(Error(ErrorCode::Timeout, "Future::get timed out"));
    }
    if (state_->cancelled()) {
        return Result<void>::failure(Error(ErrorCode::Interrupted, "Future was cancelled"));
    }
    return state_->outcome;
}

Result<void> Future<void>::add_done_callback(std::function<void(const Future<void>&)> cb) {
    if (!state_) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Future is invalid"));
    }
    if (!cb) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Done callback must not be empty"));
    }
    Future<void> copy = *this;
    return state_->add_done_callback([cb = std::move(cb), copy = std::move(copy)]() mutable {
        try {
            cb(copy);
        } catch (...) {
        }
    });
}

namespace api_private {

std::pair<Future<void>, std::shared_ptr<FutureStateBase>> FutureAccess::create_void() {
    Future<void> f;
    f.state_ = std::make_shared<Future<void>::State>();
    return {f, f.state_};
}

bool FutureAccess::commit_void(
    const std::shared_ptr<FutureStateBase>& base, Result<void> result) {
    auto s = std::static_pointer_cast<Future<void>::State>(base);
    return s->commit_terminal(false, [&]() { s->outcome = std::move(result); });
}

std::shared_ptr<FutureStateBase> FutureAccess::base_of_void(const Future<void>& f) noexcept {
    return f.state_;
}

}  // namespace api_private

}  // namespace dclcpp
