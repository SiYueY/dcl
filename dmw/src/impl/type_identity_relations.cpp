#include "impl/type_identity_relations.hpp"

#include <algorithm>

namespace dmw::impl {
namespace {

bool paired(const TypeIdentity& identity) noexcept {
    return identity.level() == TypeIdentityLevel::CompleteAndMinimal;
}

bool matches_pair(const TypeIdentity& identity, const TypeIdentity& pair) noexcept {
    if (!identity.valid() || !paired(pair)) return false;
    if (identity.complete_identifier().valid())
        return equal_identifiers(identity.complete_identifier(), pair.complete_identifier());
    return equal_identifiers(identity.minimal_identifier(), pair.minimal_identifier());
}

}  // namespace

std::shared_ptr<TypeIdentityRelations::Facts> TypeIdentityRelations::retain(
    const TypeIdentity& identity) {
    auto facts = std::make_shared<Facts>();
    facts->observed_ = identity;
    if (paired(identity)) facts->pair_ = identity;
    std::lock_guard lock(mutex_);
    facts_.erase(
        std::remove_if(
            facts_.begin(), facts_.end(), [](const auto& slot) { return slot.expired(); }),
        facts_.end());
    facts_.push_back(facts);
    return facts;
}

bool TypeIdentityRelations::consistent_locked(const TypeIdentity& identity) const noexcept {
    if (!paired(identity)) return true;
    for (const auto& slot : facts_) {
        const auto facts = slot.lock();
        if (facts && paired(facts->pair_) &&
            equal_identifiers(identity.complete_identifier(), facts->pair_.complete_identifier()) &&
            !equal_identifiers(identity.minimal_identifier(), facts->pair_.minimal_identifier()))
            return false;
    }
    return true;
}

bool TypeIdentityRelations::consistent(const TypeIdentity& identity) const noexcept {
    std::lock_guard lock(mutex_);
    return consistent_locked(identity);
}

bool TypeIdentityRelations::learn(Facts& facts, const TypeIdentity& identity) noexcept {
    std::lock_guard lock(mutex_);
    if (!consistent_locked(identity)) return false;
    if (compare_locked(paired(facts.pair_) ? facts.pair_ : facts.observed_, identity, identity) ==
        TypeIdentityMatch::Different)
        return false;
    if (paired(identity)) {
        facts.pair_ = identity;
    } else if (!paired(facts.pair_)) {
        for (const auto& slot : facts_) {
            const auto known = slot.lock();
            if (known && matches_pair(facts.observed_, known->pair_) &&
                matches_pair(identity, known->pair_)) {
                facts.pair_ = known->pair_;
                break;
            }
        }
    }
    return true;
}

TypeIdentityMatch TypeIdentityRelations::compare(
    const Facts& facts, const TypeIdentity& right,
    const TypeIdentity& additional_pair) const noexcept {
    std::lock_guard lock(mutex_);
    if (!consistent_locked(right)) return TypeIdentityMatch::Different;
    return compare_locked(
        paired(facts.pair_) ? facts.pair_ : facts.observed_, right, additional_pair);
}

TypeIdentityMatch TypeIdentityRelations::compare_locked(
    const TypeIdentity& left, const TypeIdentity& right,
    const TypeIdentity& additional_pair) const noexcept {
    const auto direct = compare_type_identities(left, right);
    if (direct != TypeIdentityMatch::Unknown) return direct;
    if (consistent_locked(additional_pair) && matches_pair(left, additional_pair) &&
        matches_pair(right, additional_pair))
        return TypeIdentityMatch::Same;
    for (const auto& slot : facts_) {
        const auto facts = slot.lock();
        if (facts && matches_pair(left, facts->pair_) && matches_pair(right, facts->pair_))
            return TypeIdentityMatch::Same;
    }
    return TypeIdentityMatch::Unknown;
}

}  // namespace dmw::impl
