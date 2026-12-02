#ifndef DMW_GENERIC_SUBSCRIBER_HPP_
#define DMW_GENERIC_SUBSCRIBER_HPP_

#include <cstddef>
#include <memory>
#include <string_view>

#include "dmw/event.hpp"
#include "dmw/qos.hpp"
#include "dmw/result.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/serialized_sample.hpp"
#include "dmw/topic_identity.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {

class Node;
class WaitSet;

class DMW_PUBLIC GenericSubscriber {
public:
    ~GenericSubscriber() noexcept;

    GenericSubscriber(const GenericSubscriber&) = delete;
    GenericSubscriber& operator=(const GenericSubscriber&) = delete;
    GenericSubscriber(GenericSubscriber&&) = delete;
    GenericSubscriber& operator=(GenericSubscriber&&) = delete;

    Result<bool> read(SerializedSample& sample);

    std::string_view topic_name() const noexcept;

    const TopicIdentity& topic_identity() const noexcept;

    const RuntimeType& runtime_type() const noexcept;

    Result<Qos> actual_qos() const;

    Result<std::size_t> matched_publisher_count() const;

    Result<std::unique_ptr<Event>> create_event(EventType type);

private:
    friend class Node;
    friend class WaitSet;

    class Impl;

    explicit GenericSubscriber(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> impl_;
};

}  // namespace dmw

#endif  // DMW_GENERIC_SUBSCRIBER_HPP_
