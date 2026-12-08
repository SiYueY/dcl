#pragma once
#include <dclcpp/entity.hpp>
#include <dclcpp/future.hpp>
#include <dclcpp/type_support.hpp>
#include <dclcpp/private/runtime_bridge.hpp>

namespace dclcpp {
template<class S> class Client : public Entity {
public:
    Result<bool> service_is_ready() const {
        return api_private::client_service_is_ready(*this);
    }
    Result<bool> wait_for_service(WaitTimeout timeout = WaitTimeout::infinite()) const {
        return api_private::client_wait_for_service(*this, timeout);
    }
    Result<Future<typename S::Response>> call_async(
        const typename S::Request& request,
        WaitTimeout operation_timeout = WaitTimeout::infinite()) {
        using Req = typename S::Request;
        using Resp = typename S::Response;
        auto measured = MessageTypeSupport<Req>::measure(request);
        if (!measured) {
            return Result<Future<Resp>>::failure(std::move(measured.error()));
        }
        // Prepay Context/per-entity/response admission BEFORE snapshotting request.
        auto reservation = api_private::client_admit_call(*this, measured.value());
        if (!reservation) {
            return Result<Future<Resp>>::failure(std::move(reservation.error()));
        }
        auto req_copy = std::make_shared<const Req>(request);
        auto [future, base] = api_private::FutureAccess::create<Resp>();
        auto sent = api_private::client_send_async_raw(
            *this, req_copy.get(), std::move(reservation.value()), operation_timeout, base,
            [](const std::shared_ptr<api_private::FutureStateBase>& st,
               Result<std::shared_ptr<const void>> raw) {
                if (!raw) {
                    api_private::FutureAccess::commit<Resp>(
                        st, Result<std::shared_ptr<const Resp>>::failure(std::move(raw.error())));
                } else {
                    api_private::FutureAccess::commit<Resp>(
                        st, Result<std::shared_ptr<const Resp>>::success(
                                std::static_pointer_cast<const Resp>(raw.value())));
                }
            });
        if (!sent) return Result<Future<Resp>>::failure(std::move(sent.error()));
        return Result<Future<Resp>>::success(std::move(future));
    }

private:
    Client() = default;
    friend class Node;
};
}
