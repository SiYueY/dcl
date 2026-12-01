#include "dmw/client.hpp"

#include <utility>

#include "impl/client_impl.hpp"

namespace dmw {

bool AvailabilityWaitToken::valid() const noexcept { return !identity_.expired(); }

Client::Client(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

Client::~Client() noexcept = default;

std::string_view Client::service_name() const noexcept { return impl_->service_name(); }

Result<RequestId> Client::write_request(const void* request) {
    return impl_->write_request(request);
}

Result<bool> Client::read_response(void* response, RequestId& request_id) {
    return impl_->read_response(response, request_id);
}

Result<bool> Client::service_is_available() const { return impl_->service_is_available(); }

Result<AvailabilityWaitToken> Client::prepare_availability_wait() const {
    return impl_->prepare_availability_wait();
}
Result<void> Client::interrupt_waits() { return impl_->interrupt_waits(); }
Result<bool> Client::wait_for_service(
    WaitTimeout timeout, const AvailabilityWaitToken& token) const {
    return impl_->wait_for_service(timeout, token);
}
Result<bool> Client::wait_for_service(WaitTimeout timeout) const {
    return impl_->wait_for_service(timeout);
}

Result<Qos> Client::request_actual_qos() const { return impl_->request_actual_qos(); }

Result<Qos> Client::response_actual_qos() const { return impl_->response_actual_qos(); }

}  // namespace dmw
