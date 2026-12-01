#include "impl/parameter_store.hpp"
#include "impl/clock_impl.hpp"
#include "impl/parameter_selector.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <utility>

#include "dmw/error.hpp"

namespace dmw::impl {

namespace {

constexpr std::uint64_t kUnlimitedDepth = 0;
constexpr double kFloatingEpsilon = 1e-9;
constexpr std::string_view kUseSimTimeName = "use_sim_time";

bool is_token_start(char value) noexcept {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || value == '_';
}

bool is_token_char(char value) noexcept {
    return is_token_start(value) || (value >= '0' && value <= '9');
}

bool parses_as_integer(std::string_view text, std::int64_t& value) noexcept {
    if (text.empty()) return false;
    std::size_t index = 0;
    bool negative = false;
    if (text.front() == '-' || text.front() == '+') {
        negative = text.front() == '-';
        index = 1;
    }
    if (index == text.size()) return false;
    std::uint64_t magnitude = 0;
    constexpr std::uint64_t kPositiveLimit =
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    // |INT64_MIN| is one larger than INT64_MAX, so the magnitude cap allows it.
    constexpr std::uint64_t kMagnitudeCap = kPositiveLimit + 1;
    for (; index < text.size(); ++index) {
        const char digit = text[index];
        if (digit < '0' || digit > '9') return false;
        const auto unit = static_cast<std::uint64_t>(digit - '0');
        if (magnitude > (kMagnitudeCap - unit) / 10) return false;
        magnitude = magnitude * 10 + unit;
    }
    if (!negative) {
        if (magnitude > kPositiveLimit) return false;
        value = static_cast<std::int64_t>(magnitude);
        return true;
    }
    if (magnitude == kMagnitudeCap) {
        value = std::numeric_limits<std::int64_t>::min();
        return true;
    }
    value = -static_cast<std::int64_t>(magnitude);
    return true;
}

bool parses_as_double(std::string_view text, double& value) noexcept {
    if (text.empty()) return false;
    bool has_marker = false;
    for (const char character : text) {
        if (character == '.' || character == 'e' || character == 'E') has_marker = true;
    }
    if (!has_marker) return false;
    std::string buffer(text);
    char* end = nullptr;
    const double parsed = std::strtod(buffer.c_str(), &end);
    if (end == nullptr || *end != '\0') return false;
    value = parsed;
    return true;
}

/// A value matching at least one declared range is acceptable, matching the
/// common ROS 2 descriptor semantics.  Step is checked on the matched range.
bool integer_value_is_acceptable(std::int64_t value, const IntegerRange& range) noexcept {
    if (range.from_value > range.to_value) return false;
    if (value < range.from_value || value > range.to_value) return false;
    if (range.step != 0) {
        const auto offset =
            static_cast<std::uint64_t>(value) - static_cast<std::uint64_t>(range.from_value);
        if (offset % range.step != 0) return false;
    }
    return true;
}

bool double_value_is_acceptable(double value, const FloatingPointRange& range) noexcept {
    if (std::isnan(value)) return false;
    if (range.from_value > range.to_value) return false;
    if (value < range.from_value - kFloatingEpsilon || value > range.to_value + kFloatingEpsilon) {
        return false;
    }
    if (range.step > 0.0) {
        const double offset = value - range.from_value;
        const double ratio = offset / range.step;
        const double nearest = std::round(ratio);
        if (std::fabs(ratio - nearest) > kFloatingEpsilon) return false;
    }
    return true;
}

std::uint64_t count_tokens(std::string_view name) noexcept {
    std::uint64_t count = 1;
    for (const char character : name) {
        if (character == '.') ++count;
    }
    return count;
}

std::string truncate_to_depth(std::string_view name, std::uint64_t tokens) {
    std::uint64_t seen = 0;
    for (std::size_t index = 0; index < name.size(); ++index) {
        if (name[index] == '.') {
            ++seen;
            if (seen == tokens) return std::string(name.substr(0, index));
        }
    }
    return std::string(name);
}

}  // namespace

Result<void> validate_parameter_name(std::string_view name) {
    if (name.empty()) {
        return Result<void>::failure(Error(ErrorCode::InvalidName, "Parameter name is empty"));
    }
    if (name.front() == '.' || name.back() == '.') {
        return Result<void>::failure(
            Error(ErrorCode::InvalidName, "Parameter name must not start or end with '.'"));
    }
    std::size_t token_start = 0;
    for (std::size_t index = 0; index <= name.size(); ++index) {
        if (index != name.size() && name[index] != '.') {
            if (index == token_start) {
                if (!is_token_start(name[index])) {
                    return Result<void>::failure(Error(
                        ErrorCode::InvalidName,
                        "Parameter name token must start with a letter or underscore"));
                }
            } else if (!is_token_char(name[index])) {
                return Result<void>::failure(
                    Error(ErrorCode::InvalidName, "Parameter name contains an invalid character"));
            }
            continue;
        }
        if (index == token_start) {
            return Result<void>::failure(
                Error(ErrorCode::InvalidName, "Parameter name contains an empty token"));
        }
        token_start = index + 1;
    }
    return Result<void>::success();
}

ParameterValue parse_parameter_literal(std::string_view text) {
    if (text == "true") return ParameterValue::make_bool(true);
    if (text == "false") return ParameterValue::make_bool(false);
    std::int64_t integer = 0;
    if (parses_as_integer(text, integer)) return ParameterValue::make_integer(integer);
    double floating = 0.0;
    if (parses_as_double(text, floating)) return ParameterValue::make_double(floating);
    return ParameterValue::make_string(std::string(text));
}

std::vector<Parameter> select_parameter_overrides(
    const std::vector<ParameterOverride>& overrides, std::string_view fully_qualified_name) {
    std::vector<Parameter> selected;
    selected.reserve(overrides.size());
    for (const auto& rule : overrides) {
        if (!parameter_selector_matches(rule.node_selector, fully_qualified_name)) continue;
        auto value = std::holds_alternative<ParameterValue>(rule.value)
                         ? std::get<ParameterValue>(rule.value)
                         : parse_parameter_literal(std::get<std::string>(rule.value));
        const auto previous = std::find_if(
            selected.begin(), selected.end(),
            [&](const Parameter& item) { return item.name == rule.name; });
        if (previous == selected.end())
            selected.push_back({rule.name, std::move(value)});
        else
            previous->value = std::move(value);
    }
    return selected;
}

ParameterStoreState::ParameterStoreState(
    bool allow_undeclared_parameters, std::vector<Parameter> overrides, bool ros2_mode,
    std::shared_ptr<ClockState> ros_clock)
: allow_undeclared_parameters_(allow_undeclared_parameters),
  ros2_mode_(ros2_mode),
  overrides_(std::move(overrides)),
  ros_clock_(std::move(ros_clock)) {}

Result<void> ParameterStoreState::initialize_builtin_use_sim_time() {
    if (!ros2_mode_) return Result<void>::success();
    bool initial_enabled = false;
    {
        std::lock_guard lock(mutex_);
        const std::string key(kUseSimTimeName);
        if (parameters_.count(key) != 0) {
            return Result<void>::success();
        }
        ParameterDescriptor descriptor;
        descriptor.description = "Use simulation time from /clock";
        descriptor.read_only = false;
        descriptor.dynamic_typing = false;
        auto declared = declare_locked(key, ParameterValue(false), descriptor, false);
        if (!declared) return Result<void>::failure(std::move(declared.error()));
        initial_enabled = declared.value().value.as_bool();
    }
    if (initial_enabled && ros_clock_) {
        auto activated = ros_clock_->set_ros_time_override_internal(true);
        if (!activated) return activated;
    }
    return Result<void>::success();
}

Result<void> ParameterStoreState::validate_descriptor(
    const ParameterDescriptor& descriptor, const ParameterValue& direct_value) {
    for (const auto& range : descriptor.integer_ranges) {
        if (range.from_value > range.to_value) {
            return Result<void>::failure(
                Error(ErrorCode::InvalidArgument, "Integer range has from_value > to_value"));
        }
    }
    for (const auto& range : descriptor.floating_point_ranges) {
        if (!(range.from_value <= range.to_value)) {
            return Result<void>::failure(Error(
                ErrorCode::InvalidArgument, "Floating point range has from_value > to_value"));
        }
        if (range.step < 0.0 || (!std::isfinite(range.step) && range.step != 0.0)) {
            return Result<void>::failure(Error(
                ErrorCode::InvalidArgument,
                "Floating point range step must be zero or a finite positive value"));
        }
    }
    if (!descriptor.dynamic_typing && !direct_value.is_set()) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument, "Fixed-type parameter requires a typed default value"));
    }
    return Result<void>::success();
}

