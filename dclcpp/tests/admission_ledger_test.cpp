#include "internal.hpp"

#include <atomic>
#include <cassert>
#include <cstddef>
#include <limits>
#include <thread>
#include <vector>

namespace {
using Ledger = dclcpp::AdmissionLedger;

dclcpp::ContextOptions limits() {
    dclcpp::ContextOptions result;
    result.max_pending_operations = 10;
    result.max_pending_operations_per_entity = 6;
    result.reserved_control_operations = 4;
    result.reserved_cancel_operations = 1;
    result.max_pending_payload_bytes = 1024;
    result.reserved_control_payload_bytes = 512;
    result.max_sample_bytes = 64;
    result.max_control_sample_bytes = 32;
    return result;
}

Ledger::Lease take(dclcpp::Result<Ledger::Lease> result) {
    assert(result);
    return std::move(result).value();
}

void rejected(dclcpp::Result<Ledger::Lease> result) {
    assert(!result && result.error().code() == dclcpp::ErrorCode::ResourceExhausted);
}

void operation_reserves() {
    Ledger ledger(limits());
    auto ordinary = take(ledger.reserve(6, 0));
    rejected(ledger.reserve(1, 0));
    auto control = take(ledger.reserve(3, 0, true));
    rejected(ledger.reserve(1, 0, true));
    auto cancel = take(ledger.reserve_cancel_server_slot());
    assert(ledger.pending_ops == 10 && ledger.pending_payload_bytes == 32);
    rejected(ledger.reserve_cancel_server_slot());
    ordinary.release();
    ordinary.release();
    assert(ledger.pending_ops == 4);
    auto reused = take(ledger.reserve(6, 0));
    reused = {};
    control = {};
    cancel = {};
    assert(ledger.pending_ops == 0 && ledger.pending_payload_bytes == 0 && ledger.reserved_cancel_servers == 0);
}

void byte_reserves() {
    Ledger ledger(limits());
    std::vector<Ledger::Lease> ordinary, control;
    for (int i = 0; i < 8; ++i) ordinary.push_back(take(ledger.reserve(0, 64)));
    rejected(ledger.reserve(0, 1));
    for (int i = 0; i < 15; ++i) control.push_back(take(ledger.reserve(0, 32, true)));
    rejected(ledger.reserve(0, 1, true));
    auto cancel = take(ledger.reserve_cancel_server_slot());
    assert(ledger.pending_payload_bytes == 1024 && ledger.pending_ops == 1);
    ordinary.clear();
    assert(ledger.pending_payload_bytes == 512);
    auto last = take(ledger.reserve(0, 64));
    auto moved = std::move(last);
    last.release();
    assert(ledger.pending_payload_bytes == 576);
    moved = {};
    cancel = {};
    control.clear();
    assert(ledger.pending_payload_bytes == 0 && ledger.pending_ops == 0 && ledger.reserved_cancel_servers == 0);
}

void bounds_and_failed_slot_are_atomic() {
    Ledger ledger(limits());
    rejected(ledger.reserve(0, 65));
    rejected(ledger.reserve(0, 33, true));
    rejected(ledger.reserve(std::numeric_limits<std::size_t>::max(), 0));
    rejected(ledger.reserve(0, std::numeric_limits<std::size_t>::max()));
    auto ordinary = take(ledger.reserve(6, 0));
    auto control = take(ledger.reserve(3, 0, true));
    auto cancel = take(ledger.reserve_cancel_server_slot());
    rejected(ledger.reserve_cancel_server_slot());
    assert(ledger.reserved_cancel_servers == 1 && ledger.pending_ops == 10);
    cancel = {};
    auto next = take(ledger.reserve_cancel_server_slot());
    assert(ledger.reserved_cancel_servers == 1 && ledger.pending_ops == 10);
}

void concurrent_reserve_release() {
    Ledger ledger(limits());
    std::atomic<std::size_t> accepted{0};
    std::vector<std::thread> workers;
    for (int i = 0; i < 8; ++i) workers.emplace_back([&] {
        for (int j = 0; j < 2000; ++j) {
            auto result = ledger.reserve(1, 16);
            if (result) ++accepted;
            else assert(result.error().code() == dclcpp::ErrorCode::ResourceExhausted);
        }
    });
    for (auto& worker : workers) worker.join();
    assert(accepted > 0 && ledger.pending_ops == 0 && ledger.pending_payload_bytes == 0);
}
} // namespace

int main() {
    operation_reserves();
    byte_reserves();
    bounds_and_failed_slot_are_atomic();
    concurrent_reserve_release();
}
