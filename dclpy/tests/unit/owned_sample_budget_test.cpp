#include "owned_sample_budget.hpp"
#include "goal_storage_budget.hpp"
#include "response_storage.hpp"
#include "early_response_storage.hpp"

#include <cassert>
#include <cstdlib>
#include <new>
#include <future>
#include <thread>
#include <vector>

namespace { bool fail_candidate_array = false; }
void* operator new[](std::size_t size) {
    if (fail_candidate_array) { fail_candidate_array = false; throw std::bad_alloc(); }
    if (auto* value = std::malloc(size ? size : 1)) return value;
    throw std::bad_alloc();
}
void operator delete[](void* value) noexcept { std::free(value); }
void operator delete[](void* value, std::size_t) noexcept { std::free(value); }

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
    {
        auto budget = std::make_shared<OwnedSampleBudget>(1, 512, 128, 1, 8);
        fail_candidate_array = true;
        bool allocation_failed = false;
        try { dclpy::EarlyResponseStorage failed(budget, 8); }
        catch (const std::bad_alloc&) { allocation_failed = true; }
        assert(allocation_failed && !fail_candidate_array && budget->snapshot()[0] == 0);
        auto first = std::make_unique<dclpy::EarlyResponseStorage>(budget, 8);
        const auto bytes = first->bytes();
        assert(bytes > budget->max_sample() && budget->snapshot()[0] == bytes);
        for (std::size_t id = 1; id <= 8; ++id) first->append(id);
        first->discard(3);
        first->discard(99);
        assert(!first->contains(3) && first->contains(8) && first->size() == 7);
        assert(budget->snapshot()[0] == bytes);
        auto second = std::make_unique<dclpy::EarlyResponseStorage>(budget, 8);
        rejected([&] { dclpy::EarlyResponseStorage third(budget, 8); });
        assert(budget->snapshot()[0] == 2 * bytes);
        first.reset();
        second.reset();
        assert(budget->snapshot()[0] == 0);
        rejected([&] { dclpy::EarlyResponseStorage overflow(budget, std::numeric_limits<std::size_t>::max()); });
        assert(budget->snapshot()[0] == 0);
    }
    {
        auto budget = std::make_shared<dclpy::OwnedSampleBudget>(128, 2048, 512, 64, 128);
        auto storage = std::make_shared<dclpy::ResponseStorage>(nullptr, budget, 1);
        std::atomic<int> active{0}, successes{0};
        std::vector<std::thread> threads;
        for (int n = 0; n < 8; ++n) threads.emplace_back([&] {
            for (int k = 0; k < 1000; ++k) {
                auto loan = storage->try_loan();
                if (!loan) continue;
                assert(active.fetch_add(1) == 0);
                loan->validate(nullptr, budget, 1);
                loan->validate_scratch(budget, 1);
                loan->check_size(128);
                assert(active.fetch_sub(1) == 1);
                ++successes;
            }
        });
        for (auto& thread : threads) thread.join();
        assert(successes > 0 && budget->snapshot()[0] == 128);
        auto loan = storage->try_loan();
        storage.reset();
        assert(budget->snapshot()[0] == 128);
        bool foreign = false, oversized = false, foreign_scratch = false, foreign_budget = false;
        auto other_budget = std::make_shared<OwnedSampleBudget>(128, 2048, 512, 64, 128);
        try { loan->validate_scratch(budget, 2); }
        catch (const dclpy::MiddlewareFailure&) { foreign_scratch = true; }
        try { loan->validate_scratch(other_budget, 1); }
        catch (const dclpy::MiddlewareFailure&) { foreign_budget = true; }
        try { loan->validate(nullptr, budget, 2); } catch (const dclpy::MiddlewareFailure&) { foreign = true; }
        try { loan->check_size(129); } catch (const dclpy::MiddlewareFailure&) { oversized = true; }
        assert(foreign && foreign_scratch && foreign_budget && oversized && budget->snapshot()[3] == 1);
        loan.reset();
        assert(budget->snapshot()[0] == 0);
    }
    {
        using dclpy::GoalStorageBudget;
        auto goals = std::make_shared<GoalStorageBudget>(100, 60);
        auto first_goal = GoalStorageBudget::reserve(goals, 1, 60);
        rejected([&] { (void)GoalStorageBudget::reserve(goals, 1, 1); });
        auto other_server = GoalStorageBudget::reserve(goals, 2, 40);
        rejected([&] { (void)GoalStorageBudget::reserve(goals, 3, 1); });
        assert(goals->snapshot()[0] == 100 && goals->snapshot()[2] == 2);
        rejected([&] { (void)GoalStorageBudget::reserve(goals, 3, std::numeric_limits<std::size_t>::max()); });
        first_goal = {};
        assert(goals->snapshot()[0] == 40);
        auto replacement = GoalStorageBudget::reserve(goals, 1, 60);
        auto retained = std::make_shared<GoalStorageBudget::Lease>(std::move(replacement));
        auto delivery = retained;
        retained.reset();
        assert(goals->snapshot()[0] == 100);
        delivery.reset();
        assert(goals->snapshot()[0] == 40);
        std::weak_ptr<GoalStorageBudget> last = goals;
        goals.reset();
        assert(!last.expired());
        other_server = {};
        assert(last.expired());
    }
    {
        auto goals = std::make_shared<dclpy::GoalStorageBudget>(100, 60);
        unsigned notifications = 0;
        std::weak_ptr<dclpy::GoalStorageBudget> weak = goals;
        goals->set_wake(std::make_shared<const std::function<void()>>([weak, &notifications] {
            ++notifications;
            if (const auto pool = weak.lock()) (void)pool->snapshot();
        }));
        auto receive = dclpy::GoalStorageBudget::reserve(goals, 1, 40);
        receive.shrink(20);
        assert(goals->snapshot()[0] == 20 && notifications == 1 && goals->available(1, 40));
        receive = {};
        assert(goals->snapshot()[0] == 0 && notifications == 2);
        goals->record_drop();
        assert(goals->snapshot()[3] == 1);
        goals->set_wake({});
        std::vector<std::future<void>> contenders;
        for (int index = 0; index < 8; ++index) {
            contenders.push_back(std::async(std::launch::async, [goals] {
                for (int iteration = 0; iteration < 100; ++iteration) {
                    try {
                        auto lease = dclpy::GoalStorageBudget::reserve(goals, 1, 40);
                        assert(goals->snapshot()[0] <= 60);
                    } catch (const dclpy::MiddlewareFailure& error) {
                        assert(error.code == dmw::ErrorCode::ResourceExhausted);
                    }
                }
            }));
        }
        for (auto& contender : contenders) contender.get();
        assert(goals->snapshot()[0] == 0);
    }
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
    {
        unsigned notifications = 0;
        std::weak_ptr<OwnedSampleBudget> weak = budget;
        budget->set_wake(std::make_shared<const std::function<void()>>([weak, &notifications] {
            ++notifications;
            // Reentrant inspection proves notification is outside quota locks.
            if (const auto pool = weak.lock()) (void)pool->snapshot();
        }));
        auto receive = OwnedSampleBudget::reserve(budget, 64);
        assert(budget->available(64));
        receive.shrink(16);
        assert(budget->snapshot()[0] == 16 && notifications == 1);
        receive.release();
        assert(budget->snapshot()[0] == 0 && notifications == 2);
        budget->record_drop();
        assert(budget->snapshot()[3] == 1);
        budget->set_wake({});
    }
    auto survivor = OwnedSampleBudget::reserve(budget, 64);
    std::weak_ptr<OwnedSampleBudget> remaining = budget;
    budget.reset();
    assert(!remaining.expired());
    survivor.release();
    // Futures keep copies of the pool until their shared state retires.
    contenders.clear();
    assert(remaining.expired());
}