Result<void> ParameterStoreState::validate_value_against_descriptor(
    const ParameterValue& value, const ParameterDescriptor& descriptor) {
    if (value.type() == ParameterType::Integer) {
        const auto integer = value.as_integer();
        if (!descriptor.integer_ranges.empty()) {
            const bool acceptable = std::any_of(
                descriptor.integer_ranges.begin(), descriptor.integer_ranges.end(),
                [integer](const IntegerRange& range) {
                    return integer_value_is_acceptable(integer, range);
                });
            if (!acceptable) {
                return Result<void>::failure(Error(
                    ErrorCode::InvalidArgument, "Integer parameter value is outside its range"));
            }
        }
    } else if (value.type() == ParameterType::Double) {
        const auto floating = value.as_double();
        if (!descriptor.floating_point_ranges.empty()) {
            const bool acceptable = std::any_of(
                descriptor.floating_point_ranges.begin(), descriptor.floating_point_ranges.end(),
                [floating](const FloatingPointRange& range) {
                    return double_value_is_acceptable(floating, range);
                });
            if (!acceptable) {
                return Result<void>::failure(Error(
                    ErrorCode::InvalidArgument,
                    "Floating point parameter value is outside its range"));
            }
        }
    }
    return Result<void>::success();
}

Result<void> ParameterStoreState::validate_assignment_locked(
    const std::string& name, const ParameterValue& value, bool implicit_declare) const {
    auto valid_name = validate_parameter_name(name);
    if (!valid_name) return valid_name;

    const auto found = parameters_.find(name);
    if (found == parameters_.end()) {
        if (!allow_undeclared_parameters_ && !implicit_declare) {
            return Result<void>::failure(Error(ErrorCode::NotFound, "Parameter is not declared"));
        }
        return Result<void>::success();
    }
    if (found->second.descriptor.read_only) {
        return Result<void>::failure(Error(ErrorCode::InvalidState, "Parameter is read-only"));
    }
    if (!found->second.descriptor.dynamic_typing && found->second.value.is_set() &&
        found->second.value.type() != value.type()) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument, "Parameter value type does not match its declaration"));
    }
    return validate_value_against_descriptor(value, found->second.descriptor);
}

