// Test-only ELF interposition; never installed or linked into DMW.
#include <atomic>
#include <cstdlib>
#include <dlfcn.h>
#include <new>

#include <fastdds/dds/core/condition/GuardCondition.hpp>
#include <fastdds/dds/core/condition/WaitSet.hpp>

namespace {
std::atomic<unsigned> mode{0};

template <class Function>
Function original(const char* symbol) {
    const auto address = dlsym(RTLD_NEXT, symbol);
    if (!address) std::abort();
    return reinterpret_cast<Function>(address);
}
}  // namespace

extern "C" void dmw_test_wake_fault(unsigned value) noexcept { mode.store(value); }

namespace eprosima::fastdds::dds {

ReturnCode_t GuardCondition::set_trigger_value(bool value) {
    switch (mode.load()) {
        case 1:
            return ReturnCode_t::RETCODE_ERROR;
        case 2:
            throw std::bad_alloc();
        default:
            break;
    }
    using Function = ReturnCode_t (*)(GuardCondition*, bool);
    static const auto real =
        original<Function>("_ZN8eprosima7fastdds3dds14GuardCondition17set_trigger_valueEb");
    return real(this, value);
}

ReturnCode_t WaitSet::attach_condition(const Condition& condition) {
    using Function = ReturnCode_t (*)(WaitSet*, const Condition&);
    static const auto real =
        original<Function>("_ZN8eprosima7fastdds3dds7WaitSet16attach_conditionERKNS1_9ConditionE");
    const auto result = real(this, condition);
    // Deliberately fail after the native side effect. The candidate must
    // remain alive even though the caller did not receive success.
    if (result == ReturnCode_t::RETCODE_OK) {
        if (mode.load() == 3) throw std::bad_alloc();
        if (mode.load() == 4) return ReturnCode_t::RETCODE_ERROR;
    }
    return result;
}

ReturnCode_t WaitSet::detach_condition(const Condition& condition) {
    const auto armed = mode.load();
    if (armed == 5) return ReturnCode_t::RETCODE_ERROR;
    if (armed == 7) throw std::bad_alloc();
    using Function = ReturnCode_t (*)(WaitSet*, const Condition&);
    static const auto real =
        original<Function>("_ZN8eprosima7fastdds3dds7WaitSet16detach_conditionERKNS1_9ConditionE");
    const auto result = real(this, condition);
    if (armed == 6) return ReturnCode_t::RETCODE_ERROR;
    if (armed == 8) throw std::bad_alloc();
    return result;
}

}  // namespace eprosima::fastdds::dds
