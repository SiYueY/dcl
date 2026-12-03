#ifndef DCLPY_EVENT_HPP_
#define DCLPY_EVENT_HPP_

#include <memory>
#include <optional>
#include <utility>

#include "context.hpp"
#include "dmw/event.hpp"
#include "dmw/guard_condition.hpp"
#include "dmw/time_jump_event.hpp"
#include "waitable.hpp"

namespace dclpy {

class NativeEvent final : public NativeWaitable {
public:
    NativeEvent(std::shared_ptr<NativeContext> context, std::unique_ptr<dmw::Event> event)
    : context_(std::move(context)),
      backing_(context_->adopt(std::move(event))) {}

    const std::shared_ptr<EntityBacking<dmw::Event>>& backing() const noexcept { return backing_; }

    dmw::Result<dmw::WaitableRegistration> register_with(dmw::WaitSet& wait_set) override {
        return register_backing(backing_, wait_set);
    }
    void mark_unregistered() override { backing_->set_registered(false); }
    std::shared_ptr<DispatchPin> pin_dispatch() override {
        return std::make_shared<TypedDispatchPin<dmw::Event>>(backing_->dispatch());
    }
    bool quiescent() const noexcept override { return backing_->quiescent(); }

    std::optional<dmw::EventInfo> take() {
        auto op = backing_->operation();
        dmw::EventInfo info{};
        if (!unwrap(op->take(info))) return std::nullopt;
        return info;
    }

    std::optional<dmw::EventInfo> take_with_pin(const std::shared_ptr<DispatchPin>& pin) {
        auto typed = std::dynamic_pointer_cast<TypedDispatchPin<dmw::Event>>(pin);
        if (!typed || !typed->lease.belongs_to(backing_.get())) {
            throw MiddlewareFailure(
                dmw::Error(dmw::ErrorCode::TypeMismatch, "Dispatch pin belongs to another event"));
        }
        if (!typed->lease) throw EntityClosed();
        dmw::EventInfo info{};
        if (!unwrap(typed->lease->take(info))) return std::nullopt;
        return info;
    }

    void retire_binding() {
        if (backing_->state() != EntityState::Closed) {
            throw MiddlewareFailure(
                dmw::Error(dmw::ErrorCode::Busy, "Event is not physically closed"));
        }
    }

private:
    std::shared_ptr<NativeContext> context_;
    std::shared_ptr<EntityBacking<dmw::Event>> backing_;
};

class NativeTimeJumpEvent final : public NativeWaitable {
public:
    explicit NativeTimeJumpEvent(std::shared_ptr<NativeNode> node)
    : context_(node->context()),
      backing_(context_->adopt(unwrap(node->backing()->operation()->create_time_jump_event()))) {}

    const std::shared_ptr<EntityBacking<dmw::TimeJumpEvent>>& backing() const noexcept {
        return backing_;
    }

    dmw::Result<dmw::WaitableRegistration> register_with(dmw::WaitSet& wait_set) override {
        return register_backing(backing_, wait_set);
    }
    void mark_unregistered() override { backing_->set_registered(false); }
    std::shared_ptr<DispatchPin> pin_dispatch() override {
        return std::make_shared<TypedDispatchPin<dmw::TimeJumpEvent>>(backing_->dispatch());
    }
    bool quiescent() const noexcept override { return backing_->quiescent(); }

    std::optional<dmw::TimeJumpInfo> take() {
        auto op = backing_->operation();
        dmw::TimeJumpInfo info{};
        if (!unwrap(op->take(info))) return std::nullopt;
        return info;
    }

    std::optional<dmw::TimeJumpInfo> take_with_pin(const std::shared_ptr<DispatchPin>& pin) {
        auto typed = std::dynamic_pointer_cast<TypedDispatchPin<dmw::TimeJumpEvent>>(pin);
        if (!typed || !typed->lease.belongs_to(backing_.get())) {
            throw MiddlewareFailure(dmw::Error(
                dmw::ErrorCode::TypeMismatch, "Dispatch pin belongs to another time jump event"));
        }
        if (!typed->lease) throw EntityClosed();
        dmw::TimeJumpInfo info{};
        if (!unwrap(typed->lease->take(info))) return std::nullopt;
        return info;
    }

    void retire_binding() {
        if (backing_->state() != EntityState::Closed) {
            throw MiddlewareFailure(
                dmw::Error(dmw::ErrorCode::Busy, "TimeJumpEvent is not physically closed"));
        }
    }

private:
    std::shared_ptr<NativeContext> context_;
    std::shared_ptr<EntityBacking<dmw::TimeJumpEvent>> backing_;
};

class NativeGuardCondition final : public NativeWaitable {
public:
    explicit NativeGuardCondition(std::shared_ptr<NativeContext> context)
    : context_(std::move(context)),
      backing_(context_->adopt(unwrap(context_->operation()->create_guard_condition()))) {}

    const std::shared_ptr<EntityBacking<dmw::GuardCondition>>& backing() const noexcept {
        return backing_;
    }

    dmw::Result<dmw::WaitableRegistration> register_with(dmw::WaitSet& wait_set) override {
        return register_backing(backing_, wait_set);
    }
    void mark_unregistered() override { backing_->set_registered(false); }
    std::shared_ptr<DispatchPin> pin_dispatch() override {
        return std::make_shared<TypedDispatchPin<dmw::GuardCondition>>(backing_->dispatch());
    }
    bool quiescent() const noexcept override { return backing_->quiescent(); }

    void trigger() { unwrap(backing_->operation()->trigger()); }

    void retire_binding() {
        if (backing_->state() != EntityState::Closed) {
            throw MiddlewareFailure(
                dmw::Error(dmw::ErrorCode::Busy, "GuardCondition is not physically closed"));
        }
    }

private:
    std::shared_ptr<NativeContext> context_;
    std::shared_ptr<EntityBacking<dmw::GuardCondition>> backing_;
};

}  // namespace dclpy

#endif  // DCLPY_EVENT_HPP_
