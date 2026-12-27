#include "node.hpp"

#include "callback_scope.hpp"
#include "client.hpp"
#include "context.hpp"
#include "executor.hpp"
#include "publisher.hpp"
#include "server.hpp"
#include "subscriber.hpp"

#include <algorithm>
#include <utility>

namespace dds {

Node::Node(std::weak_ptr<Context> context, std::string name)
: context_(std::move(context)), name_(std::move(name)) {}

bool Node::is_valid_node_name(const std::string& name) noexcept {
    if (name.empty()) return false;
    auto alpha = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
    };
    auto alnum = [&](char c) { return alpha(c) || (c >= '0' && c <= '9'); };
    if (!alpha(name.front())) return false;
    for (std::size_t i = 1; i < name.size(); ++i) {
        if (!alnum(name[i])) return false;
    }
    return true;
}

std::shared_ptr<Executor> Node::executor() const noexcept { return executor_.lock(); }

void Node::attach_executor(const std::shared_ptr<Executor>& executor) noexcept {
    executor_ = executor;
}

std::shared_ptr<Executor> Node::release_executor() noexcept {
    auto executor = executor_.lock();
    executor_.reset();
    return executor;
}

namespace {
template <class T>
std::vector<std::shared_ptr<T>> lock_weak_list(const std::vector<std::weak_ptr<T>>& items) {
    std::vector<std::shared_ptr<T>> result;
    result.reserve(items.size());
    for (const auto& item : items) {
        if (auto locked = item.lock()) result.push_back(std::move(locked));
    }
    return result;
}

template <class T>
void remove_weak_entry(std::vector<std::weak_ptr<T>>& items, const T* pointer) noexcept {
    try {
        items.erase(
            std::remove_if(
                items.begin(), items.end(),
                [pointer](const std::weak_ptr<T>& item) {
                    auto locked = item.lock();
                    return !locked || locked.get() == pointer;
                }),
            items.end());
    } catch (...) {
    }
}

template <class T>
void prune_weak_list(std::vector<std::weak_ptr<T>>& items) noexcept {
    try {
        items.erase(
            std::remove_if(
                items.begin(), items.end(),
                [](const std::weak_ptr<T>& item) { return item.expired(); }),
            items.end());
    } catch (...) {
    }
}
}  // namespace

std::vector<std::shared_ptr<Publisher>> Node::publishers() const noexcept {
    return lock_weak_list(publishers_);
}

std::vector<std::shared_ptr<Subscriber>> Node::subscribers() const noexcept {
    return lock_weak_list(subscribers_);
}

std::vector<std::shared_ptr<Client>> Node::clients() const noexcept {
    return lock_weak_list(clients_);
}

std::vector<std::shared_ptr<Server>> Node::servers() const noexcept {
    return lock_weak_list(servers_);
}

std::vector<std::shared_ptr<Waitable>> Node::waitables() const noexcept {
    try {
        std::vector<std::shared_ptr<Waitable>> result;
        auto append = [&](const auto& endpoints) {
            for (const auto& endpoint : endpoints) {
                if (!endpoint) continue;
                if (auto waitable = endpoint->waitable()) result.push_back(std::move(waitable));
            }
        };
        append(subscribers());
        append(clients());
        append(servers());
        return result;
    } catch (...) {
        return {};
    }
}

void Node::add_publisher(const std::shared_ptr<Publisher>& publisher) {
    prune_weak_list(publishers_);
    publishers_.push_back(publisher);
}

void Node::remove_publisher(const Publisher* publisher) noexcept {
    remove_weak_entry(publishers_, publisher);
}

void Node::add_subscriber(const std::shared_ptr<Subscriber>& subscriber) {
    prune_weak_list(subscribers_);
    subscribers_.push_back(subscriber);
}

void Node::remove_subscriber(const Subscriber* subscriber) noexcept {
    remove_weak_entry(subscribers_, subscriber);
}

void Node::add_client(const std::shared_ptr<Client>& client) {
    prune_weak_list(clients_);
    clients_.push_back(client);
}

void Node::remove_client(const Client* client) noexcept { remove_weak_entry(clients_, client); }

void Node::add_server(const std::shared_ptr<Server>& server) {
    prune_weak_list(servers_);
    servers_.push_back(server);
}

void Node::remove_server(const Server* server) noexcept { remove_weak_entry(servers_, server); }

bool Node::close_children() noexcept {
    bool failed = false;
    auto close_group = [&](auto snapshot, auto& weak_group) {
        using Item = typename decltype(snapshot)::value_type;
        std::vector<Item> retained;
        for (auto& item : snapshot) {
            try {
                item->close();
            } catch (...) {
                failed = true;
                retained.push_back(item);
            }
        }
        weak_group.clear();
        for (auto& item : retained) weak_group.push_back(item);
    };
    close_group(publishers(), publishers_);
    close_group(subscribers(), subscribers_);
    close_group(clients(), clients_);
    close_group(servers(), servers_);
    return !failed;
}

bool Node::shutdown_resources() noexcept {
    const bool ok = close_children();
    closed_.store(true);
    return ok;
}

void Node::close() {
    auto ctx = context_.lock();
    if (!ctx) {
        closed_.store(true);
        return;
    }
    if (in_callback()) {
        throw dclcpp::Error(dclcpp::ErrorCode::IllegalOperation, "node close from callback");
    }
    if (closed_.load()) return;
    MaintenanceScope scope(ctx, "Node::close", name_);
    if (closed_.load()) return;
    if (auto exec = release_executor()) exec->forget_node(shared_from_this());
    const bool ok = close_children();
    closed_.store(true);
    ctx->remove_node(this);
    if (!ok) throw dclcpp::Error(dclcpp::ErrorCode::CleanupFailed, "node child cleanup failed");
}

}  // namespace dds