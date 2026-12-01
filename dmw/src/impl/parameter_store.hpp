#ifndef DMW_IMPL__PARAMETER_STORE_HPP_
#define DMW_IMPL__PARAMETER_STORE_HPP_

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "dmw/arguments.hpp"
#include "dmw/parameter.hpp"
#include "dmw/parameter_change_set.hpp"
#include "dmw/parameter_descriptor.hpp"
#include "dmw/result.hpp"

namespace dmw::impl {

class ClockState;
struct ParameterStoreTestAccess;

/// Canonical parameter name validation shared by every entry point.
Result<void> validate_parameter_name(std::string_view name);

/// Parse one CLI/YAML override literal into a canonical typed value.
///
/// Boolean and numeric literals become typed values; everything else stays a
/// string.  Array literals are not part of the V1 command-line contract.
ParameterValue parse_parameter_literal(std::string_view text);

/// Resolve the ordered table for the remapped FQN; matching later rules win.
std::vector<Parameter> select_parameter_overrides(
    const std::vector<ParameterOverride>& overrides, std::string_view fully_qualified_name);

/// Node-local parameter state: the sole authority for declared parameters,
/// descriptors, overrides, validation and atomic commits.
class ParameterStoreState {
public:
    ParameterStoreState(
        bool allow_undeclared_parameters, std::vector<Parameter> overrides,
        bool ros2_mode = false, std::shared_ptr<ClockState> ros_clock = nullptr);

    const std::vector<Parameter>& overrides() const noexcept { return overrides_; }

    /// Declare ROS 2 built-in `use_sim_time` during Node creation transaction
    /// (applying canonical overrides and activating Node ROS clock if true).
    Result<void> initialize_builtin_use_sim_time();

    Result<Parameter> declare(
        const Parameter& parameter, const ParameterDescriptor& descriptor, bool ignore_override,
        ParameterChangeSet& change_set);

    Result<void> undeclare(std::string_view name, ParameterChangeSet& change_set);

    Result<bool> has(std::string_view name) const;

    Result<Parameter> get(std::string_view name) const;

    Result<std::vector<Parameter>> get_many(const std::vector<std::string>& names) const;

    Result<ParameterDescriptor> describe(std::string_view name) const;

    Result<std::vector<ParameterDescriptor>> describe_many(
        const std::vector<std::string>& names) const;

    Result<std::vector<ParameterQueryItem>> query_many(
        const std::vector<std::string>& names) const;

    Result<ParameterListResult> list(
        const std::vector<std::string>& prefixes, std::uint64_t depth) const;

    Result<void> validate(const std::vector<Parameter>& parameters) const;

    Result<ParameterChangeSet> set_atomically(const std::vector<Parameter>& parameters);

    /// Validate request syntax that is independent of Context/store state.
    Result<void> validate_name_and_duplicates(const std::vector<Parameter>& parameters) const;

    static Result<void> validate_descriptor(
        const ParameterDescriptor& descriptor, const ParameterValue& direct_value);

private:
    friend struct ParameterStoreTestAccess;

    struct StoredParameter {
        ParameterValue value;
        ParameterDescriptor descriptor;
    };

    Result<void> validate_assignment_locked(
        const std::string& name, const ParameterValue& value, bool implicit_declare) const;

    static Result<void> validate_value_against_descriptor(
        const ParameterValue& value, const ParameterDescriptor& descriptor);

    Result<Parameter> declare_locked(
        const std::string& name, const ParameterValue& default_value,
        const ParameterDescriptor& descriptor, bool ignore_override);

    mutable std::mutex mutex_;
    const bool allow_undeclared_parameters_;
    const bool ros2_mode_;
    const std::vector<Parameter> overrides_;
    std::shared_ptr<ClockState> ros_clock_;
    std::map<std::string, StoredParameter> parameters_;
    std::uint64_t revision_{0};
};

}  // namespace dmw::impl

#endif  // DMW_IMPL__PARAMETER_STORE_HPP_
