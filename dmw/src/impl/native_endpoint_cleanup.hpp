#ifndef DMW_IMPL__NATIVE_ENDPOINT_CLEANUP_HPP_
#define DMW_IMPL__NATIVE_ENDPOINT_CLEANUP_HPP_

#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>

#include "impl/context.hpp"

namespace dmw::impl {

/// Cleanup runs outside ordinary DMW locks. A fault preserves the entire
/// native root; callers also transfer any listener whose detach is uncertain.
template <class Drain>
bool release_writer(
    Context& context, eprosima::fastdds::dds::DataWriter* writer, Drain&& drain) noexcept {
    if (writer == nullptr) return true;
    if (context.has_native_fault()) return false;
    try {
        if (writer->set_listener(nullptr) == eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
            drain();
            if (context.publisher()->delete_datawriter(writer) ==
                eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK)
                return true;
        }
    } catch (...) {
    }
    context.record_native_fault();
    return false;
}

template <class Drain>
bool release_reader(
    Context& context, eprosima::fastdds::dds::DataReader* reader, Drain&& drain) noexcept {
    if (reader == nullptr) return true;
    if (context.has_native_fault()) return false;
    try {
        if (reader->set_listener(nullptr) == eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK) {
            drain();
            if (context.subscriber()->delete_datareader(reader) ==
                eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK)
                return true;
        }
    } catch (...) {
    }
    context.record_native_fault();
    return false;
}

}  // namespace dmw::impl

#endif  // DMW_IMPL__NATIVE_ENDPOINT_CLEANUP_HPP_
