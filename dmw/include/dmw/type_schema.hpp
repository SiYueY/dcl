#ifndef DMW_TYPE_SCHEMA_HPP_
#define DMW_TYPE_SCHEMA_HPP_

#include <string>

namespace dmw {

enum class SchemaFormat {
    OmgIdl,
    Ros2Msg,
    Ros2Srv,
    Ros2Action
};

struct TypeSchema {
    SchemaFormat format{SchemaFormat::OmgIdl};
    std::string text;
};

}  // namespace dmw

#endif  // DMW_TYPE_SCHEMA_HPP_
