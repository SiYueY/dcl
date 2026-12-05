#include "impl/type_registry.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <utility>

#include <fastdds/dds/topic/TypeSupport.hpp>
#include <fastrtps/types/TypeObjectFactory.h>

#include "dmw/error.hpp"
#include "impl/message_type_access.hpp"
#include "impl/native_type_identity.hpp"
#include "impl/type_archive_codec.hpp"
#include "impl/type_identity.hpp"
#include "impl/type_model.hpp"

namespace dmw::impl {

namespace xt = eprosima::fastrtps::types;

namespace {

std::string hex_encode(ByteView view) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(view.size() * 2);
    for (std::size_t i = 0; i < view.size(); ++i) {
        const auto b = view.data()[i];
        out.push_back(kHex[(b >> 4U) & 0x0FU]);
        out.push_back(kHex[b & 0x0FU]);
    }
    return out;
}

bool decode_hash_identifier(const TypeIdentifierValue& val, xt::TypeIdentifier& out) noexcept {
    if (!val.valid() || val.bytes().size() != 15) return false;
    const auto* d = val.bytes().data();
    if (d[0] != xt::EK_COMPLETE && d[0] != xt::EK_MINIMAL) return false;
    xt::EquivalenceHash h{};
    std::memcpy(h, d + 1, sizeof(h));
    out.equivalence_hash(h);
    out._d(d[0]);
    return true;
}

std::string normalize_logical_topic(std::string_view topic) {
    if (topic.empty()) return {};
    if (topic.front() == '/') return std::string(topic);
    return "/" + std::string(topic);
}

std::string to_dds_topic_name(std::string_view logical_topic, RuntimeMode mode) {
    const std::string norm = normalize_logical_topic(logical_topic);
    if (norm.empty()) return {};
    const std::string path = norm.substr(1);
    if (mode == RuntimeMode::ROS2) {
        return "rt/" + path;
    }
    return path;
}

}  // namespace

TypeRegistry::TypeRegistry(
    std::uint64_t context_id, std::shared_ptr<ExtensionRuntime> runtime,
    std::shared_ptr<TypeIdentityRelations> relations)
: context_id_(context_id),
  runtime_(std::move(runtime)),
  relations_(std::move(relations)),
  active_waiters_(std::make_shared<std::atomic<std::size_t>>(0)) {}

std::string TypeRegistry::make_entry_key(const TypeIdentity& identity) const {
    if (identity.complete_identifier().valid()) {
        return "C:" + hex_encode(identity.complete_identifier().bytes());
    }
    if (identity.minimal_identifier().valid()) {
        return "M:" + hex_encode(identity.minimal_identifier().bytes());
    }
    return "N:" + std::string(identity.wire_type_name());
}

TypeRegistry::Entry* TypeRegistry::find_matching_entry_locked(const TypeIdentity& identity) {
    if (!identity.valid()) return nullptr;
    const std::string direct_key = make_entry_key(identity);
    if (auto it = entries_.find(direct_key); it != entries_.end()) {
        return &it->second;
    }
    // Check provable equivalence via TypeIdentityRelations (e.g. Complete vs Minimal pair).
    for (auto& kv : entries_) {
        auto& entry = kv.second;
        if (entry.facts &&
            relations_->compare(*entry.facts, identity, identity) == TypeIdentityMatch::Same) {
            return &entry;
        }
        if (identity.level() == TypeIdentityLevel::NameOnly &&
            entry.identity.wire_type_name() == identity.wire_type_name()) {
            return &entry;
        }
    }
    return nullptr;
}

