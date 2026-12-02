#pragma once
#include <dclcpp/visibility_control.hpp>
#include <dclcpp/entity.hpp>

namespace dclcpp {
class DCLCPP_PUBLIC Event : public Entity { private: friend class Node; template<class> friend class Publisher; template<class> friend class Subscription; Event() = default; };
class DCLCPP_PUBLIC GraphEvent : public Entity { private: friend class Node; friend class Context; GraphEvent() = default; };
class DCLCPP_PUBLIC TimeJumpEvent : public Entity { private: friend class Node; TimeJumpEvent() = default; };
class DCLCPP_PUBLIC GuardCondition : public Entity {
public:
    Result<void> trigger();


private:
    GuardCondition() = default;
    friend class Node;
};
}
