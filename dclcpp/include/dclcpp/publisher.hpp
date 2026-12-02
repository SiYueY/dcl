#pragma once
#include <dclcpp/entity.hpp>
#include <dclcpp/event.hpp>
#include <dclcpp/type_support.hpp>
#include <dclcpp/private/runtime_bridge.hpp>

namespace dclcpp {
template<class M> class Publisher : public Entity {
public:
    Result<void> publish(const M& message) {
        auto measured = MessageTypeSupport<M>::measure(message);
        if (!measured) return Result<void>::failure(std::move(measured.error()));
        return api_private::publisher_publish_raw(*this, &message, measured.value());
    }
    std::string_view topic_name() const noexcept {
        return api_private::publisher_topic_name(*this);
    }
    dmw::MessageType message_type() const {
        return api_private::publisher_message_type(*this);
    }
    Result<Qos> actual_qos() const {
        return api_private::publisher_actual_qos(*this);
    }
    Result<std::size_t> matched_subscriber_count() const {
        return api_private::publisher_matched_subscriber_count(*this);
    }
    Result<std::shared_ptr<Event>> create_event(
        dmw::EventType type, std::function<void(const dmw::EventInfo&)> cb) {
        return api_private::publisher_create_event(*this, type, std::move(cb));
    }
    Result<bool> wait_for_all_acked(WaitTimeout timeout) {
        return api_private::publisher_wait_for_all_acked(*this, timeout);
    }
    Result<void> assert_liveliness() {
        return api_private::publisher_assert_liveliness(*this);
    }

private:
    Publisher() = default;
    friend class Node;
};
}