void TypeRegistry::observe_static_type(const MessageType& type) noexcept {
    try {
        const TypeIdentity id = type.identity();
        if (!id.valid()) return;

        const auto& codec = MessageTypeAccess::codec(type);
        std::optional<xt::TypeObject> complete_obj;
        if (const auto obj_opt = codec->type_object()) {
            if (obj_opt->m_type_object._d() == xt::EK_COMPLETE) {
                complete_obj = obj_opt->m_type_object;
            }
        }
        std::optional<xt::TypeInformation> info_opt;
        if (const auto ti = codec->type_information()) {
            info_opt = ti->type_information;
        }

        std::lock_guard<std::mutex> lock(mutex_);
        if (shutdown_) return;
        Entry* existing = find_matching_entry_locked(id);
        if (!existing) {
            if (entries_.size() >= runtime_->policy().max_type_registry_entries) {
                runtime_->note_resolution_failure();
                return;
            }
            const std::string key = make_entry_key(id);
            auto [it, inserted] = entries_.emplace(key, Entry{});
            (void)inserted;
            existing = &it->second;
            existing->identity = id;
            existing->facts = relations_->retain(id);
            existing->state = (id.level() == TypeIdentityLevel::NameOnly) ? EntryState::NameOnly
                                                                          : EntryState::Identified;
            runtime_->note_registry_entries(entries_.size());
        } else if (existing->facts) {
            relations_->learn(*existing->facts, id);
            if (id.level() == TypeIdentityLevel::CompleteAndMinimal ||
                (existing->identity.level() == TypeIdentityLevel::NameOnly &&
                 id.level() != TypeIdentityLevel::NameOnly)) {
                existing->identity = id;
                if (existing->state == EntryState::NameOnly) {
                    existing->state = EntryState::Identified;
                }
            }
        }
        if (info_opt.has_value() && !existing->remote_info.has_value()) {
            existing->remote_info = *info_opt;
        }
        if (complete_obj.has_value() && !existing->complete_object.has_value()) {
            existing->complete_object = *complete_obj;
        }
        cv_.notify_all();
    } catch (const std::exception& e) {
        if (runtime_) runtime_->note_resolution_failure();
        std::fprintf(stderr, "[dmw::TypeRegistry] observe_static_type error: %s\n", e.what());
    } catch (...) {
        if (runtime_) runtime_->note_resolution_failure();
        std::fprintf(
            stderr, "[dmw::TypeRegistry] observe_static_type error: unknown exception\n");
    }
}

void TypeRegistry::observe_discovered_type(
    const TypeIdentity& identity, const xt::TypeInformation* info) noexcept {
    if (!identity.valid()) return;
    try {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutdown_) return;
        Entry* existing = find_matching_entry_locked(identity);
        if (!existing) {
            if (entries_.size() >= runtime_->policy().max_type_registry_entries) {
                runtime_->note_resolution_failure();
                return;
            }
            const std::string key = make_entry_key(identity);
            auto [it, inserted] = entries_.emplace(key, Entry{});
            (void)inserted;
            existing = &it->second;
            existing->identity = identity;
            existing->facts = relations_->retain(identity);
            existing->state = (identity.level() == TypeIdentityLevel::NameOnly)
                                  ? EntryState::NameOnly
                                  : EntryState::Identified;
            runtime_->note_registry_entries(entries_.size());
        } else {
            if (existing->facts && !relations_->learn(*existing->facts, identity)) {
                existing->state = EntryState::Conflict;
                runtime_->note_type_conflict();
            } else if (
                identity.level() != TypeIdentityLevel::NameOnly &&
                (existing->identity.level() == TypeIdentityLevel::NameOnly ||
                 identity.level() == TypeIdentityLevel::CompleteAndMinimal)) {
                existing->identity = identity;
                if (existing->state == EntryState::NameOnly) {
                    existing->state = EntryState::Identified;
                }
            }
        }
        if (info != nullptr && !existing->remote_info.has_value()) {
            existing->remote_info = *info;
        }
        cv_.notify_all();
    } catch (const std::exception& e) {
        if (runtime_) runtime_->note_resolution_failure();
        std::fprintf(stderr, "[dmw::TypeRegistry] observe_discovered_type error: %s\n", e.what());
    } catch (...) {
        if (runtime_) runtime_->note_resolution_failure();
        std::fprintf(
            stderr, "[dmw::TypeRegistry] observe_discovered_type error: unknown exception\n");
    }
}