Result<void> ParameterStoreState::validate_name_and_duplicates(
    const std::vector<Parameter>& parameters) const {
    std::set<std::string> seen;
    for (const auto& parameter : parameters) {
        auto valid_name = validate_parameter_name(parameter.name);
        if (!valid_name) return valid_name;
        if (!seen.insert(parameter.name).second) {
            return Result<void>::failure(
                Error(ErrorCode::InvalidArgument, "Duplicate parameter name in one request"));
        }
    }
    return Result<void>::success();
}

Result<Parameter> ParameterStoreState::declare_locked(
    const std::string& name, const ParameterValue& default_value,
    const ParameterDescriptor& descriptor, bool ignore_override) {
    ParameterValue effective = default_value;
    if (!ignore_override) {
        const auto override = std::find_if(
            overrides_.begin(), overrides_.end(),
            [&name](const Parameter& value) { return value.name == name; });
        if (override != overrides_.end()) effective = override->value;
    }
    if (!descriptor.dynamic_typing && effective.is_set() && default_value.is_set() &&
        effective.type() != default_value.type()) {
        return Result<Parameter>::failure(Error(
            ErrorCode::InvalidArgument,
            "Parameter override type does not match the declared type"));
    }
    auto validated = validate_value_against_descriptor(effective, descriptor);
    if (!validated) return Result<Parameter>::failure(std::move(validated.error()));

    parameters_.emplace(name, StoredParameter{effective, descriptor});
    return Result<Parameter>::success(Parameter{name, std::move(effective)});
}

