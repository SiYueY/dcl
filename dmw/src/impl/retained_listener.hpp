#ifndef DMW_IMPL__RETAINED_LISTENER_HPP_
#define DMW_IMPL__RETAINED_LISTENER_HPP_

namespace dmw::impl {

/// Intrusive ownership bookkeeping allocated with each native listener,
/// before it can be installed. Fault transfer never allocates or destroys it.
class RetainedListener {
public:
    RetainedListener() noexcept = default;
    RetainedListener(const RetainedListener&) = delete;
    RetainedListener& operator=(const RetainedListener&) = delete;

protected:
    ~RetainedListener() = default;

private:
    friend class ProcessLifetime;
    RetainedListener* next_{nullptr};
};

}  // namespace dmw::impl

#endif  // DMW_IMPL__RETAINED_LISTENER_HPP_
