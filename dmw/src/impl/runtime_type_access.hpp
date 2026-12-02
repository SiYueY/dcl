#ifndef DMW_IMPL__RUNTIME_TYPE_ACCESS_HPP_
#define DMW_IMPL__RUNTIME_TYPE_ACCESS_HPP_

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <fastrtps/types/TypeObject.h>

#include "dmw/runtime_type.hpp"
#include "impl/extension_runtime.hpp"
#include "impl/type_identity_relations.hpp"
#include "impl/type_model.hpp"

namespace dmw::impl {

struct WaiterSlot {
    enum class State { Prepared, Active, Interrupted, Retired };

    WaiterSlot(std::uint64_t ctx_id, std::uint64_t gen, std::shared_ptr<std::atomic<std::size_t>> counter) noexcept
    : context_id(ctx_id), generation(gen), active_waiters(std::move(counter)) {}

    ~WaiterSlot() noexcept { release_slot(); }

    void release_slot() noexcept {
        bool expected = true;
        if (slot_held.compare_exchange_strong(expected, false, std::memory_order_acq_rel)) {
            if (active_waiters) {
                active_waiters->fetch_sub(1, std::memory_order_acq_rel);
            }
        }
    }

    const std::uint64_t context_id;
    const std::uint64_t generation;
    std::shared_ptr<std::atomic<std::size_t>> active_waiters;
    std::atomic<bool> slot_held{true};
    std::mutex mutex;
    State state{State::Prepared};
    bool interrupted{false};
};

}  // namespace dmw::impl

namespace dmw::detail {

class RuntimeTypeAccess {
public:
    static RuntimeType create(
        TypeIdentity identity,
        std::shared_ptr<const dmw::impl::TypeModel> model,
        std::shared_ptr<dmw::impl::ExtensionRuntime> runtime,
        std::shared_ptr<dmw::impl::TypeIdentityRelations> relations,
        std::shared_ptr<dmw::impl::TypeIdentityRelations::Facts> facts,
        eprosima::fastrtps::types::TypeObject complete_object,
        dmw::impl::BudgetPool::Lease descriptor_lease);

    static bool valid(const RuntimeType& type) noexcept;
    static const std::shared_ptr<const dmw::impl::TypeModel>& model(
        const RuntimeType& type) noexcept;
    static const std::shared_ptr<dmw::impl::ExtensionRuntime>& runtime(
        const RuntimeType& type) noexcept;
    static const std::shared_ptr<dmw::impl::TypeIdentityRelations>& relations(
        const RuntimeType& type) noexcept;
    static const std::shared_ptr<dmw::impl::TypeIdentityRelations::Facts>& facts(
        const RuntimeType& type) noexcept;
    static const eprosima::fastrtps::types::TypeObject& complete_object(
        const RuntimeType& type) noexcept;

    static TypeResolutionToken create_token(std::shared_ptr<dmw::impl::WaiterSlot> slot);
    static std::shared_ptr<dmw::impl::WaiterSlot> token_slot(
        const TypeResolutionToken& token) noexcept;
};

}  // namespace dmw::detail

#endif  // DMW_IMPL__RUNTIME_TYPE_ACCESS_HPP_
