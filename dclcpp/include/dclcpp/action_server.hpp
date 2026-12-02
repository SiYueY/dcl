#pragma once
#include <dclcpp/goal_handle.hpp>

namespace dclcpp {
template<class A> class ActionServer : public Entity {
private:
    friend class Node;
    ActionServer() = default;
};
}
