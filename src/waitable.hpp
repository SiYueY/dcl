#pragma once

#include <fastdds/dds/core/condition/WaitSet.hpp>

namespace dds {

class Waitable {
public:
    virtual ~Waitable() = default;

    virtual bool is_usable() const noexcept = 0;
    virtual void add_to_wait_set(eprosima::fastdds::dds::WaitSet& waitset) const = 0;
    virtual bool is_ready() const noexcept = 0;
    virtual bool execute() = 0;
};

}  // namespace dds
