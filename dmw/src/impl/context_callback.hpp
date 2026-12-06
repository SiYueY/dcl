#ifndef DMW_IMPL__CONTEXT_CALLBACK_HPP_
#define DMW_IMPL__CONTEXT_CALLBACK_HPP_

namespace dmw::impl {
class Context;

// Native callbacks participate in the existing Context operation admission and
// counter. A null owner is allowed only before participant construction commits.
class ContextCallbackGuard {
public:
    explicit ContextCallbackGuard(Context *owner) noexcept;
    ~ContextCallbackGuard() noexcept;
    ContextCallbackGuard(const ContextCallbackGuard &) = delete;
    ContextCallbackGuard &operator=(const ContextCallbackGuard &) = delete;
    explicit operator bool() const noexcept { return admitted_; }

private:
    Context *owner_{nullptr};
    bool admitted_{false};
};
} // namespace dmw::impl
#endif // DMW_IMPL__CONTEXT_CALLBACK_HPP_
