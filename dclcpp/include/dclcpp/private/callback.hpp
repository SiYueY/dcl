#pragma once
#include <dclcpp/subscription.hpp>
#include <dclcpp/service.hpp>
#include <dmw/timer.hpp>
#include <type_traits>
#include <utility>
namespace dclcpp::api_private {
template<class> inline constexpr bool dependent_false=false;
template<class R, class F, class Enable, class... Args> struct returns_exact : std::false_type {};
template<class R, class F, class... Args> struct returns_exact<R,F,std::void_t<std::invoke_result_t<F&,Args...>>,Args...> : std::is_same<R,std::invoke_result_t<F&,Args...>> {};
template<class R,class F,class... Args> inline constexpr bool returns_exact_v=returns_exact<R,F,void,Args...>::value;
template<class M,class Callback>
SubscriptionCallback<M> subscription_callback(Callback&& callback) {
    using F=std::decay_t<Callback>;
    using P=std::shared_ptr<const M>;
    static_assert(std::is_copy_constructible_v<F>,"Callback must be copyable");
    // Canonical wrapper retains the original shared sample; no clone.
    if constexpr(returns_exact_v<void,F,const M&,const MessageInfo&>)
        return [f=F(std::forward<Callback>(callback))](P p,const MessageInfo& i) mutable {f(*p,i);};
    else if constexpr(returns_exact_v<void,F,P,const MessageInfo&>)
        return [f=F(std::forward<Callback>(callback))](P p,const MessageInfo& i) mutable {f(std::move(p),i);};
    else if constexpr(returns_exact_v<void,F,const M&>)
        return [f=F(std::forward<Callback>(callback))](P p,const MessageInfo&) mutable {f(*p);};
    else if constexpr(returns_exact_v<void,F,P>)
        return [f=F(std::forward<Callback>(callback))](P p,const MessageInfo&) mutable {f(std::move(p));};
    else static_assert(dependent_false<F>,"Use a supported, explicitly typed subscription callback");
}
template<class S,class Callback>
ServiceCallback<S> service_callback(Callback&& callback) {
    using F=std::decay_t<Callback>;
    using Q=typename S::Request; using R=typename S::Response; using P=std::shared_ptr<const Q>;
    static_assert(std::is_copy_constructible_v<F>,"Callback must be copyable");
    if constexpr(returns_exact_v<Result<R>,F,const Q&>)
        return [f=F(std::forward<Callback>(callback))](P q) mutable {return f(*q);};
    else if constexpr(returns_exact_v<R,F,const Q&>)
        return [f=F(std::forward<Callback>(callback))](P q) mutable {return Result<R>::success(f(*q));};
    else if constexpr(returns_exact_v<Result<R>,F,P>)
        return [f=F(std::forward<Callback>(callback))](P q) mutable {return f(std::move(q));};
    else if constexpr(returns_exact_v<R,F,P>)
        return [f=F(std::forward<Callback>(callback))](P q) mutable {return Result<R>::success(f(std::move(q)));};
    else static_assert(dependent_false<F>,"Use Response/Result<Response> with const Request& or shared_ptr<const Request>");
}
template<class Callback>
std::function<void(const dmw::TimerInfo&)> timer_callback(Callback&& callback) {
    using F=std::decay_t<Callback>;
    static_assert(std::is_copy_constructible_v<F>,"Callback must be copyable");
    if constexpr(returns_exact_v<void,F,const dmw::TimerInfo&>)
        return F(std::forward<Callback>(callback));
    else if constexpr(returns_exact_v<void,F>)
        return [f=F(std::forward<Callback>(callback))](const dmw::TimerInfo&) mutable {f();};
    else static_assert(dependent_false<F>,"Use void() or void(const TimerInfo&)");
}
}
