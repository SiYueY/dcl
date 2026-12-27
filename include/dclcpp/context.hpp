#pragma once

#include <dclcpp/dds.hpp>
#include <dclcpp/node.hpp>
#include <dclcpp/qos.hpp>
#include <dclcpp/visibility.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace dclcpp {

class Node;

class DCLCPP_PUBLIC Context {
public:
    struct Options {
        std::optional<std::uint32_t> domain_id;
        std::string xml_path;
        std::string participant_profile;
    };

    explicit Context(Options options = {})
    : context_(dds::create_context(
          std::move(options.domain_id), std::move(options.xml_path),
          std::move(options.participant_profile))) {}
    ~Context() noexcept {
        if (context_) dds::shutdown_context_noexcept(context_);
    }
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) = delete;
    Context& operator=(Context&&) = delete;

    std::shared_ptr<Node> create_node(std::string name) {
        auto state = dds::create_node(context_, name);
        return std::shared_ptr<Node>(new Node(context_, std::move(state), std::move(name)));
    }
    void shutdown() { dds::shutdown_context(context_); }
    bool is_shutdown() const noexcept { return dds::is_context_shutdown(context_); }

private:
    friend class Executor;
    std::shared_ptr<dds::Context> context_;
};

}  // namespace dclcpp
