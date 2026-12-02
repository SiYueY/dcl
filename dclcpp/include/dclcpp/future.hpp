#pragma once
#include <dclcpp/visibility_control.hpp>
#include <dclcpp/result.hpp>
#include <dclcpp/private/runtime_bridge.hpp>

namespace dclcpp {

namespace api_private {
struct FutureAccess;
}  // namespace api_private

template<class T> class Future {
public:
    Future() noexcept = default;
    bool valid() const noexcept { return static_cast<bool>(state_); }
    bool ready() const noexcept { return state_ && state_->ready(); }
    bool cancelled() const noexcept { return state_ && state_->cancelled(); }
    Result<bool> cancel() {
        if (!state_) {
            return Result<bool>::failure(Error(ErrorCode::InvalidState, "Future is invalid"));
        }
        return state_->cancel();
    }
    Result<bool> wait(WaitTimeout timeout = WaitTimeout::infinite()) const {
        if (!state_) {
            return Result<bool>::failure(Error(ErrorCode::InvalidState, "Future is invalid"));
        }
        return state_->wait(timeout);
    }
    Result<std::shared_ptr<const T>> get(WaitTimeout timeout = WaitTimeout::infinite()) const {
        if (!state_) {
            return Result<std::shared_ptr<const T>>::failure(
                Error(ErrorCode::InvalidState, "Future is invalid"));
        }
        auto waited = state_->wait(timeout);
        if (!waited) {
            return Result<std::shared_ptr<const T>>::failure(std::move(waited.error()));
        }
        if (!waited.value()) {
            return Result<std::shared_ptr<const T>>::failure(
                Error(ErrorCode::Timeout, "Future::get timed out"));
        }
        if (state_->cancelled()) {
            return Result<std::shared_ptr<const T>>::failure(
                Error(ErrorCode::Interrupted, "Future was cancelled"));
        }
        return state_->outcome;
    }
    Result<void> add_done_callback(std::function<void(const Future<T>&)> cb) {
        if (!state_) {
            return Result<void>::failure(Error(ErrorCode::InvalidState, "Future is invalid"));
        }
        if (!cb) {
            return Result<void>::failure(
                Error(ErrorCode::InvalidArgument, "Done callback must not be empty"));
        }
        Future<T> copy = *this;
        return state_->add_done_callback([cb = std::move(cb), copy = std::move(copy)]() mutable {
            try {
                cb(copy);
            } catch (...) {
            }
        });
    }

private:
    friend struct api_private::FutureAccess;
    struct State : api_private::FutureStateBase {
        Result<std::shared_ptr<const T>> outcome{
            Result<std::shared_ptr<const T>>::failure(Error(ErrorCode::InvalidState, "Pending"))};
    };
    std::shared_ptr<State> state_;
};

template<> class DCLCPP_PUBLIC Future<void> {
public:
    Future() noexcept = default;
    bool valid() const noexcept;
    bool ready() const noexcept;
    bool cancelled() const noexcept;
    Result<bool> cancel();
    Result<bool> wait(WaitTimeout timeout = WaitTimeout::infinite()) const;
    Result<void> get(WaitTimeout timeout = WaitTimeout::infinite()) const;
    Result<void> add_done_callback(std::function<void(const Future<void>&)>);
private:
    friend struct api_private::FutureAccess;
    struct State;
    std::shared_ptr<State> state_;
};

namespace api_private {
struct FutureAccess {
    template <class T>
    static std::pair<Future<T>, std::shared_ptr<FutureStateBase>> create() {
        Future<T> f;
        f.state_ = std::make_shared<typename Future<T>::State>();
        return {f, f.state_};
    }

    template <class T>
    static bool commit(
        const std::shared_ptr<FutureStateBase>& base,
        Result<std::shared_ptr<const T>> result) {
        auto s = std::static_pointer_cast<typename Future<T>::State>(base);
        return s->commit_terminal(false, [&]() { s->outcome = std::move(result); });
    }

    template <class T>
    static std::shared_ptr<FutureStateBase> base_of(const Future<T>& f) noexcept {
        return f.state_;
    }

    DCLCPP_PUBLIC static std::pair<Future<void>, std::shared_ptr<FutureStateBase>> create_void();
    DCLCPP_PUBLIC static bool commit_void(
        const std::shared_ptr<FutureStateBase>& base, Result<void> result);
    DCLCPP_PUBLIC static std::shared_ptr<FutureStateBase> base_of_void(
        const Future<void>& f) noexcept;
    static std::shared_ptr<FutureStateBase> base_of(const Future<void>& f) noexcept {
        return base_of_void(f);
    }
};
}  // namespace api_private

}  // namespace dclcpp