Result<TypeResolutionToken> TypeRegistry::prepare_resolution() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutdown_) {
            return Result<TypeResolutionToken>::failure(
                Error(ErrorCode::ContextShutdown, "Context is shut down"));
        }
    }
    const std::size_t max_waiters = runtime_->policy().max_type_resolution_waiters;
    std::size_t cur = active_waiters_->load(std::memory_order_acquire);
    while (true) {
        if (cur >= max_waiters) {
            return Result<TypeResolutionToken>::failure(Error(
                ErrorCode::ResourceExhausted,
                "Active type resolution waiters exceed max_type_resolution_waiters"));
        }
        if (active_waiters_->compare_exchange_weak(cur, cur + 1, std::memory_order_acq_rel)) {
            break;
        }
    }
    std::uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        gen = interrupt_generation_;
    }
    auto slot = std::make_shared<WaiterSlot>(context_id_, gen, active_waiters_);
    return Result<TypeResolutionToken>::success(
        detail::RuntimeTypeAccess::create_token(std::move(slot)));
}

Result<void> TypeRegistry::interrupt_resolution(const TypeResolutionToken& token) {
    auto slot = detail::RuntimeTypeAccess::token_slot(token);
    if (!slot) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "TypeResolutionToken is invalid"));
    }
    if (slot->context_id != context_id_) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "TypeResolutionToken belongs to a different Context"));
    }
    {
        std::lock_guard<std::mutex> slock(slot->mutex);
        slot->interrupted = true;
        if (slot->state == WaiterSlot::State::Prepared) {
            slot->state = WaiterSlot::State::Interrupted;
            slot->release_slot();
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cv_.notify_all();
    }
    return Result<void>::success();
}

void TypeRegistry::interrupt_all() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    ++interrupt_generation_;
    cv_.notify_all();
}

void TypeRegistry::shutdown() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    shutdown_ = true;
    ++interrupt_generation_;
    cv_.notify_all();
}

Result<RuntimeType> TypeRegistry::commit_resolved_locked(
    Entry& entry, const xt::TypeObject& complete_obj) {
    if (entry.resolved.has_value()) {
        return Result<RuntimeType>::success(*entry.resolved);
    }

    const auto& pol = runtime_->policy();
    auto model_res = build_type_model(
        complete_obj, std::string(entry.identity.wire_type_name()),
        [](const xt::TypeIdentifier& id) -> const xt::TypeObject* {
            return xt::TypeObjectFactory::get_instance()->get_type_object(&id);
        },
        pol.max_dynamic_value_depth, pol.max_type_identifier_bytes,
        pol.max_type_dependencies_per_root);
    if (!model_res) {
        if (model_res.error().code() == ErrorCode::ProtocolFault) {
            entry.state = EntryState::Conflict;
            runtime_->note_type_conflict();
        }
        return Result<RuntimeType>::failure(model_res.error());
    }

    const std::size_t approx_bytes = 256U + model_res.value()->fields.size() * 128U;
    auto desc_lease = BudgetPool::reserve(runtime_->descriptor_pool(), approx_bytes);
    if (!desc_lease) {
        return Result<RuntimeType>::failure(desc_lease.error());
    }

    RuntimeType rt = detail::RuntimeTypeAccess::create(
        entry.identity, std::move(model_res.value()), runtime_, relations_, entry.facts,
        complete_obj, std::move(desc_lease.value()));
    entry.complete_object = complete_obj;
    entry.resolved = rt;
    entry.state = EntryState::Resolved;
    runtime_->note_resolution_success();
    return Result<RuntimeType>::success(std::move(rt));
}

