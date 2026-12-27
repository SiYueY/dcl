#include "executor.hpp"

#include "context.hpp"
#include "node.hpp"

#include <dclcpp/dds.hpp>

namespace dds {

std::shared_ptr<Executor> create_executor(const std::shared_ptr<Context>& context) {
    return Executor::acquire(context);
}

void add_node_to_executor(
    const std::weak_ptr<Executor>& executor, const std::shared_ptr<Node>& node) {
    auto exec = executor.lock();
    if (!node) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "node must not be null");
    }
    if (!exec) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "executor is closed");
    }
    exec->add_node(node);
}

void remove_node_from_executor(
    const std::weak_ptr<Executor>& executor, const std::shared_ptr<Node>& node) {
    auto exec = executor.lock();
    if (!node) {
        throw dclcpp::Error(dclcpp::ErrorCode::BadParameter, "node must not be null");
    }
    if (!exec) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "executor is closed");
    }
    exec->remove_node(node);
}

void spin_executor(const std::weak_ptr<Executor>& executor) {
    auto exec = executor.lock();
    if (!exec) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "executor is closed");
        ;
    }
    (void)exec->spin(false, dclcpp::Duration::zero());
}

bool spin_executor_once(const std::weak_ptr<Executor>& executor, dclcpp::Duration timeout) {
    auto exec = executor.lock();
    if (!exec) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "executor is closed");
        ;
    }
    return exec->spin(true, timeout);
}

bool is_executor_stopped(const std::weak_ptr<Executor>& executor) noexcept {
    try {
        auto exec = executor.lock();
        return exec && exec->is_stopped();
    } catch (...) {
        return false;
    }
}

void request_executor_stop(const std::weak_ptr<Executor>& executor) {
    auto exec = executor.lock();
    if (!exec) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "executor is closed");
        ;
    }
    exec->request_stop();
}

void reset_executor_stop(const std::weak_ptr<Executor>& executor) {
    auto exec = executor.lock();
    if (!exec) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "executor is closed");
        ;
    }
    exec->reset_stop();
}

void close_executor(const std::weak_ptr<Executor>& executor) {
    auto exec = executor.lock();
    if (!exec) return;
    exec->close();
}

bool is_executor_closed(const std::weak_ptr<Executor>& executor) noexcept {
    try {
        auto exec = executor.lock();
        return !exec || exec->is_closed();
    } catch (...) {
        return true;
    }
}

}  // namespace dds
