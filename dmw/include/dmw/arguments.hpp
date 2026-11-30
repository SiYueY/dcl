#ifndef DMW_ARGUMENTS_HPP_
#define DMW_ARGUMENTS_HPP_

#include <cstddef>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "dmw/parameter.hpp"
#include "dmw/result.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {
namespace impl {
class ArgumentsParser;
}

struct RemapRule {
    std::string from;
    std::string to;
};

struct ParameterOverride {
    std::string name;
    std::variant<std::string, ParameterValue> value;
    std::string node_selector;
};

struct ParameterFileOverrides {
    std::size_t argument_index;
    std::vector<ParameterOverride> overrides;
};

class DMW_PUBLIC Arguments {
public:
    const std::vector<RemapRule>& remaps() const noexcept { return remaps_; }
    const std::vector<ParameterOverride>& parameter_overrides() const noexcept {
        return parameter_overrides_;
    }
    const std::vector<std::string>& unparsed_arguments() const noexcept {
        return unparsed_arguments_;
    }
    std::string_view node_name_remap() const noexcept { return node_name_remap_; }
    std::string_view namespace_remap() const noexcept { return namespace_remap_; }

private:
    friend class impl::ArgumentsParser;

    std::vector<RemapRule> remaps_;
    std::vector<ParameterOverride> parameter_overrides_;
    std::vector<std::string> unparsed_arguments_;
    std::string node_name_remap_;
    std::string namespace_remap_;
};

DMW_PUBLIC Result<Arguments> parse_arguments(const std::vector<std::string>& arguments);
DMW_PUBLIC Result<Arguments> parse_arguments(
    const std::vector<std::string>& arguments,
    const std::vector<ParameterFileOverrides>& file_overrides);

}  // namespace dmw

#endif  // DMW_ARGUMENTS_HPP_