Result<Parameter> ParameterStoreState::declare(
    const Parameter& parameter, const ParameterDescriptor& descriptor, bool ignore_override,
    ParameterChangeSet& change_set) {
    auto valid_name = validate_parameter_name(parameter.name);
    if (!valid_name) return Result<Parameter>::failure(std::move(valid_name.error()));
    auto valid_descriptor = validate_descriptor(descriptor, parameter.value);
    if (!valid_descriptor) {
        return Result<Parameter>::failure(std::move(valid_descriptor.error()));
    }

    std::lock_guard lock(mutex_);
    if (parameters_.count(parameter.name) != 0) {
        return Result<Parameter>::failure(
            Error(ErrorCode::AlreadyExists, "Parameter is already declared"));
    }
    if (revision_ == std::numeric_limits<std::uint64_t>::max()) {
        return Result<Parameter>::failure(
            Error(ErrorCode::ResourceExhausted, "Parameter revision exhausted"));
    }
    auto declared = declare_locked(parameter.name, parameter.value, descriptor, ignore_override);
    if (!declared) return declared;
    ParameterChangeSet delta;
    try {
        delta.new_parameters.push_back(declared.value());
    } catch (...) {
        // The public declare operation is transactional (§3.10.12): if
        // recording the change-set allocation fails, undo the inserted entry.
        parameters_.erase(parameter.name);
        throw;
    }
    ++revision_;
    delta.revision = revision_;
    change_set = std::move(delta);
    return declared;
}

Result<void> ParameterStoreState::undeclare(
    std::string_view name, ParameterChangeSet& change_set) {
    auto valid_name = validate_parameter_name(name);
    if (!valid_name) return valid_name;
    if (ros2_mode_ && name == kUseSimTimeName) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidState, "Built-in parameter 'use_sim_time' cannot be undeclared"));
    }
    std::lock_guard lock(mutex_);
    const std::string key(name);
    const auto found = parameters_.find(key);
    if (found == parameters_.end()) {
        return Result<void>::failure(Error(ErrorCode::NotFound, "Parameter is not declared"));
    }
    if (revision_ == std::numeric_limits<std::uint64_t>::max()) {
        return Result<void>::failure(
            Error(ErrorCode::ResourceExhausted, "Parameter revision exhausted"));
    }
    ParameterChangeSet delta;
    delta.deleted_parameters.push_back(Parameter{key, found->second.value});
    parameters_.erase(found);
    ++revision_;
    delta.revision = revision_;
    change_set = std::move(delta);
    return Result<void>::success();
}

Result<bool> ParameterStoreState::has(std::string_view name) const {
    auto valid_name = validate_parameter_name(name);
    if (!valid_name) return Result<bool>::failure(std::move(valid_name.error()));
    std::lock_guard lock(mutex_);
    return Result<bool>::success(parameters_.count(std::string(name)) != 0);
}

Result<Parameter> ParameterStoreState::get(std::string_view name) const {
    auto valid_name = validate_parameter_name(name);
    if (!valid_name) return Result<Parameter>::failure(std::move(valid_name.error()));
    std::lock_guard lock(mutex_);
    const auto found = parameters_.find(std::string(name));
    if (found == parameters_.end()) {
        if (allow_undeclared_parameters_) {
            return Result<Parameter>::success(Parameter{std::string(name), ParameterValue{}});
        }
        return Result<Parameter>::failure(Error(ErrorCode::NotFound, "Parameter is not declared"));
    }
    return Result<Parameter>::success(Parameter{found->first, found->second.value});
}

