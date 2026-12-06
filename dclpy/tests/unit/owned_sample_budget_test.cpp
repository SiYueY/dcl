#include "owned_sample_budget.hpp"

#include <cassert>
#include <future>
#include <vector>

using dclpy::OwnedSampleBudget;
using dclpy::PayloadClass;

namespace {
template <class Function> void rejected(Function function) {
    bool failed = false;
    try {
        function();
    } catch (const dclpy::MiddlewareFailure &error) {
        failed = error.code == dmw::ErrorCode::ResourceExhausted;
    }
    assert(failed);
}
} // namespace

int main() {
    auto budget = std::make_shared<OwnedSampleBudget>(64, 256, 128, 64, 64);
    auto first = OwnedSampleBudget::reserve(budget, 64);
    auto second = OwnedSampleBudget::reserve(budget, 64);
    rejected([&] { (void)OwnedSampleBudget::reserve(budget, 1); });
    // Ordinary saturation must leave Goal and dedicated Cancel reserve intact.
    auto goal = OwnedSampleBudget::reserve(budget, 64, PayloadClass::GoalControl);
    rejected([&] { (void)OwnedSampleBudget::reserve(budget, 1, PayloadClass::GoalControl); });
    auto cancel = OwnedSampleBudget::reserve(budget, 64, PayloadClass::CancelControl);
    rejected([&] { (void)OwnedSampleBudget::reserve(budget, 1, PayloadClass::CancelControl); });
    assert(budget->snapshot()[0] == 256);
    goal.release();
    cancel.release();
    first.release();
    second.release();
    assert(budget->snapshot()[0] == 0 && budget->snapshot()[1] == 256);
    {
        // Already occupied control reserves must not be subtracted again
        // from the independently available ordinary capacity.
        auto goal_first = OwnedSampleBudget::reserve(budget, 64, PayloadClass::GoalControl);
        auto cancel_first = OwnedSampleBudget::reserve(budget, 64, PayloadClass::CancelControl);
        auto ordinary_first = OwnedSampleBudget::reserve(budget, 64);
        auto ordinary_second = OwnedSampleBudget::reserve(budget, 64);
        assert(budget->snapshot()[0] == 256);
    }
    assert(budget->snapshot()[0] == 0);
    rejected([&] { (void)OwnedSampleBudget::reserve(budget, 65); });
    // Stack unwinding returns the preallocation reservation before any retry.
    try {
        auto reservation = OwnedSampleBudget::reserve(budget, 64);
        throw std::bad_alloc();
    } catch (const std::bad_alloc &) {
    }
    assert(budget->snapshot()[0] == 0);
    std::vector<std::future<void>> contenders;
    for (int index = 0; index < 8; ++index) {
        contenders.push_back(std::async(std::launch::async, [budget] {
            for (int iteration = 0; iteration < 100; ++iteration) {
                try {
                    auto temporary = OwnedSampleBudget::reserve(budget, 64);
                    assert(budget->snapshot()[0] <= 128);
                } catch (const dclpy::MiddlewareFailure &error) {
                    assert(error.code == dmw::ErrorCode::ResourceExhausted);
                }
            }
        }));
    }
    for (auto &contender : contenders)
        contender.get();
    assert(budget->snapshot()[0] == 0);
    auto survivor = OwnedSampleBudget::reserve(budget, 64);
    std::weak_ptr<OwnedSampleBudget> remaining = budget;
    budget.reset();
    assert(!remaining.expired());
    survivor.release();
    // Futures keep copies of the pool until their shared state retires.
    contenders.clear();
    assert(remaining.expired());
}
