#ifndef DMW_IMPL__REMAP_HPP_
#define DMW_IMPL__REMAP_HPP_

#include <optional>
#include <string_view>
#include <utility>

#include "dmw/arguments.hpp"
#include "impl/name.hpp"

namespace dmw::impl {

inline bool valid_name_token(std::string_view value) noexcept {
    if (value.empty()) return false;
    const auto letter = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    };
    if (!letter(value.front())) return false;
    for (char c : value) {
        if (!letter(c) && !(c >= '0' && c <= '9')) return false;
    }
    return true;
}

inline bool valid_remap_name(std::string_view value) noexcept {
    if (value.empty()) return false;
    if (value.front() == '/')
        value.remove_prefix(1);
    else if (value.substr(0, 2) == "~/")
        value.remove_prefix(2);
    while (!value.empty()) {
        const auto slash = value.find('/');
        if (!valid_name_token(value.substr(0, slash))) return false;
        if (slash == std::string_view::npos) return true;
        value.remove_prefix(slash + 1);
    }
    return false;
}

/// The parser validates scope and grammar once; the original strings remain
/// authoritative and retain argv order, including all special rules.
inline std::pair<std::string_view, std::string_view> split_remap_source(
    std::string_view source) noexcept {
    const auto colon = source.find(':');
    if (colon == std::string_view::npos) return {{}, source};
    return {source.substr(0, colon), source.substr(colon + 1)};
}

inline Result<void> validate_remap_rule(const RemapRule& rule) {
    for (const auto& value : {std::string_view(rule.from), std::string_view(rule.to)}) {
        if (value.find_first_of("*\\{}") != std::string_view::npos ||
            value.find("://") != std::string_view::npos) {
            return Result<void>::failure(Error(ErrorCode::Unsupported, "Unsupported remap syntax"));
        }
    }

    const auto [scope, match] = split_remap_source(rule.from);
    if ((!scope.empty() && !valid_name_token(scope)) ||
        (scope.empty() && rule.from.find(':') != std::string::npos)) {
        return Result<void>::failure(Error(ErrorCode::InvalidName, "Invalid remap Node scope"));
    }

    bool valid = false;
    if (match == "__node" || match == "__name")
        valid = valid_name_token(rule.to);
    else if (match == "__ns")
        valid =
            rule.to == "/" || (rule.to.find('~') == std::string::npos && valid_remap_name(rule.to));
    else
        valid = valid_remap_name(match) && valid_remap_name(rule.to);
    if (!valid) {
        return Result<void>::failure(Error(ErrorCode::InvalidName, "Invalid remap name"));
    }
    return Result<void>::success();
}

inline std::optional<std::string_view> special_remap(
    const std::vector<RemapRule>& rules, std::string_view node, bool node_stage) noexcept {
    for (const auto& rule : rules) {
        const auto [scope, match] = split_remap_source(rule.from);
        if (!scope.empty() && scope != node) continue;
        if (node_stage ? (match == "__node" || match == "__name") : match == "__ns") {
            return rule.to;
        }
    }
    return std::nullopt;
}

inline Result<std::string> expand_entity_name(
    std::string_view node, std::string_view node_namespace, std::string_view value) {
    if (!valid_remap_name(value)) {
        return Result<std::string>::failure(Error(ErrorCode::InvalidName, "Invalid entity name"));
    }
    if (value.substr(0, 2) == "~/") {
        auto prefix = resolve_name(node_namespace, node);
        if (!prefix) return prefix;
        return Result<std::string>::success(prefix.value() + "/" + std::string(value.substr(2)));
    }
    return resolve_name(node_namespace, value);
}

inline Result<std::string> resolve_remapped_name(
    std::string_view node, std::string_view node_namespace, const std::vector<RemapRule>& rules,
    std::string_view value) {
    auto original = expand_entity_name(node, node_namespace, value);
    if (!original) return original;
    for (const auto& rule : rules) {
        const auto [scope, match] = split_remap_source(rule.from);
        if (!scope.empty() && scope != node) continue;
        if (match == "__node" || match == "__name" || match == "__ns") continue;
        auto source = expand_entity_name(node, node_namespace, match);
        if (!source) return source;
        if (source.value() == original.value()) {
            return expand_entity_name(node, node_namespace, rule.to);
        }
    }
    return original;
}

}  // namespace dmw::impl

#endif  // DMW_IMPL__REMAP_HPP_