Result<RuntimeType> TypeRegistry::resolve_runtime_type(
    const TypeIdentity& identity,
    WaitTimeout timeout, const TypeResolutionToken* token) {
    if (!identity.valid()) {
        return Result<RuntimeType>::failure(
            Error(ErrorCode::InvalidArgument, "TypeIdentity must be valid"));
    }

    // One-shot token admission (RC-07).
    std::shared_ptr<WaiterSlot> slot;
    if (token != nullptr) {
        slot = detail::RuntimeTypeAccess::token_slot(*token);
        if (!slot) {
            return Result<RuntimeType>::failure(
                Error(ErrorCode::InvalidArgument, "TypeResolutionToken is invalid"));
        }
        if (slot->context_id != context_id_) {
            return Result<RuntimeType>::failure(
                Error(ErrorCode::InvalidArgument, "TypeResolutionToken belongs to another Context"));
        }
        std::lock_guard<std::mutex> slock(slot->mutex);
        if (slot->state == WaiterSlot::State::Active) {
            return Result<RuntimeType>::failure(
                Error(ErrorCode::Busy, "TypeResolutionToken is already active"));
        }
        if (slot->state == WaiterSlot::State::Interrupted || slot->interrupted) {
            slot->state = WaiterSlot::State::Interrupted;
            slot->release_slot();
            return Result<RuntimeType>::failure(
                Error(ErrorCode::Interrupted, "TypeResolutionToken was interrupted"));
        }
        if (slot->state != WaiterSlot::State::Prepared) {
            return Result<RuntimeType>::failure(
                Error(ErrorCode::InvalidState, "TypeResolutionToken has already been retired"));
        }
        slot->state = WaiterSlot::State::Active;
    }

    struct SlotRetirer {
        std::shared_ptr<WaiterSlot> s;
        ~SlotRetirer() noexcept {
            if (!s) return;
            std::lock_guard<std::mutex> slock(s->mutex);
            if (s->state == WaiterSlot::State::Active) {
                s->state = s->interrupted ? WaiterSlot::State::Interrupted
                                          : WaiterSlot::State::Retired;
            }
            s->release_slot();
        }
    } retirer{slot};

    const bool has_deadline = (timeout.kind() == WaitTimeout::Kind::Finite);
    const bool poll_only = (timeout.kind() == WaitTimeout::Kind::Poll);
    const auto deadline = has_deadline
                              ? (std::chrono::steady_clock::now() + timeout.duration())
                              : std::chrono::steady_clock::time_point::max();

    auto is_cancelled = [&](std::uint64_t base_gen) -> std::optional<Error> {
        if (shutdown_) {
            return Error(ErrorCode::ContextShutdown, "Context shut down during type resolution");
        }
        if (interrupt_generation_ != base_gen) {
            return Error(ErrorCode::Interrupted, "Type resolution was interrupted");
        }
        if (slot) {
            std::lock_guard<std::mutex> slock(slot->mutex);
            if (slot->interrupted || slot->generation != interrupt_generation_) {
                return Error(ErrorCode::Interrupted, "TypeResolutionToken was interrupted");
            }
        }
        return std::nullopt;
    };

    std::unique_lock<std::mutex> lock(mutex_);
    const std::uint64_t base_gen = slot ? slot->generation : interrupt_generation_;

    while (true) {
        if (auto err = is_cancelled(base_gen)) {
            return Result<RuntimeType>::failure(std::move(*err));
        }

        Entry* entry = find_matching_entry_locked(identity);
        if (!entry) {
            // Check if process-global TypeObjectFactory already has a locally registered object
            // for this explicit Complete identifier.
            xt::TypeIdentifier tid;
            if (identity.complete_identifier().valid() &&
                decode_hash_identifier(identity.complete_identifier(), tid)) {
                const auto* obj = xt::TypeObjectFactory::get_instance()->get_type_object(&tid);
                if (obj && obj->_d() == xt::EK_COMPLETE) {
                    if (entries_.size() >= runtime_->policy().max_type_registry_entries) {
                        return Result<RuntimeType>::failure(Error(
                            ErrorCode::ResourceExhausted,
                            "TypeRegistry exceeds max_type_registry_entries"));
                    }
                    const std::string key = make_entry_key(identity);
                    auto [it, inserted] = entries_.emplace(key, Entry{});
                    (void)inserted;
                    entry = &it->second;
                    entry->identity = identity;
                    entry->facts = relations_->retain(identity);
                    entry->complete_object = *obj;
                    entry->state = EntryState::Identified;
                    runtime_->note_registry_entries(entries_.size());
                }
            }
        }

        if (!entry) {
            return Result<RuntimeType>::failure(
                Error(ErrorCode::NotFound, "TypeIdentity has not been observed in this Context"));
        }

        if (entry->state == EntryState::Conflict) {
            return Result<RuntimeType>::failure(
                Error(ErrorCode::TypeMismatch, "TypeIdentity is in Conflict state"));
        }

        if (entry->state == EntryState::Resolved && entry->resolved.has_value()) {
            return Result<RuntimeType>::success(*entry->resolved);
        }

        // Fast local path: Complete TypeObject already available locally.
        if (entry->complete_object.has_value()) {
            return commit_resolved_locked(*entry, *entry->complete_object);
        }
        if (entry->identity.complete_identifier().valid()) {
            xt::TypeIdentifier tid;
            if (decode_hash_identifier(entry->identity.complete_identifier(), tid)) {
                const auto* obj = xt::TypeObjectFactory::get_instance()->get_type_object(&tid);
                if (obj && obj->_d() == xt::EK_COMPLETE) {
                    return commit_resolved_locked(*entry, *obj);
                }
            }
        }

        // Remote resolution is not part of the stock-SDK V1 baseline.
        if (entry->state == EntryState::Identified && entry->remote_info.has_value()) {
            runtime_->note_resolution_failure();
            return Result<RuntimeType>::failure(Error(
                ErrorCode::Unsupported, "Remote TypeLookup is not enabled in V1"));
        }

        if (poll_only) {
            runtime_->note_resolution_timeout();
            return Result<RuntimeType>::failure(
                Error(ErrorCode::Timeout, "RuntimeType not immediately resolved"));
        }

        if (has_deadline) {
            if (std::chrono::steady_clock::now() >= deadline) {
                runtime_->note_resolution_timeout();
                return Result<RuntimeType>::failure(
                    Error(ErrorCode::Timeout, "Timed out waiting for RuntimeType resolution"));
            }
            cv_.wait_until(lock, deadline);
        } else {
            cv_.wait(lock);
        }
    }
}

