#pragma once
#include <dclcpp/result.hpp>

namespace dclcpp {
template<class Message> struct MessageTypeSupport {
    static Result<dmw::MessageType> type() = delete;
    static Result<std::size_t> measure(const Message&) = delete;
};
template<class Service> struct ServiceTypeSupport {
    static Result<dmw::ServiceType> type() = delete;
};
template<class Action> struct ActionTypeSupport {
    static Result<dmw::ActionType> type() = delete;
};

}
