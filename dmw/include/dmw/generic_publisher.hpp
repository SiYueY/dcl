#ifndef DMW_GENERIC_PUBLISHER_HPP_
#define DMW_GENERIC_PUBLISHER_HPP_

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
#include "dmw/wait_timeout.hpp"

namespace dmw {

class Node;

class DMW_PUBLIC GenericPublisher {
public:
    ~GenericPublisher() noexcept;

    GenericPublisher(const GenericPublisher&) = delete;
    GenericPublisher& operator=(const GenericPublisher&) = delete;
    GenericPublisher(GenericPublisher&&) = delete;
    GenericPublisher& operator=(GenericPublisher&&) = delete;

    Result<void> write(const SerializedSample& sample);

    std::string_view topic_name() const noexcept;

    const TopicIdentity& topic_identity() const noexcept;

    const RuntimeType& runtime_type() const noexcept;

    Result<Qos> actual_qos() const;

    Result<std::size_t> matched_subscriber_count() const;

    Result<bool> wait_for_all_acked(WaitTimeout timeout);

    Result<void> assert_liveliness();

    Result<std::unique_ptr<Event>> create_event(EventType type);

private:
    friend class Node;

    class Impl;

    explicit GenericPublisher(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> impl_;
};

}  // namespace dmw

#endif  // DMW_GENERIC_PUBLISHER_HPP_
