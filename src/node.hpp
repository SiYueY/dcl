#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace dds {

class Context;
class Publisher;
class Subscriber;
class Client;
class Server;
class Executor;
class Waitable;

class Node : public std::enable_shared_from_this<Node> {
public:
    const std::string& name() const noexcept { return name_; }
    static bool is_valid_node_name(const std::string& name) noexcept;
    std::weak_ptr<Context> context() const noexcept { return context_; }
    bool is_closed() const noexcept { return closed_.load(); }
    bool is_usable() const noexcept { return !closed_.load(); }

    void close();
    bool shutdown_resources() noexcept;

    std::shared_ptr<Executor> executor() const noexcept;
    void attach_executor(const std::shared_ptr<Executor>& executor) noexcept;
    std::shared_ptr<Executor> release_executor() noexcept;

    void add_publisher(const std::shared_ptr<Publisher>& publisher);
    void remove_publisher(const Publisher* publisher) noexcept;
    void add_subscriber(const std::shared_ptr<Subscriber>& subscriber);
    void remove_subscriber(const Subscriber* subscriber) noexcept;
    void add_client(const std::shared_ptr<Client>& client);
    void remove_client(const Client* client) noexcept;
    void add_server(const std::shared_ptr<Server>& server);
    void remove_server(const Server* server) noexcept;

    std::vector<std::shared_ptr<Publisher>> publishers() const noexcept;
    std::vector<std::shared_ptr<Subscriber>> subscribers() const noexcept;
    std::vector<std::shared_ptr<Client>> clients() const noexcept;
    std::vector<std::shared_ptr<Server>> servers() const noexcept;
    std::vector<std::shared_ptr<Waitable>> waitables() const noexcept;

private:
    friend class Context;

    Node(std::weak_ptr<Context> context, std::string name);
    bool close_children() noexcept;

    std::weak_ptr<Context> context_;
    std::string name_;
    std::atomic<bool> closed_{false};
    std::vector<std::weak_ptr<Publisher>> publishers_;
    std::vector<std::weak_ptr<Subscriber>> subscribers_;
    std::vector<std::weak_ptr<Client>> clients_;
    std::vector<std::weak_ptr<Server>> servers_;
    std::weak_ptr<Executor> executor_;
};

}  // namespace dds
