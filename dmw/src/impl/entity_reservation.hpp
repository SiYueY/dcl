#ifndef DMW_IMPL__ENTITY_RESERVATION_HPP_
#define DMW_IMPL__ENTITY_RESERVATION_HPP_

#include <cstddef>
#include <utility>

namespace dmw::impl {

class Context;
enum class EntityKind { Node, Endpoint };

/// An unpublished creation owns its quota until rollback settles, then moves
/// it into the completed backing. That backing keeps Context alive. Faulted
/// native roots retain their accounting even when a facade is destroyed.
class EntityReservation {
public:
    EntityReservation() noexcept = default;
    ~EntityReservation() noexcept;

    EntityReservation(const EntityReservation&) = delete;
    EntityReservation& operator=(const EntityReservation&) = delete;

    EntityReservation(EntityReservation&& other) noexcept
    : context_(std::exchange(other.context_, nullptr)), kind_(other.kind_), count_(other.count_) {}

    EntityReservation& operator=(EntityReservation&& other) noexcept;

private:
    friend class Context;
    EntityReservation(Context& context, EntityKind kind, std::size_t count) noexcept
    : context_(&context), kind_(kind), count_(count) {}

    void reset() noexcept;

    Context* context_{nullptr};
    EntityKind kind_{EntityKind::Node};
    std::size_t count_{0};
};

}  // namespace dmw::impl

#endif  // DMW_IMPL__ENTITY_RESERVATION_HPP_