Result<std::vector<Parameter>> ParameterStoreState::get_many(
    const std::vector<std::string>& names) const {
    for (const auto& name : names) {
        auto valid_name = validate_parameter_name(name);
        if (!valid_name) {
            return Result<std::vector<Parameter>>::failure(std::move(valid_name.error()));
        }
    }
    std::vector<Parameter> result;
    result.reserve(names.size());
    std::lock_guard lock(mutex_);
    for (const auto& name : names) {
        const auto found = parameters_.find(name);
        if (found == parameters_.end()) {
            if (allow_undeclared_parameters_) {
                result.push_back(Parameter{name, ParameterValue{}});
                continue;
            }
            return Result<std::vector<Parameter>>::failure(
                Error(ErrorCode::NotFound, "Parameter is not declared"));
        }
        result.push_back(Parameter{found->first, found->second.value});
    }
    return Result<std::vector<Parameter>>::success(std::move(result));
}

Result<ParameterDescriptor> ParameterStoreState::describe(std::string_view name) const {
    auto valid_name = validate_parameter_name(name);
    if (!valid_name) return Result<ParameterDescriptor>::failure(std::move(valid_name.error()));
    std::lock_guard lock(mutex_);
    const auto found = parameters_.find(std::string(name));
    if (found == parameters_.end()) {
        if (allow_undeclared_parameters_) {
            return Result<ParameterDescriptor>::success(ParameterDescriptor{});
        }
        return Result<ParameterDescriptor>::failure(
            Error(ErrorCode::NotFound, "Parameter is not declared"));
    }
    return Result<ParameterDescriptor>::success(found->second.descriptor);
}

Result<std::vector<ParameterDescriptor>> ParameterStoreState::describe_many(
    const std::vector<std::string>& names) const {
    for (const auto& name : names) {
        auto valid_name = validate_parameter_name(name);
        if (!valid_name) {
            return Result<std::vector<ParameterDescriptor>>::failure(std::move(valid_name.error()));
        }
    }
    std::vector<ParameterDescriptor> result;
    result.reserve(names.size());
    std::lock_guard lock(mutex_);
    for (const auto& name : names) {
        const auto found = parameters_.find(name);
        if (found == parameters_.end()) {
            if (allow_undeclared_parameters_) {
                result.push_back(ParameterDescriptor{});
                continue;
            }
            return Result<std::vector<ParameterDescriptor>>::failure(
                Error(ErrorCode::NotFound, "Parameter is not declared"));
        }
        result.push_back(found->second.descriptor);
    }
    return Result<std::vector<ParameterDescriptor>>::success(std::move(result));
}

Result<std::vector<ParameterQueryItem>> ParameterStoreState::query_many(
    const std::vector<std::string>& names) const {
    for (const auto& name : names) {
        auto valid_name = validate_parameter_name(name);
        if (!valid_name) {
            return Result<std::vector<ParameterQueryItem>>::failure(std::move(valid_name.error()));
        }
    }
    std::vector<ParameterQueryItem> result;
    result.reserve(names.size());
    std::lock_guard lock(mutex_);
    for (const auto& name : names) {
        const auto found = parameters_.find(name);
        if (found == parameters_.end()) {
            result.push_back(
                ParameterQueryItem{name, false, ParameterValue{}, ParameterDescriptor{}});
            continue;
        }
        result.push_back(
            ParameterQueryItem{name, true, found->second.value, found->second.descriptor});
    }
    return Result<std::vector<ParameterQueryItem>>::success(std::move(result));
}

