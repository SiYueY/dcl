#pragma once
#include <dclcpp/visibility_control.hpp>
#include <dclcpp/options.hpp>
#include <dclcpp/future.hpp>

namespace dclcpp {
class Context; class Node;
class DCLCPP_PUBLIC SingleThreadedExecutor {
public:
    static Result<std::shared_ptr<SingleThreadedExecutor>>
        create(std::shared_ptr<Context>, const ExecutorOptions& = {});
    Result<void> add_node(std::shared_ptr<Node>);
    Result<void> remove_node(const std::shared_ptr<Node>&);
    Result<void> spin();
    Result<bool> spin_once(WaitTimeout = WaitTimeout::infinite());
    template<class T> Result<bool> spin_until_future_complete(
        const Future<T>& future, WaitTimeout timeout = WaitTimeout::infinite()) {
        return api_private::spin_until_future_complete_erased(
            *this, api_private::FutureAccess::base_of(future), timeout);
    }
    Result<void> wake();
    Result<void> request_shutdown();
    Result<void> shutdown(WaitTimeout = WaitTimeout::infinite());

    Result<void> post(std::function<void()> work);
    SingleThreadedExecutor(const SingleThreadedExecutor&) = delete;
    SingleThreadedExecutor& operator=(const SingleThreadedExecutor&) = delete;
    SingleThreadedExecutor(SingleThreadedExecutor&&) = delete;
    SingleThreadedExecutor& operator=(SingleThreadedExecutor&&) = delete;

    ~SingleThreadedExecutor() noexcept;
private:
    SingleThreadedExecutor() = default;
    friend class Context;
    friend Result<bool> api_private::spin_until_future_complete_erased(
        SingleThreadedExecutor&, const std::shared_ptr<api_private::FutureStateBase>&, WaitTimeout);
    friend Result<void> api_private::bind_future_to_executor(
        SingleThreadedExecutor&, const std::shared_ptr<api_private::FutureStateBase>&,
        std::function<void()>, std::function<void()>);
    struct Backing;
    std::shared_ptr<Backing> backing_;
};
}
