#pragma once

#include <dclcpp/context.hpp>
#include <dclcpp/dds.hpp>
#include <dclcpp/error.hpp>
#include <dclcpp/node.hpp>
#include <dclcpp/qos.hpp>
#include <dclcpp/visibility.hpp>

#include <memory>

namespace dclcpp {

class Context;
class Node;

class DCLCPP_PUBLIC Executor {
public:
    explicit Executor(Context& context)
    : context_(context.context_), executor_(dds::create_executor(context_)) {}
    ~Executor() noexcept = default;
    Executor(const Executor&) = delete;
    Executor& operator=(const Executor&) = delete;
    Executor(Executor&&) = delete;
    Executor& operator=(Executor&&) = delete;

    void add_node(std::shared_ptr<Node> node) {
        dds::add_node_to_executor(executor_, node ? node->node_ : nullptr);
    }
    void remove_node(const std::shared_ptr<Node>& node) {
        dds::remove_node_from_executor(executor_, node ? node->node_ : nullptr);
    }
    void spin() { dds::spin_executor(executor_); }
    void spin_once(Duration timeout) { dds::spin_executor_once(executor_, timeout); }
    bool is_stopped() const noexcept { return dds::is_executor_stopped(executor_); }
    void request_stop() { dds::request_executor_stop(executor_); }
    void reset_stop() { dds::reset_executor_stop(executor_); }
    void close() { dds::close_executor(executor_); }
    bool is_closed() const noexcept { return dds::is_executor_closed(executor_); }

private:
    std::shared_ptr<dds::Context> context_;
    std::weak_ptr<dds::Executor> executor_;
};

}  // namespace dclcpp
