#ifndef DMW_IMPL_PARAMETER_SELECTOR_HPP_
#define DMW_IMPL_PARAMETER_SELECTOR_HPP_

#include <string_view>
#include <vector>

#include "impl/remap.hpp"

namespace dmw::impl {

inline std::vector<std::string_view> selector_tokens(std::string_view path) {
    std::vector<std::string_view> result;
    std::size_t start = 1;
    while (start < path.size()) {
        const auto end = path.find('/', start);
        result.push_back(path.substr(start, end == std::string_view::npos ? end : end - start));
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return result;
}

inline bool valid_parameter_selector(std::string_view selector) {
    if (selector.empty()) return true;
    if (selector.front() != '/' || selector.size() == 1 || selector.back() == '/') return false;
    for (const auto token : selector_tokens(selector)) {
        if (token != "*" && token != "**" && !valid_name_token(token)) return false;
    }
    return true;
}

inline bool parameter_selector_matches(std::string_view selector, std::string_view fqn) {
    if (selector.empty()) return true;
    const auto path = selector_tokens(fqn);
    std::vector<bool> matched(path.size() + 1, false);
    matched[0] = true;
    for (const auto token : selector_tokens(selector)) {
        std::vector<bool> next(path.size() + 1, false);
        if (token == "**") {
            next[0] = matched[0];
            for (std::size_t index = 0; index < path.size(); ++index)
                next[index + 1] = matched[index + 1] || next[index];
        } else {
            for (std::size_t index = 0; index < path.size(); ++index)
                next[index + 1] = matched[index] && (token == "*" || token == path[index]);
        }
        matched.swap(next);
    }
    return matched.back();
}

}  // namespace dmw::impl

#endif  // DMW_IMPL_PARAMETER_SELECTOR_HPP_
