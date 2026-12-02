#pragma once
#include <dclcpp/visibility_control.hpp>
#include <dclcpp/entity.hpp>
#include <dclcpp/future.hpp>
#include <rcl_interfaces/srv/get_parameters.hpp>
#include <rcl_interfaces/srv/get_parameter_types.hpp>
#include <rcl_interfaces/srv/describe_parameters.hpp>
#include <rcl_interfaces/srv/list_parameters.hpp>
#include <rcl_interfaces/srv/set_parameters.hpp>
#include <rcl_interfaces/srv/set_parameters_atomically.hpp>

namespace dclcpp {
class Node;
struct SetParameterResult {
    bool successful;
    std::string reason;
};
using ParameterCallback = std::function<SetParameterResult(const std::vector<Parameter>&)>;
using ParameterEventCallback = std::function<void(const ParameterChangeSet&)>;
class DCLCPP_PUBLIC ParameterCallbackHandle {
public:
    ~ParameterCallbackHandle() noexcept;
    Result<void> close(); // idempotent unregister; snapshot already captured may finish


    ParameterCallbackHandle(const ParameterCallbackHandle&) = delete;
    ParameterCallbackHandle& operator=(const ParameterCallbackHandle&) = delete;
    ParameterCallbackHandle(ParameterCallbackHandle&&) = delete;
    ParameterCallbackHandle& operator=(ParameterCallbackHandle&&) = delete;

private:
    ParameterCallbackHandle() = default;
    friend class Node;
    struct Backing;
    std::shared_ptr<Backing> backing_;
};
class DCLCPP_PUBLIC AsyncParametersClient : public Entity {
public:
    static Result<std::shared_ptr<AsyncParametersClient>>
        create(std::shared_ptr<Node>, std::string_view remote_node_name);
    Result<bool> wait_for_service(WaitTimeout = WaitTimeout::infinite()) const;
    Result<Future<rcl_interfaces::srv::GetParameters::Response>>
        get_parameters(const std::vector<std::string>&, WaitTimeout);
    Result<Future<rcl_interfaces::srv::GetParameterTypes::Response>>
        get_parameter_types(const std::vector<std::string>&, WaitTimeout);
    Result<Future<rcl_interfaces::srv::DescribeParameters::Response>>
        describe_parameters(const std::vector<std::string>&, WaitTimeout);
    Result<Future<rcl_interfaces::srv::ListParameters::Response>>
        list_parameters(const std::vector<std::string>&, std::uint64_t depth, WaitTimeout);
    Result<Future<rcl_interfaces::srv::SetParameters::Response>>
        set_parameters(const std::vector<Parameter>&, WaitTimeout);
    Result<Future<rcl_interfaces::srv::SetParametersAtomically::Response>>
        set_parameters_atomically(const std::vector<Parameter>&, WaitTimeout);


private:
    AsyncParametersClient() = default;
    friend class Node;
};
}
