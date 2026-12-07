#ifndef DCLPY_RESPONSE_STORAGE_HPP_
#define DCLPY_RESPONSE_STORAGE_HPP_

#include <atomic>
#include <memory>

#include "owned_sample_budget.hpp"

namespace dclpy {
struct DclpyMessageBindingV1;

// One prepaid receive backing per outbound request. A loan keeps the original
// reservation alive across SendCommit/cancel and cannot be borrowed twice.
// Contains no Python reference and may retire on the native worker.
class ResponseStorage : public std::enable_shared_from_this<ResponseStorage> {
public:
    ResponseStorage(const DclpyMessageBindingV1* binding, std::shared_ptr<OwnedSampleBudget> budget,
                    std::uint64_t entity)
        : binding_(binding), budget_(std::move(budget)), entity_(entity),
          bytes_(OwnedSampleBudget::reserve(budget_, budget_->max_sample())) {}

    class Loan {
    public:
        explicit Loan(std::shared_ptr<ResponseStorage> owner) : owner_(std::move(owner)) {}
        ~Loan() noexcept { owner_->borrowed_.store(false, std::memory_order_release); }
        Loan(const Loan&) = delete;
        Loan& operator=(const Loan&) = delete;
        void validate(const DclpyMessageBindingV1* binding, const std::shared_ptr<OwnedSampleBudget>& budget,
                      std::uint64_t entity) const {
            if (owner_->entity_ != entity || owner_->binding_ != binding || owner_->budget_ != budget)
                throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::TypeMismatch, "Foreign response storage"));
        }
        void validate_scratch(const std::shared_ptr<OwnedSampleBudget>& budget,
                              std::uint64_t entity) const {
            if (owner_->entity_ != entity || owner_->budget_ != budget)
                throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::TypeMismatch, "Foreign receive scratch"));
        }
        void check_size(std::size_t bytes) const {
            if (bytes > owner_->bytes_.bytes()) {
                owner_->budget_->record_drop();
                throw MiddlewareFailure(dmw::Error(dmw::ErrorCode::ResourceExhausted, "Response exceeds prepaid sample limit"));
            }
        }
    private:
        std::shared_ptr<ResponseStorage> owner_;
    };

    std::shared_ptr<Loan> try_loan() {
        bool expected = false;
        if (!borrowed_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return {};
        try { return std::make_shared<Loan>(shared_from_this()); }
        catch (...) { borrowed_.store(false, std::memory_order_release); throw; }
    }
private:
    // Identity only: an idle byte reservation does not retain a Provider.
    // validate() never dereferences binding_, including after registry clear.
    const DclpyMessageBindingV1* const binding_;
    std::shared_ptr<OwnedSampleBudget> budget_;
    const std::uint64_t entity_;
    OwnedSampleBudget::Lease bytes_;
    std::atomic<bool> borrowed_{false};
};
} // namespace dclpy
#endif // DCLPY_RESPONSE_STORAGE_HPP_
