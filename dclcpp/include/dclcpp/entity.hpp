#pragma once
#include <dclcpp/visibility_control.hpp>
#include <dclcpp/result.hpp>

namespace dclcpp {
class DCLCPP_PUBLIC Entity {
public:
    Result<void> close();
    Result<void> wait_closed(WaitTimeout);
    bool is_closed() const noexcept;
    dmw::ShutdownInfo shutdown_info() const;
    virtual ~Entity() noexcept;


    Entity(const Entity&) = delete;
    Entity& operator=(const Entity&) = delete;
    Entity(Entity&&) = delete;
    Entity& operator=(Entity&&) = delete;

protected:
    Entity() = default;
private:
    friend struct EntityAccess;
    struct Backing;
    std::shared_ptr<Backing> backing_;
};
}
