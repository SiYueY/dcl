#include "response.hpp"

#include "callback_scope.hpp"
#include "client.hpp"
#include "context.hpp"

#include <chrono>
#include <utility>

namespace dds {

ResponseFutureState::ResponseFutureState(
    std::weak_ptr<Client> client, std::string client_name, uint64_t pending_id,
    std::chrono::steady_clock::time_point deadline)
: client_name_(std::move(client_name)),
  client_(std::move(client)),
  pending_id_(pending_id),
  deadline_(deadline) {}

bool ResponseFutureState::try_terminalize(
    dclcpp::RequestState new_status, std::shared_ptr<void> new_response, dclcpp::ErrorCode code,
    std::string new_message) {
    std::lock_guard<std::mutex> lock(mu_);
    if (state_ != dclcpp::RequestState::Pending) return false;
    state_ = new_status;
    response_ = std::move(new_response);
    error_code_ = code;
    if (!new_message.empty()) message_ = std::move(new_message);
    cv_.notify_all();
    return true;
}

dclcpp::RequestState ResponseFutureState::state() const noexcept {
    try {
        std::lock_guard<std::mutex> lock(mu_);
        return state_;
    } catch (...) {
        return dclcpp::RequestState::Failed;
    }
}

bool ResponseFutureState::done() const noexcept { return state() != dclcpp::RequestState::Pending; }

const void* ResponseFutureState::get() {
    if (in_callback()) {
        throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "blocking get from callback");
        ;
    }
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (state_ != dclcpp::RequestState::Pending) {
                if (state_ == dclcpp::RequestState::Succeeded && response_) return response_.get();
                break;
            }
        }
        const auto current = std::chrono::steady_clock::now();
        if (current >= deadline_) {
            (void)try_terminalize(
                dclcpp::RequestState::TimedOut, {}, dclcpp::ErrorCode::Timeout,
                "request timed out");
            break;
        }
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait_until(lock, deadline_, [&] { return state_ != dclcpp::RequestState::Pending; });
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (state_ == dclcpp::RequestState::Succeeded && response_) return response_.get();
    dclcpp::ErrorCode code = error_code_;
    std::string msg = message_.empty() ? "request failed" : message_;
    throw dclcpp::Error(code, std::move(msg));
    ;
}

bool ResponseFutureState::wait_for(dclcpp::Duration wait) {
    if (wait < dclcpp::Duration::zero()) {
        throw dclcpp::Error(
            dclcpp::ErrorCode::BadParameter, "wait_for duration must be non-negative");
        ;
    }
    if (in_callback() && wait > dclcpp::Duration::zero()) {
        throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "blocking wait_for from callback");
        ;
    }
    std::unique_lock<std::mutex> lock(mu_);
    if (state_ != dclcpp::RequestState::Pending) return true;
    if (wait == dclcpp::Duration::zero()) return false;
    const auto until = Context::deadline_after(wait);
    cv_.wait_until(lock, until, [&] { return state_ != dclcpp::RequestState::Pending; });
    return state_ != dclcpp::RequestState::Pending;
}

bool ResponseFutureState::cancel() {
    auto client = client_.lock();
    if (!client) {
        return try_terminalize(
            dclcpp::RequestState::Cancelled, {}, dclcpp::ErrorCode::Cancelled, "request cancelled");
    }
    return client->cancel_future(this);
}

}  // namespace dds
