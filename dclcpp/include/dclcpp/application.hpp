#pragma once
#include <dclcpp/context.hpp>
#include <dclcpp/executor.hpp>
#include <stdexcept>
namespace dclcpp {
class DCLCPP_PUBLIC DclException : public std::runtime_error {
public:
    explicit DclException(Error);
    const Error& error() const noexcept;
private:
    Error error_;
};
template<class T> T value_or_throw(Result<T> result) {
    if (!result) throw DclException(result.error());
    return std::move(result).value();
}
inline void value_or_throw(Result<void> result) {
    if (!result) throw DclException(result.error());
}
DCLCPP_PUBLIC Result<dmw::Arguments> parse_arguments(const std::vector<std::string>& arguments);
DCLCPP_PUBLIC Result<std::vector<Parameter>> load_parameter_file(std::string_view path, std::string_view node_fqn);
DCLCPP_PUBLIC Result<std::string> format_parameter_file(std::string_view node_fqn, const std::vector<Parameter>& parameters);
DCLCPP_PUBLIC Result<void> init(int argc, char* const* argv);
DCLCPP_PUBLIC Result<void> init(int argc, char* const* argv, const ContextOptions& options);
DCLCPP_PUBLIC Result<std::shared_ptr<Node>> create_node(std::string_view name, const NodeOptions& options = {});
DCLCPP_PUBLIC bool ok() noexcept;
DCLCPP_PUBLIC Result<void> spin(const std::shared_ptr<Node>&);
DCLCPP_PUBLIC Result<bool> spin_once(const std::shared_ptr<Node>&, WaitTimeout = WaitTimeout::infinite());
template<class T> Result<bool> spin_until_future_complete(
    const std::shared_ptr<Node>& node, const Future<T>& future,
    WaitTimeout timeout = WaitTimeout::infinite()) {
    return api_private::app_spin_until_future_complete_erased(
        node, api_private::FutureAccess::base_of(future), timeout);
}
DCLCPP_PUBLIC Result<void> shutdown(WaitTimeout = WaitTimeout::infinite());
}
