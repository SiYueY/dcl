#include <cassert>

#include "dmw/context.hpp"

int main() {
    dmw::ContextOptions options;
    options.domain_id = 146;
    options.runtime_mode = dmw::RuntimeMode::DDS;
    auto dds = dmw::Context::create(options);
    assert(dds);
    assert(dds.value()->shutdown());
    assert(dds.value()->finalize());

    options.runtime_mode = dmw::RuntimeMode::ROS2;
    auto ros = dmw::Context::create(options);
#if DMW_TEST_ROS2_ENABLED
    assert(ros);
    assert(ros.value()->shutdown());
    assert(ros.value()->finalize());
#else
    assert(!ros && ros.error().code() == dmw::ErrorCode::Unsupported);
#endif
}
