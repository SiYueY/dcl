#include "node.hpp"

#include "context.hpp"

#include <dclcpp/dds.hpp>

namespace dds {

std::shared_ptr<Node> create_node(
    const std::shared_ptr<Context>& context, const std::string& name) {
    if (!context) {
        throw dclcpp::Error(dclcpp::ErrorCode::AlreadyDeleted, "context unavailable");
        ;
    }
    return context->create_node(name);
}

void close_node(const std::weak_ptr<Context>&, const std::weak_ptr<Node>& node) {
    if (auto handle = node.lock()) handle->close();
}

}  // namespace dds
