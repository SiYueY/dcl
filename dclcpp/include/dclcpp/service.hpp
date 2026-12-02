#pragma once
#include <dclcpp/entity.hpp>
#include <dclcpp/private/runtime_bridge.hpp>

namespace dclcpp {
template<class S> using ServiceCallback =
    std::function<Result<typename S::Response>(
        std::shared_ptr<const typename S::Request>)>;

template<class S> class Service : public Entity {
private:
    friend class Node;
    Service() = default;
};
}