Result<ParameterListResult> ParameterStoreState::list(
    const std::vector<std::string>& prefixes, std::uint64_t depth) const {
    for (const auto& prefix : prefixes) {
        if (!prefix.empty()) {
            auto valid_name = validate_parameter_name(prefix);
            if (!valid_name)
                return Result<ParameterListResult>::failure(std::move(valid_name.error()));
        }
    }
    std::lock_guard lock(mutex_);
    ParameterListResult result;
    std::set<std::string> names;
    std::set<std::string> prefixes_out;
    for (const auto& entry : parameters_) {
        const std::string& name = entry.first;
        bool matches = prefixes.empty();
        for (const auto& prefix : prefixes) {
            if (prefix.empty()) {
                matches = true;
                break;
            }
            if (name == prefix) {
                matches = true;
                break;
            }
            if (name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0 &&
                name[prefix.size()] == '.') {
                matches = true;
                break;
            }
        }
        if (!matches) continue;
        if (depth == kUnlimitedDepth) {
            names.insert(name);
            continue;
        }
        const auto tokens = count_tokens(name);
        if (tokens <= depth) {
            names.insert(name);
        } else {
            prefixes_out.insert(truncate_to_depth(name, depth));
        }
    }
    result.names.assign(names.begin(), names.end());
    result.prefixes.assign(prefixes_out.begin(), prefixes_out.end());
    return Result<ParameterListResult>::success(std::move(result));
}

Result<void> ParameterStoreState::validate(const std::vector<Parameter>& parameters) const {
    auto shape = validate_name_and_duplicates(parameters);
    if (!shape) return shape;
    std::lock_guard lock(mutex_);
    for (const auto& parameter : parameters) {
        auto validated = validate_assignment_locked(parameter.name, parameter.value, false);
        if (!validated) return validated;
    }
    return Result<void>::success();
}

Result<ParameterChangeSet> ParameterStoreState::set_atomically(
    const std::vector<Parameter>& parameters) {
    auto shape = validate_name_and_duplicates(parameters);
    if (!shape) return Result<ParameterChangeSet>::failure(std::move(shape.error()));

    std::optional<ClockState::PreparedOverrideCommit> clock_notifications;
    ParameterChangeSet delta;
    {
        std::lock_guard lock(mutex_);
        for (const auto& parameter : parameters) {
            auto validated = validate_assignment_locked(parameter.name, parameter.value, false);
            if (!validated) {
                return Result<ParameterChangeSet>::failure(std::move(validated.error()));
            }
        }

        // Prepare every allocation before the commit point so a failed set
        // leaves all previous values untouched.
        auto candidate_parameters = parameters_;
        delta.new_parameters.reserve(parameters.size());
        delta.changed_parameters.reserve(parameters.size());
        std::optional<bool> use_sim_time_changed;
        for (const auto& parameter : parameters) {
            const auto found = candidate_parameters.find(parameter.name);
            if (found == candidate_parameters.end()) {
                candidate_parameters.emplace(
                    parameter.name, StoredParameter{parameter.value, ParameterDescriptor{}});
                delta.new_parameters.push_back(parameter);
                continue;
            }
            if (found->second.value == parameter.value) continue;
            found->second.value = parameter.value;
            delta.changed_parameters.push_back(parameter);
            if (ros2_mode_ && parameter.name == kUseSimTimeName &&
                parameter.value.type() == ParameterType::Bool) {
                use_sim_time_changed = parameter.value.as_bool();
            }
        }

        if (delta.empty()) {
            return Result<ParameterChangeSet>::success(std::move(delta));
        }
        if (revision_ == std::numeric_limits<std::uint64_t>::max()) {
            return Result<ParameterChangeSet>::failure(
                Error(ErrorCode::ResourceExhausted, "Parameter revision exhausted"));
        }

        auto commit_store = [&]() noexcept {
            parameters_.swap(candidate_parameters);
            ++revision_;
            delta.revision = revision_;
        };

        if (use_sim_time_changed.has_value() && ros_clock_) {
            // Fixed lock order: ParameterStoreState::mutex_ -> ClockState::mutex_.
            auto clock_commit = ros_clock_->prepare_and_commit_ros_time_override_with(
                *use_sim_time_changed, commit_store);
            if (!clock_commit) {
                return Result<ParameterChangeSet>::failure(std::move(clock_commit.error()));
            }
            clock_notifications = std::move(clock_commit.value());
        } else {
            commit_store();
        }
    }

    // Dispatch clock wake/jump notifications completely outside all locks.
    if (clock_notifications) {
        ClockState::notify_override_commit(*clock_notifications);
    }
    return Result<ParameterChangeSet>::success(std::move(delta));
}

}  // namespace dmw::impl
