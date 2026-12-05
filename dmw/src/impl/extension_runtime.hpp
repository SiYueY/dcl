#ifndef DMW_IMPL__EXTENSION_RUNTIME_HPP_
#define DMW_IMPL__EXTENSION_RUNTIME_HPP_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>

#include "dmw/deployment_options.hpp"
#include "dmw/extension_diagnostics.hpp"
#include "dmw/extension_resource_policy.hpp"
#include "dmw/result.hpp"

namespace dmw::impl {

Result<void> validate_extension_resource_policy(const ExtensionResourcePolicy& policy);

class BudgetPool {
public:
    BudgetPool(std::size_t max_single, std::size_t max_total) noexcept
    : max_single_(max_single), max_total_(max_total) {}

    struct Stats {
        std::uint64_t current{0};
        std::uint64_t high_watermark{0};
        std::uint64_t allocation_failures{0};
    };

    class Lease {
    public:
        Lease() noexcept = default;
        Lease(std::shared_ptr<BudgetPool> pool, std::size_t bytes) noexcept
        : pool_(std::move(pool)), bytes_(bytes) {}
        ~Lease() noexcept { release(); }

        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;

        Lease(Lease&& other) noexcept : pool_(std::move(other.pool_)), bytes_(other.bytes_) {
            other.bytes_ = 0;
        }
        Lease& operator=(Lease&& other) noexcept {
            if (this != &other) {
                release();
                pool_ = std::move(other.pool_);
                bytes_ = other.bytes_;
                other.bytes_ = 0;
            }
            return *this;
        }

        void release() noexcept {
            if (pool_ && bytes_ > 0) {
                pool_->release(bytes_);
            }
            pool_.reset();
            bytes_ = 0;
        }

        std::size_t bytes() const noexcept { return bytes_; }

    private:
        std::shared_ptr<BudgetPool> pool_;
        std::size_t bytes_{0};
    };

    static Result<Lease> reserve(const std::shared_ptr<BudgetPool>& pool, std::size_t bytes);

    std::size_t max_single() const noexcept { return max_single_; }
    std::size_t max_total() const noexcept { return max_total_; }

    Stats stats() const noexcept;

private:
    void release(std::size_t bytes) noexcept;

    const std::size_t max_single_;
    const std::size_t max_total_;
    mutable std::mutex mutex_;
    std::uint64_t current_{0};
    std::uint64_t high_watermark_{0};
    std::uint64_t failures_{0};
};

class ExtensionRuntime {
public:
    explicit ExtensionRuntime(
        const ExtensionResourcePolicy& policy, const NativeResourceLimits& limits = {});

    const ExtensionResourcePolicy& policy() const noexcept { return policy_; }

    const std::shared_ptr<BudgetPool>& payload_pool() const noexcept { return payload_pool_; }
    const std::shared_ptr<BudgetPool>& key_pool() const noexcept { return key_pool_; }
    const std::shared_ptr<BudgetPool>& dynamic_value_pool() const noexcept {
        return dynamic_value_pool_;
    }
    const std::shared_ptr<BudgetPool>& schema_cache_pool() const noexcept {
        return schema_cache_pool_;
    }
    const std::shared_ptr<BudgetPool>& descriptor_pool() const noexcept { return descriptor_pool_; }
    const std::shared_ptr<BudgetPool>& archive_pool() const noexcept { return archive_pool_; }

    void note_registry_entries(std::uint64_t current) noexcept;
    void note_resolution_inflight(std::int64_t delta) noexcept;
    void note_resolution_success() noexcept;
    void note_resolution_timeout() noexcept;
    void note_resolution_failure() noexcept;
    void note_type_conflict() noexcept;
    void note_archive_export_bytes(std::uint64_t bytes) noexcept;
    void note_archive_import_bytes(std::uint64_t bytes) noexcept;
    void note_archive_reject() noexcept;
    void note_generic_sample_taken() noexcept;
    void note_generic_sample_written() noexcept;
    void note_metric_series_count(std::uint64_t current) noexcept;
    void note_statistics_sample_received() noexcept;
    void note_statistics_sample_dropped() noexcept;
    void note_statistics_unmapped_sample() noexcept;
    void note_statistics_unsupported_query() noexcept;

    ExtensionDiagnostics snapshot() const noexcept;

private:
    ExtensionResourcePolicy policy_;
    std::shared_ptr<BudgetPool> payload_pool_;
    std::shared_ptr<BudgetPool> key_pool_;
    std::shared_ptr<BudgetPool> dynamic_value_pool_;
    std::shared_ptr<BudgetPool> schema_cache_pool_;
    std::shared_ptr<BudgetPool> descriptor_pool_;
    std::shared_ptr<BudgetPool> archive_pool_;

    mutable std::mutex diag_mutex_;
    ExtensionDiagnostics diag_{};
};

}  // namespace dmw::impl

#endif  // DMW_IMPL__EXTENSION_RUNTIME_HPP_
