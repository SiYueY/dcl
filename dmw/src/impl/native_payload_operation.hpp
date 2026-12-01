#ifndef DMW_IMPL_NATIVE_PAYLOAD_OPERATION_HPP_
#define DMW_IMPL_NATIVE_PAYLOAD_OPERATION_HPP_

#include <new>

namespace dmw::impl {

/// The native pool callback cannot throw. A synchronous native call can retain
/// its precise failure on the caller's stack and rethrow bad_alloc after DDS
/// returns its pre-commit failure. Nested internal operations have independent
/// outcomes; an unrelated metadata rejection must not taint a business write.
class NativePayloadOperation {
public:
    enum class Failure { None, Quota, Allocation };

    NativePayloadOperation() noexcept : previous_(current_) { current_ = this; }
    ~NativePayloadOperation() noexcept { current_ = previous_; }
    NativePayloadOperation(const NativePayloadOperation&) = delete;
    NativePayloadOperation& operator=(const NativePayloadOperation&) = delete;

    Failure failure() const noexcept { return failure_; }
    void rethrow_allocation() const {
        if (failure_ == Failure::Allocation) throw std::bad_alloc();
    }

    static void record(Failure failure) noexcept {
        if (current_ && current_->failure_ != Failure::Allocation) current_->failure_ = failure;
    }

private:
    static inline thread_local NativePayloadOperation* current_{nullptr};
    NativePayloadOperation* const previous_;
    Failure failure_{Failure::None};
};

}  // namespace dmw::impl

#endif  // DMW_IMPL_NATIVE_PAYLOAD_OPERATION_HPP_