Result<RuntimeType> TypeRegistry::resolve_topic_type(
    const DiscoveryGraph& graph, RuntimeMode runtime_mode,
    std::string_view logical_topic_name,
    WaitTimeout timeout, const TypeResolutionToken* token) {
    if (logical_topic_name.empty()) {
        return Result<RuntimeType>::failure(
            Error(ErrorCode::InvalidArgument, "Topic name must not be empty"));
    }

    const std::string target_dds_topic = to_dds_topic_name(logical_topic_name, runtime_mode);
    const std::string target_logical = normalize_logical_topic(logical_topic_name);

    const auto view = graph.view();
    std::vector<TypeIdentity> candidates;
    auto collect_if_match = [&](const std::string& dds_topic, const TypeIdentity& tid,
                                const std::string& wire_type) {
        if (dds_topic != target_dds_topic && dds_topic != target_logical) return;
        if (tid.valid()) {
            candidates.push_back(tid);
        } else if (!wire_type.empty()) {
            candidates.push_back(TypeIdentityAccess::create(wire_type, {}, {}));
        }
    };

    for (const auto& ep : view.local_endpoints) {
        collect_if_match(ep.topic, ep.type_identity, ep.type);
    }
    for (const auto& ep : view.endpoints) {
        if (ep.lifecycle == DiscoveryChange::Removed) continue;
        collect_if_match(ep.topic, ep.type_identity, ep.type);
    }

    if (candidates.empty()) {
        return Result<RuntimeType>::failure(
            Error(ErrorCode::NotFound, "No endpoints discovered for topic"));
    }

    // Merge provably Same candidates; reject Different or Unknown conflicts!
    TypeIdentity chosen = candidates.front();
    auto chosen_facts = relations_->retain(chosen);
    for (std::size_t i = 1; i < candidates.size(); ++i) {
        const auto& c = candidates[i];
        const auto match = relations_->compare(*chosen_facts, c, c);
        if (match == TypeIdentityMatch::Different) {
            return Result<RuntimeType>::failure(
                Error(ErrorCode::TypeMismatch, "Topic has conflicting TypeIdentity candidates"));
        }
        if (match == TypeIdentityMatch::Unknown) {
            // Two NameOnly candidates with identical wire_type_name still represent a single
            // NameOnly candidate; differing wire names or unproven pairs are TypeMismatch.
            if (chosen.level() == TypeIdentityLevel::NameOnly &&
                c.level() == TypeIdentityLevel::NameOnly &&
                chosen.wire_type_name() == c.wire_type_name()) {
                continue;
            }
            return Result<RuntimeType>::failure(Error(
                ErrorCode::TypeMismatch,
                "Topic has multiple TypeIdentity candidates that cannot be proven identical"));
        }
        // match == Same: prefer stronger identity level (CompleteAndMinimal > Complete > Minimal).
        relations_->learn(*chosen_facts, c);
        if (static_cast<int>(c.level()) > static_cast<int>(chosen.level())) {
            chosen = c;
        }
    }

    return resolve_runtime_type(chosen, timeout, token);
}

