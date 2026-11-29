#include <cassert>
#include <chrono>
#include <memory>
#include <type_traits>
#include <unordered_set>

#include "dmw/gid.hpp"
#include "dmw/result.hpp"
#include "impl/deadline.hpp"

int main() {
    static_assert(!std::is_copy_constructible_v<dmw::Result<std::unique_ptr<int>>>);
    auto owned = dmw::Result<std::unique_ptr<int>>::success(std::make_unique<int>(42));
    auto moved = std::move(owned);
    assert(moved && *moved.value() == 42);
    auto resource = std::move(moved).value();
    assert(resource && *resource == 42);

    auto error = dmw::Result<int>::failure(dmw::Error(dmw::ErrorCode::Busy, "held"));
    const auto copy = error;
    assert(!copy && !copy.has_value());
    assert(copy.error().code() == dmw::ErrorCode::Busy);
    assert(copy.error().message() == "held");
    auto empty = dmw::Result<void>::success();
    assert(empty);
    empty.value();
    auto failed = dmw::Result<void>::failure(std::move(error).error());
    assert(!failed && failed.error().code() == dmw::ErrorCode::Busy);

    dmw::Gid first;
    dmw::Gid second;
    assert(first == second && !(first != second));
    std::unordered_set<dmw::Gid, dmw::GidHash> identities{first, second};
    assert(identities.size() == 1);
    second.data.back() = 1;
    identities.insert(second);
    assert(first != second && identities.size() == 2);

    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    const auto maximum = Clock::time_point::max();
    const auto minimum = Clock::time_point::min();
    assert(dmw::impl::saturating_steady_add(maximum, 1ns) == maximum);
    assert(dmw::impl::saturating_steady_add(maximum - 1ns, 2ns) == maximum);
    assert(dmw::impl::saturating_steady_add(minimum, 1ns) == minimum + 1ns);
    assert(dmw::impl::saturating_steady_add(Clock::time_point{}, -1ns) == Clock::time_point{});
    assert(dmw::impl::steady_deadline(dmw::WaitTimeout::infinite()) == maximum);
    const auto before = Clock::now();
    const auto poll = dmw::impl::steady_deadline(dmw::WaitTimeout::poll());
    assert(poll >= before && poll <= Clock::now());
}
