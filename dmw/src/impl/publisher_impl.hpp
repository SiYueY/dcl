#ifndef DMW_IMPL__PUBLISHER_IMPL_HPP_
#define DMW_IMPL__PUBLISHER_IMPL_HPP_

#include <memory>
#include <string>

#include <fastdds/dds/publisher/DataWriter.hpp>

#include "dmw/publisher.hpp"
#include "impl/event_parent_state.hpp"
#include "impl/context.hpp"

namespace dmw {

class Publisher::Impl {
public:
    Impl(
        std::shared_ptr<impl::Context> context, eprosima::fastdds::dds::DataWriter* writer,
        std::string topic_name, MessageType type, impl::Topic topic,
        impl::LocalEndpointRegistration metadata,
        std::shared_ptr<impl::EventParentState> event_parent)
    : context_(std::move(context)),
      writer_(writer),
      topic_name_(std::move(topic_name)),
      type_(std::move(type)),
      event_parent_(std::move(event_parent)),
      topic_(std::move(topic)),
      metadata_(std::move(metadata)) {}
    ~Impl() noexcept;

    void retain_node_entities(std::shared_ptr<impl::EntityReservation> reservation) noexcept {
        node_entities_ = std::move(reservation);
    }

    void adopt_entity_reservation(impl::EntityReservation reservation) noexcept {
        entities_ = std::move(reservation);
    }

    Result<void> write(const void* message);
    std::string_view topic_name() const noexcept { return topic_name_; }
    const MessageType& message_type() const noexcept { return type_; }
    Result<Qos> actual_qos() const;
    Result<std::size_t> matched_subscriber_count() const;
    Result<bool> wait_for_all_acked(WaitTimeout timeout);
    Result<void> assert_liveliness();
    Result<std::unique_ptr<Event>> create_event(EventType type);

private:
    std::shared_ptr<impl::Context> context_;
    impl::Context::OperationGuard cleanup_;
    std::shared_ptr<impl::EntityReservation> node_entities_;
    impl::EntityReservation entities_;
    eprosima::fastdds::dds::DataWriter* writer_;
    std::string topic_name_;
    MessageType type_;
    std::shared_ptr<impl::EventParentState> event_parent_;
    impl::Topic topic_;
    impl::LocalEndpointRegistration metadata_;
};

}  // namespace dmw

#endif  // DMW_IMPL__PUBLISHER_IMPL_HPP_
