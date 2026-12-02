#ifndef DMW_IMPL__GENERIC_SUBSCRIBER_IMPL_HPP_
#define DMW_IMPL__GENERIC_SUBSCRIBER_IMPL_HPP_

#include <memory>
#include <mutex>
#include <string>

#include <fastdds/dds/subscriber/DataReader.hpp>

#include "dmw/generic_subscriber.hpp"
#include "impl/context.hpp"
#include "impl/event_parent_state.hpp"
#include "impl/reader_wait_state.hpp"

namespace dmw {

class GenericSubscriber::Impl {
public:
    Impl(
        std::shared_ptr<impl::Context> context, eprosima::fastdds::dds::DataReader* reader,
        TopicIdentity topic_identity, RuntimeType runtime_type, impl::Topic topic,
        impl::LocalEndpointRegistration metadata)
    : context_(context),
      reader_(reader),
      topic_identity_(std::move(topic_identity)),
      runtime_type_(std::move(runtime_type)),
      wait_state_(std::make_shared<impl::ReaderWaitState>(std::move(context), reader)),
      event_parent_(std::make_shared<impl::EventParentState>(context_)),
      topic_(std::move(topic)),
      metadata_(std::move(metadata)) {}
    ~Impl() noexcept;

    void retain_node_entities(std::shared_ptr<impl::EntityReservation> reservation) noexcept {
        node_entities_ = std::move(reservation);
    }

    void adopt_entity_reservation(impl::EntityReservation reservation) noexcept {
        entities_ = std::move(reservation);
    }

    Result<bool> read(SerializedSample& sample);
    std::string_view topic_name() const noexcept { return topic_identity_.topic_name; }
    const TopicIdentity& topic_identity() const noexcept { return topic_identity_; }
    const RuntimeType& runtime_type() const noexcept { return runtime_type_; }
    Result<Qos> actual_qos() const;
    Result<std::size_t> matched_publisher_count() const;
    Result<std::unique_ptr<Event>> create_event(EventType type);
    const std::shared_ptr<impl::ReaderWaitState>& wait_state() const noexcept {
        return wait_state_;
    }

private:
    std::shared_ptr<impl::Context> context_;
    impl::Context::OperationGuard cleanup_;
    std::shared_ptr<impl::EntityReservation> node_entities_;
    impl::EntityReservation entities_;
    eprosima::fastdds::dds::DataReader* reader_;
    TopicIdentity topic_identity_;
    RuntimeType runtime_type_;
    std::shared_ptr<impl::ReaderWaitState> wait_state_;
    std::shared_ptr<impl::EventParentState> event_parent_;
    impl::Topic topic_;
    impl::LocalEndpointRegistration metadata_;
    std::mutex read_mutex_;
};

}  // namespace dmw

#endif  // DMW_IMPL__GENERIC_SUBSCRIBER_IMPL_HPP_
