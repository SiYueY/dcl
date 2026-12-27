#pragma once

#include "context.hpp"

#include <fastdds/dds/core/condition/GuardCondition.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace dds {

class Node;
class Client;

class Executor : public std::enable_shared_from_this<Executor> {
public:
    static std::shared_ptr<Executor> acquire(const std::shared_ptr<Context>& context);
    ~Executor();
    void add_node(const std::shared_ptr<Node>& node);
    void remove_node(const std::shared_ptr<Node>& node);
    bool spin(bool once, dclcpp::Duration timeout);
    void request_stop();
    void reset_stop();
    void close();
    void forget_node(const std::shared_ptr<Node>& node) noexcept;
    void shutdown_from_context() noexcept;
    bool is_closed() const noexcept { return closed_.load(); }
    bool is_stopped() const noexcept { return stopped_.load(); }
    void wake() noexcept;
    void invalidate_schedule() noexcept;

private:
    struct Schedule;
    Executor() = default;

    std::vector<std::shared_ptr<Client>> clients() const;
    void ensure_schedule();
    void terminalize_stopped_clients(const std::vector<std::shared_ptr<Client>>& clients);
    std::optional<std::chrono::steady_clock::time_point> sweep_deadlines(
        const std::vector<std::shared_ptr<Client>>& clients);

    std::weak_ptr<Context> context_;
    std::vector<std::shared_ptr<Node>> nodes_;
    eprosima::fastdds::dds::GuardCondition guard_;
    std::shared_ptr<Schedule> schedule_;
    std::size_t cursor_ = 0;
    std::atomic<bool> closed_{false};
    std::atomic<bool> stopped_{false};
};

}  // namespace dds
