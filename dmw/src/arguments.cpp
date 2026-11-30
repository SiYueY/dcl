#include "dmw/arguments.hpp"

#include <utility>
#include <map>

#include "dmw/error.hpp"
#include "impl/remap.hpp"
#include "impl/parameter_store.hpp"
#include "impl/parameter_selector.hpp"

namespace dmw {

namespace {

Result<std::pair<std::string, std::string>> parse_assignment(std::string_view value) {
    const auto separator = value.find(":=");
    if (separator == std::string_view::npos || separator == 0 || separator + 2 == value.size()) {
        return Result<std::pair<std::string, std::string>>::failure(Error(
            ErrorCode::InvalidArgument, "ROS argument must use non-empty name:=value syntax"));
    }
    return Result<std::pair<std::string, std::string>>::success(
        {std::string(value.substr(0, separator)), std::string(value.substr(separator + 2))});
}

}  // namespace

namespace impl {

class ArgumentsParser {
public:
    static Result<Arguments> parse(
        const std::vector<std::string>& arguments,
        const std::vector<ParameterFileOverrides>* files) {
        std::map<std::size_t, const ParameterFileOverrides*> pending_files;
        if (files) {
            for (const auto& file : *files) {
                if (file.argument_index >= arguments.size() ||
                    arguments[file.argument_index] != "--params-file" ||
                    !pending_files.emplace(file.argument_index, &file).second)
                    return Result<Arguments>::failure(Error(
                        ErrorCode::InvalidArgument,
                        "Invalid or duplicate parameter-file argument index"));
                for (const auto& item : file.overrides) {
                    auto name = validate_parameter_name(item.name);
                    if (!name) return Result<Arguments>::failure(std::move(name.error()));
                    if (!std::holds_alternative<ParameterValue>(item.value) ||
                        !std::get<ParameterValue>(item.value).is_set() ||
                        !valid_parameter_selector(item.node_selector))
                        return Result<Arguments>::failure(Error(
                            ErrorCode::InvalidArgument,
                            "Parameter-file expansion requires typed values and normalized "
                            "selectors"));
                }
            }
        }
        Arguments parsed;
        bool in_ros_arguments = false;
        for (std::size_t index = 0; index < arguments.size(); ++index) {
            const auto& argument = arguments[index];
            if (argument == "--ros-args") {
                if (in_ros_arguments)
                    return Result<Arguments>::failure(
                        Error(ErrorCode::InvalidArgument, "Nested --ros-args is not valid"));
                in_ros_arguments = true;
                continue;
            }
            if (argument == "--" && in_ros_arguments) {
                in_ros_arguments = false;
                continue;
            }
            if (!in_ros_arguments) {
                parsed.unparsed_arguments_.push_back(argument);
                continue;
            }
            if (argument == "--params-file") {
                const auto option_index = index;
                if (++index == arguments.size() || arguments[index].empty() ||
                    arguments[index] == "--")
                    return Result<Arguments>::failure(
                        Error(ErrorCode::InvalidArgument, "Parameter-file option requires a path"));
                if (!files)
                    return Result<Arguments>::failure(Error(
                        ErrorCode::Unsupported,
                        "Parameter files require Client-provided typed expansion"));
                const auto file = pending_files.find(option_index);
                if (file == pending_files.end())
                    return Result<Arguments>::failure(
                        Error(ErrorCode::InvalidArgument, "Missing parameter-file expansion"));
                parsed.parameter_overrides_.insert(
                    parsed.parameter_overrides_.end(), file->second->overrides.begin(),
                    file->second->overrides.end());
                pending_files.erase(file);
                continue;
            }
            if (argument != "-r" && argument != "--remap" && argument != "-p" &&
                argument != "--param") {
                parsed.unparsed_arguments_.push_back(argument);
                continue;
            }
            if (++index == arguments.size())
                return Result<Arguments>::failure(
                    Error(ErrorCode::InvalidArgument, "ROS argument option requires a value"));
            auto assignment = parse_assignment(arguments[index]);
            if (!assignment) return Result<Arguments>::failure(std::move(assignment.error()));
            if (argument == "-p" || argument == "--param") {
                auto name = std::move(assignment.value().first);
                std::string selector;
                const auto colon = name.find(':');
                if (colon != std::string::npos) {
                    const auto scope = name.substr(0, colon);
                    if (scope.empty() || (scope.front() != '/' && !valid_name_token(scope)))
                        return Result<Arguments>::failure(
                            Error(ErrorCode::InvalidName, "Invalid parameter Node scope"));
                    selector = scope.front() == '/' ? scope : "/**/" + scope;
                    name.erase(0, colon + 1);
                }
                auto valid = validate_parameter_name(name);
                if (!valid) return Result<Arguments>::failure(std::move(valid.error()));
                if (!valid_parameter_selector(selector))
                    return Result<Arguments>::failure(
                        Error(ErrorCode::InvalidName, "Invalid parameter Node selector"));
                parsed.parameter_overrides_.push_back(
                    {std::move(name), std::move(assignment.value().second), std::move(selector)});
            } else {
                RemapRule rule{
                    std::move(assignment.value().first), std::move(assignment.value().second)};
                auto valid = validate_remap_rule(rule);
                if (!valid) return Result<Arguments>::failure(std::move(valid.error()));
                if ((rule.from == "__node" || rule.from == "__name") &&
                    parsed.node_name_remap_.empty())
                    parsed.node_name_remap_ = rule.to;
                else if (rule.from == "__ns" && parsed.namespace_remap_.empty())
                    parsed.namespace_remap_ = rule.to;
                parsed.remaps_.push_back(std::move(rule));
            }
        }
        if (!pending_files.empty())
            return Result<Arguments>::failure(
                Error(ErrorCode::InvalidArgument, "Unused parameter-file expansion"));
        return Result<Arguments>::success(std::move(parsed));
    }
};

}  // namespace impl

Result<Arguments> parse_arguments(const std::vector<std::string>& arguments) {
    return impl::ArgumentsParser::parse(arguments, nullptr);
}

Result<Arguments> parse_arguments(
    const std::vector<std::string>& arguments, const std::vector<ParameterFileOverrides>& files) {
    return impl::ArgumentsParser::parse(arguments, &files);
}

}  // namespace dmw
