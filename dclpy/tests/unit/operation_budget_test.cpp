#include "operation_budget.hpp"

#include <cassert>
#include <future>
#include <vector>

using dclpy::OperationBudget;
using dclpy::OperationKind;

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
    auto budget = std::make_shared<OperationBudget>(8, 1, 4, 1);
    {
        auto first = OperationBudget::reserve(budget, 42);
        auto alias = first;
        rejected([&] { (void)OperationBudget::reserve(budget, 42); });
        first.reset();
        assert(budget->snapshot()[0] == 1);
        alias.reset();
        assert(budget->snapshot()[0] == 0);
    }
    std::vector<std::shared_ptr<OperationBudget::Lease>> work;
    for (unsigned index = 1; index <= 4; ++index)
        work.push_back(OperationBudget::reserve(budget, index));
    rejected([&] { (void)OperationBudget::reserve(budget, 5); });
    for (int index = 0; index < 3; ++index)
        work.push_back(OperationBudget::reserve(budget, 1, OperationKind::GoalControl));
    rejected([&] { (void)OperationBudget::reserve(budget, 1, OperationKind::GoalControl); });
    work.push_back(OperationBudget::reserve(budget, 1, OperationKind::CancelControl));
    assert(budget->snapshot()[0] == 8 && budget->snapshot()[1] == 8);
    work.clear();
    assert(budget->snapshot()[0] == 0);
    // Control-first occupancy must not subtract its reserve a second time
    // from the ordinary class allowance.
    work.push_back(OperationBudget::reserve(budget, 1, OperationKind::CancelControl));
    for (int index = 0; index < 3; ++index)
        work.push_back(OperationBudget::reserve(budget, 1, OperationKind::GoalControl));
    for (unsigned index = 1; index <= 4; ++index)
        work.push_back(OperationBudget::reserve(budget, index));
    assert(budget->snapshot()[0] == 8);
    work.clear();
    std::vector<std::future<void>> contenders;
    for (unsigned index = 1; index <= 8; ++index)
        contenders.push_back(std::async(std::launch::async, [budget, index] {
            for (int repeat = 0; repeat < 100; ++repeat) {
                try {
                    auto lease = OperationBudget::reserve(budget, index);
                    assert(budget->snapshot()[0] <= 4);
                } catch (const dclpy::MiddlewareFailure &error) {
                    assert(error.code == dmw::ErrorCode::ResourceExhausted);
                }
            }
        }));
    for (auto &contender : contenders)
        contender.get();
    contenders.clear();
    assert(budget->snapshot()[0] == 0);
    auto survivor = OperationBudget::reserve(budget, 42);
    std::weak_ptr<OperationBudget> remaining = budget;
    budget.reset();
    assert(!remaining.expired());
    survivor.reset();
    assert(remaining.expired());
}
