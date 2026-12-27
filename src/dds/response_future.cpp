#include "response.hpp"

#include <dclcpp/dds.hpp>

namespace dds {

const void* get_response(const std::shared_ptr<ResponseFutureState>& state) {
    if (!state) throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "invalid response future");
    ;
    return state->get();
}

bool wait_for_response(const std::shared_ptr<ResponseFutureState>& state, dclcpp::Duration wait) {
    if (!state) return true;
    return state->wait_for(wait);
}

bool cancel_response(const std::shared_ptr<ResponseFutureState>& state) {
    if (!state) return false;
    return state->cancel();
}

bool is_response_done(const std::shared_ptr<ResponseFutureState>& state) noexcept {
    return !state || state->done();
}

dclcpp::RequestState get_response_state(
    const std::shared_ptr<ResponseFutureState>& state) noexcept {
    return state ? state->state() : dclcpp::RequestState::Failed;
}

}  // namespace dds
