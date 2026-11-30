#ifndef DMW_IMPL__NATIVE_ENDPOINT_CREATION_HPP_
#define DMW_IMPL__NATIVE_ENDPOINT_CREATION_HPP_

#include <type_traits>
#include <utility>

#include "impl/context.hpp"

namespace dmw::impl {

/// The caller holds its creation lease and quota through this call and any
/// rollback. A throwing native create has indeterminate side effects: retain
/// its root and any borrowed listener before unwinding, preserving the original
/// C++ exception rather than converting it to an expected Result error.
template <class Create, class Retain>
auto create_native_endpoint(Context& context, Create&& create, Retain&& retain) {
    static_assert(std::is_nothrow_invocable_v<Retain&>);
    try {
        return std::forward<Create>(create)();
    } catch (...) {
        context.record_native_fault();
        retain();
        throw;
    }
}

template <class Create>
auto create_native_endpoint(Context& context, Create&& create) {
    return create_native_endpoint(context, std::forward<Create>(create), []() noexcept {});
}

}  // namespace dmw::impl

#endif  // DMW_IMPL__NATIVE_ENDPOINT_CREATION_HPP_
