#ifndef DMW_FASTDDS__MESSAGE_TYPE_HPP_
#define DMW_FASTDDS__MESSAGE_TYPE_HPP_

#include <memory>
#include <new>
#include <type_traits>
#include <typeindex>
#include <utility>

#include <fastdds/dds/topic/TopicDataType.hpp>
#include <fastdds/dds/topic/TypeSupport.hpp>

#include "dmw/message_type.hpp"
#include "dmw/result.hpp"
#include "dmw/visibility_control.hpp"

namespace dmw {
namespace impl {
class MessageTypeAccess;
}

namespace fastdds {

/// Internal bridge from the Fast DDS binding header to MessageType's private constructor.
class DMW_PUBLIC MessageTypeAdapter {
public:
    enum class ReceiveCommitStatus { Success, ResourceExhausted, Failed, AllocationFailure };

    /// Report failure without constructing an allocating Error inside noexcept.
    using ReceiveCommit = ReceiveCommitStatus (*)(const void* scratch, void* destination) noexcept;

    static Result<MessageType> create(
        eprosima::fastdds::dds::TypeSupport type_support, std::type_index pubsub_type,
        ReceiveCommit receive_commit = nullptr, std::string_view schema_digest = {});

    static std::type_index pubsub_type(const MessageType& message_type) noexcept;

    /// Return the optional transactional receive commit retained by a MessageType.
    static ReceiveCommit receive_commit(const MessageType& message_type) noexcept;

private:
    friend class dmw::impl::MessageTypeAccess;
    static const eprosima::fastdds::dds::TypeSupport& type_support(
        const MessageType& message_type) noexcept;
};

namespace detail {

template <class SampleT>
MessageTypeAdapter::ReceiveCommitStatus transactional_receive_commit(
    const void* scratch, void* destination) noexcept {
    using Status = MessageTypeAdapter::ReceiveCommitStatus;
    try {
        if constexpr (
            std::is_copy_constructible<SampleT>::value &&
            std::is_nothrow_swappable<SampleT>::value) {
            SampleT staged(*static_cast<const SampleT*>(scratch));
            using std::swap;
            swap(staged, *static_cast<SampleT*>(destination));
        } else {
            // The sample has already been consumed. Legacy assignment may
            // leave destination unspecified on failure, but safely destructible.
            *static_cast<SampleT*>(destination) = *static_cast<const SampleT*>(scratch);
        }
        return Status::Success;
    } catch (const std::bad_alloc&) {
        return Status::AllocationFailure;
    } catch (...) {
        return Status::Failed;
    }
}

}  // namespace detail

/// Construct a MessageType from a Fast DDS generated TopicDataType binding.
///
/// Supplying SampleT enables a transactional direct receive commit.  SampleT
/// uses staged copy plus no-throw swap when available, otherwise legacy assignment.
template <class PubSubTypeT, class SampleT = void>
Result<MessageType> create_message_type(std::string_view schema_digest = {}) {
    static_assert(
        std::is_base_of<eprosima::fastdds::dds::TopicDataType, PubSubTypeT>::value,
        "PubSubTypeT must derive from eprosima::fastdds::dds::TopicDataType");

    eprosima::fastdds::dds::TypeSupport type_support(new PubSubTypeT());
    if constexpr (std::is_void<SampleT>::value) {
        return MessageTypeAdapter::create(
            std::move(type_support), typeid(PubSubTypeT), nullptr, schema_digest);
    } else {
        static_assert(
            std::is_copy_assignable<SampleT>::value ||
                (std::is_copy_constructible<SampleT>::value &&
                 std::is_nothrow_swappable<SampleT>::value),
            "SampleT requires a safe receive commit or a custom provider adapter");
        return MessageTypeAdapter::create(
            std::move(type_support), typeid(PubSubTypeT),
            &detail::transactional_receive_commit<SampleT>, schema_digest);
    }
}

}  // namespace fastdds

}  // namespace dmw

#endif  // DMW_FASTDDS__MESSAGE_TYPE_HPP_
