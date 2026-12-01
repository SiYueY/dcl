#ifndef DMW_IMPL_TYPE_IDENTITY_RELATIONS_HPP_
#define DMW_IMPL_TYPE_IDENTITY_RELATIONS_HPP_

#include <memory>
#include <mutex>
#include <vector>

#include "impl/type_identity.hpp"

namespace dmw::impl {

// A Context's pair facts are retained by native registrations, not by public
// descriptor mutation. The index owns weak references only. Each registration
// retains at most one pair; expired slots are reclaimed before adding a slot.
class TypeIdentityRelations {
public:
    class Facts {
        friend class TypeIdentityRelations;
        TypeIdentity observed_;
        TypeIdentity pair_;
    };

    std::shared_ptr<Facts> retain(const TypeIdentity& identity);
    bool learn(Facts& facts, const TypeIdentity& identity) noexcept;
    bool consistent(const TypeIdentity& identity) const noexcept;
    TypeIdentityMatch compare(
        const Facts& facts, const TypeIdentity& right,
        const TypeIdentity& additional_pair = {}) const noexcept;

private:
    bool consistent_locked(const TypeIdentity& identity) const noexcept;
    TypeIdentityMatch compare_locked(
        const TypeIdentity& left, const TypeIdentity& right,
        const TypeIdentity& additional_pair) const noexcept;
    mutable std::mutex mutex_;
    std::vector<std::weak_ptr<Facts>> facts_;
};

}  // namespace dmw::impl

#endif  // DMW_IMPL_TYPE_IDENTITY_RELATIONS_HPP_
