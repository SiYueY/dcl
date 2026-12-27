#pragma once

#include "callback_scope.hpp"
#include "context.hpp"

#include <dclcpp/dds.hpp>

#include <memory>

namespace dds {

template <class T, class Fn>
void close_handle(
    const std::weak_ptr<Context>& context_w, const std::weak_ptr<T>& handle_w,
    [[maybe_unused]] const char* operation, Fn&& close_fn) {
    auto handle = handle_w.lock();
    if (!handle) return;
    auto ctx = context_w.lock();
    if (!ctx) {
        handle->close();
        return;
    }
    if (in_callback()) {
        throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "close from callback");
        ;
    }
    MaintenanceScope scope(ctx, operation, handle->name());
    close_fn();
}

}  // namespace dds
