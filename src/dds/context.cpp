#include "context.hpp"

#include <dclcpp/dds.hpp>

#include <optional>
#include <string>
#include <utility>

namespace dds {

std::shared_ptr<Context> create_context(
    std::optional<std::uint32_t> domain_id, std::string xml_path, std::string participant_profile) {
    ContextConfig config;
    config.domain_id = domain_id;
    config.xml_path = std::move(xml_path);
    config.participant_profile = std::move(participant_profile);
    return Context::create(config);
}

void shutdown_context(const std::shared_ptr<Context>& context) {
    if (context) context->shutdown(false);
}

void shutdown_context_noexcept(const std::shared_ptr<Context>& context) noexcept {
    try {
        if (context) context->shutdown(true);
    } catch (...) {
    }
}

bool is_context_shutdown(const std::shared_ptr<Context>& context) noexcept {
    return !context || context->is_shutdown();
}

}  // namespace dds
