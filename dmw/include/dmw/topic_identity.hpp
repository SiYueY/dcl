#ifndef DMW_TOPIC_IDENTITY_HPP_
#define DMW_TOPIC_IDENTITY_HPP_

#include <string>

namespace dmw {

struct TopicIdentity {
    std::string topic_name;
    std::string wire_type_name;
};

}  // namespace dmw

#endif  // DMW_TOPIC_IDENTITY_HPP_
