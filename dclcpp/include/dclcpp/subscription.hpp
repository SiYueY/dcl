#pragma once
#include <dclcpp/entity.hpp>
#include <dclcpp/event.hpp>
#include <dclcpp/private/runtime_bridge.hpp>

namespace dclcpp {
template<class M> class Subscription : public Entity {
public:
    std::string_view topic_name() const noexcept {
        return api_private::subscription_topic_name(*this);
    }
    dmw::MessageType message_type() const {
        return api_private::subscription_message_type(*this);
    }
    Result<Qos> actual_qos() const {
        return api_private::subscription_actual_qos(*this);
    }
    Result<std::size_t> matched_publisher_count() const {
        return api_private::subscription_matched_publisher_count(*this);
    }
    Result<std::shared_ptr<Event>> create_event(
        dmw::EventType type, std::function<void(const dmw::EventInfo&)> cb) {
        return api_private::subscription_create_event(*this, type, std::move(cb));
    }

private:
    Subscription() = default;
    friend class Node;
};
template<class M> using SubscriptionCallback =
    std::function<void(std::shared_ptr<const M>, const MessageInfo&)>;

}