Result<RuntimeType> TypeRegistry::import_type_archive(const TypeArchive& archive) {
    // Stage A (Zero-Mutation Validation): validate archive against this Context's policy,
    // verify hashes & closure, and build the immutable TypeModel purely from archive bytes.
    auto reject = [&](Error err) -> Result<RuntimeType> {
        runtime_->note_archive_reject();
        return Result<RuntimeType>::failure(std::move(err));
    };

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutdown_) {
            return Result<RuntimeType>::failure(
                Error(ErrorCode::ContextShutdown, "Context is shut down"));
        }
    }

    auto decoded_res = validate_and_decode_archive(archive, runtime_->policy());
    if (!decoded_res) return reject(decoded_res.error());
    const DecodedTypeArchive& dec = decoded_res.value();

    const auto root_key_res = encode_type_identifier_compat(
        dec.complete_id, runtime_->policy().max_type_identifier_bytes);
    if (!root_key_res) return reject(root_key_res.error());
    const auto& root_complete_obj = dec.objects.at(root_key_res.value());

    // Build TypeModel strictly from the validated archive map (zero global mutation yet).
    const auto& pol = runtime_->policy();
    auto model_res = build_type_model(
        root_complete_obj, std::string(dec.root_identity.wire_type_name()),
        [&](const xt::TypeIdentifier& dep_id) -> const xt::TypeObject* {
            auto dk = encode_type_identifier_compat(dep_id, pol.max_type_identifier_bytes);
            if (!dk) return nullptr;
            auto it = dec.objects.find(dk.value());
            return (it != dec.objects.end()) ? &it->second : nullptr;
        },
        pol.max_dynamic_value_depth, pol.max_type_identifier_bytes,
        pol.max_type_dependencies_per_root);
    if (!model_res) {
        return reject(model_res.error());
    }

    // Check Context-local TypeRegistry state before touching process-global native registry.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutdown_) {
            return Result<RuntimeType>::failure(
                Error(ErrorCode::ContextShutdown, "Context is shut down"));
        }
        Entry* existing = find_matching_entry_locked(dec.root_identity);
        if (existing) {
            if (existing->state == EntryState::Conflict) {
                return reject(
                    Error(ErrorCode::TypeMismatch, "Target TypeIdentity is in Conflict state"));
            }
            if (existing->facts && !relations_->consistent(dec.root_identity)) {
                return reject(
                    Error(ErrorCode::TypeMismatch, "Archive TypeIdentity conflicts with registry"));
            }
            if (existing->state == EntryState::Resolved && existing->resolved.has_value()) {
                // Idempotent match: verify root Complete TypeObject is byte-identical.
                if (existing->complete_object.has_value()) {
                    auto existing_bytes = encode_type_object_compat(
                        *existing->complete_object, pol.max_type_object_bytes);
                    const auto& incoming_bytes = dec.raw_objects.at(root_key_res.value());
                    if (!existing_bytes || existing_bytes.value() != incoming_bytes) {
                        return reject(Error(
                            ErrorCode::TypeMismatch,
                            "Imported TypeArchive disagrees with existing resolved RuntimeType"));
                    }
                }
                return Result<RuntimeType>::success(*existing->resolved);
            }
        } else if (entries_.size() >= pol.max_type_registry_entries) {
            return reject(Error(
                ErrorCode::ResourceExhausted, "TypeRegistry exceeds max_type_registry_entries"));
        }
    }

    return reject(Error(
        ErrorCode::Unsupported,
        "Native TypeArchive import is outside the stock-SDK V1 baseline"));
}

}  // namespace dmw::impl
