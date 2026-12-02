#ifndef DMW_IMPL__TYPE_REGISTRY_HPP_
#define DMW_IMPL__TYPE_REGISTRY_HPP_

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastrtps/types/TypeObject.h>

#include "dmw/message_type.hpp"
#include "dmw/result.hpp"
#include "dmw/runtime_type.hpp"
#include "dmw/type_archive.hpp"
#include "dmw/type_identity.hpp"
#include "dmw/wait_timeout.hpp"
#include "impl/discovery_graph.hpp"
#include "impl/extension_runtime.hpp"
#include "impl/runtime_type_access.hpp"
#include "impl/type_identity_relations.hpp"

namespace dmw::impl {

class TypeRegistry : public std::enable_shared_from_this<TypeRegistry> {
public:
    TypeRegistry(
        std::uint64_t context_id,
        std::shared_ptr<ExtensionRuntime> runtime,
        std::shared_ptr<TypeIdentityRelations> relations);

    /// Lightweight static type upsert when a MessageType is registered or serialized.
    void observe_static_type(const MessageType& type) noexcept;

    /// Lightweight discovery upsert called from DiscoveryListener (no network wait / no IDL).
    void observe_discovered_type(
        const TypeIdentity& identity,
        const eprosima::fastrtps::types::TypeInformation* info) noexcept;

    Result<TypeResolutionToken> prepare_resolution();
    Result<void> interrupt_resolution(const TypeResolutionToken& token);
    void interrupt_all() noexcept;
    void shutdown() noexcept;

    Result<RuntimeType> resolve_runtime_type(
        eprosima::fastdds::dds::DomainParticipant* participant,
        const TypeIdentity& identity,
        WaitTimeout timeout,
        const TypeResolutionToken* token);

    Result<RuntimeType> resolve_topic_type(
        const DiscoveryGraph& graph,
        RuntimeMode runtime_mode,
        eprosima::fastdds::dds::DomainParticipant* participant,
        std::string_view logical_topic_name,
        WaitTimeout timeout,
        const TypeResolutionToken* token);

    Result<RuntimeType> import_type_archive(const TypeArchive& archive);

private:
    enum class EntryState { NameOnly, Identified, Resolving, Resolved, Conflict };

    struct Entry {
        TypeIdentity identity;
        std::shared_ptr<TypeIdentityRelations::Facts> facts;
        std::optional<eprosima::fastrtps::types::TypeInformation> remote_info;
        std::optional<eprosima::fastrtps::types::TypeObject> complete_object;
        std::optional<RuntimeType> resolved;
        EntryState state{EntryState::NameOnly};
        std::optional<Error> last_error;
        std::uint64_t lookup_generation{0};
    };

    std::string make_entry_key(const TypeIdentity& identity) const;
    Entry* find_matching_entry_locked(const TypeIdentity& identity);
    Result<RuntimeType> commit_resolved_locked(
        Entry& entry, const eprosima::fastrtps::types::TypeObject& complete_obj);

    const std::uint64_t context_id_;
    std::shared_ptr<ExtensionRuntime> runtime_;
    std::shared_ptr<TypeIdentityRelations> relations_;

    std::shared_ptr<std::atomic<std::size_t>> active_waiters_;
    std::atomic<std::uint64_t> next_alias_gen_{1};

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool shutdown_{false};
    std::uint64_t interrupt_generation_{0};
    std::size_t inflight_lookups_{0};
    std::vector<std::string> pending_alias_cleanups_;
    std::unordered_map<std::string, Entry> entries_;
};

}  // namespace dmw::impl

#endif  // DMW_IMPL__TYPE_REGISTRY_HPP_
