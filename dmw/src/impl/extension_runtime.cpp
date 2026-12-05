#include "impl/extension_runtime.hpp"

#include <algorithm>
#include <limits>

#include "dmw/error.hpp"

namespace dmw::impl {

Result<void> validate_extension_resource_policy(const ExtensionResourcePolicy& p) {
    if (p.max_type_registry_entries == 0 || p.max_type_resolution_inflight == 0 ||
        p.max_type_resolution_waiters == 0 || p.max_type_dependencies_per_root == 0 ||
        p.max_type_identifier_bytes == 0 || p.max_type_object_bytes == 0 ||
        p.max_type_archive_entries == 0 || p.max_type_archive_bytes == 0 ||
        p.max_schema_bytes == 0 || p.max_schema_cache_bytes == 0 ||
        p.max_generic_payload_bytes == 0 || p.max_generic_key_bytes == 0 ||
        p.generic_payload_pool_bytes == 0 || p.max_live_generic_key_bytes == 0 ||
        p.max_dynamic_value_depth == 0 || p.max_dynamic_sequence_elements == 0 ||
        p.max_dynamic_value_bytes == 0 || p.max_live_archive_bytes == 0 ||
        p.max_live_dynamic_value_bytes == 0 || p.max_live_type_descriptor_bytes == 0) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument, "All ExtensionResourcePolicy limits must be positive"));
    }
    if (p.max_generic_payload_bytes > p.generic_payload_pool_bytes) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "max_generic_payload_bytes exceeds generic_payload_pool_bytes"));
    }
    if (p.max_generic_key_bytes > p.max_live_generic_key_bytes) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "max_generic_key_bytes exceeds max_live_generic_key_bytes"));
    }
    if (p.max_schema_bytes > p.max_schema_cache_bytes) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument, "max_schema_bytes exceeds max_schema_cache_bytes"));
    }
    if (p.max_dynamic_value_bytes > p.max_live_dynamic_value_bytes) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "max_dynamic_value_bytes exceeds max_live_dynamic_value_bytes"));
    }
    if (p.max_type_archive_bytes > p.max_live_archive_bytes) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument, "max_type_archive_bytes exceeds max_live_archive_bytes"));
    }
    if (p.max_type_object_bytes > p.max_live_type_descriptor_bytes) {
        return Result<void>::failure(Error(
            ErrorCode::InvalidArgument,
            "max_type_object_bytes exceeds max_live_type_descriptor_bytes"));
    }
    return Result<void>::success();
}

Result<BudgetPool::Lease> BudgetPool::reserve(
    const std::shared_ptr<BudgetPool>& pool, std::size_t bytes) {
    if (!pool) {
        return Result<Lease>::success(Lease{});
    }
    std::lock_guard<std::mutex> lock(pool->mutex_);
    if (bytes > pool->max_single_) {
        ++pool->failures_;
        return Result<Lease>::failure(
            Error(ErrorCode::ResourceExhausted, "Single object exceeds extension resource limit"));
    }
    const std::uint64_t add = static_cast<std::uint64_t>(bytes);
    if (add > static_cast<std::uint64_t>(pool->max_total_) - pool->current_) {
        ++pool->failures_;
        return Result<Lease>::failure(
            Error(ErrorCode::ResourceExhausted, "Aggregate extension resource pool exhausted"));
    }
    pool->current_ += add;
    if (pool->current_ > pool->high_watermark_) {
        pool->high_watermark_ = pool->current_;
    }
    return Result<Lease>::success(Lease(pool, bytes));
}

void BudgetPool::release(std::size_t bytes) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t sub = static_cast<std::uint64_t>(bytes);
    current_ = (sub >= current_) ? 0 : (current_ - sub);
}

BudgetPool::Stats BudgetPool::stats() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return Stats{current_, high_watermark_, failures_};
}

ExtensionRuntime::ExtensionRuntime(
    const ExtensionResourcePolicy& policy, const NativeResourceLimits& limits)
: policy_(policy),
  payload_pool_(std::make_shared<BudgetPool>(
      limits.max_serialized_bytes, limits.max_live_serialized_payload_bytes)),
  key_pool_(std::make_shared<BudgetPool>(
      policy.max_generic_key_bytes, policy.max_live_generic_key_bytes)),
  dynamic_value_pool_(std::make_shared<BudgetPool>(
      policy.max_dynamic_value_bytes, policy.max_live_dynamic_value_bytes)),
  schema_cache_pool_(
      std::make_shared<BudgetPool>(policy.max_schema_bytes, policy.max_schema_cache_bytes)),
  descriptor_pool_(std::make_shared<BudgetPool>(
      policy.max_type_object_bytes, policy.max_live_type_descriptor_bytes)),
  archive_pool_(
      std::make_shared<BudgetPool>(policy.max_type_archive_bytes, policy.max_live_archive_bytes)) {}

void ExtensionRuntime::note_registry_entries(std::uint64_t current) noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    diag_.type_registry_entries = current;
    diag_.type_registry_high_watermark = std::max(diag_.type_registry_high_watermark, current);
}

void ExtensionRuntime::note_resolution_inflight(std::int64_t delta) noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    if (delta >= 0) {
        diag_.type_resolution_inflight += static_cast<std::uint64_t>(delta);
    } else {
        const auto dec = static_cast<std::uint64_t>(-delta);
        diag_.type_resolution_inflight =
            (dec >= diag_.type_resolution_inflight) ? 0 : (diag_.type_resolution_inflight - dec);
    }
}

void ExtensionRuntime::note_resolution_success() noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    ++diag_.type_resolution_success;
}

void ExtensionRuntime::note_resolution_timeout() noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    ++diag_.type_resolution_timeout;
}

void ExtensionRuntime::note_resolution_failure() noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    ++diag_.type_resolution_failure;
}

void ExtensionRuntime::note_type_conflict() noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    ++diag_.type_conflict_count;
}

void ExtensionRuntime::note_archive_export_bytes(std::uint64_t bytes) noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    diag_.type_archive_export_bytes += bytes;
}

void ExtensionRuntime::note_archive_import_bytes(std::uint64_t bytes) noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    diag_.type_archive_import_bytes += bytes;
}

void ExtensionRuntime::note_archive_reject() noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    ++diag_.type_archive_reject_count;
}

void ExtensionRuntime::note_generic_sample_taken() noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    ++diag_.generic_samples_taken;
}

void ExtensionRuntime::note_generic_sample_written() noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    ++diag_.generic_samples_written;
}

void ExtensionRuntime::note_metric_series_count(std::uint64_t current) noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    diag_.metric_series_count = current;
    diag_.metric_series_high_watermark = std::max(diag_.metric_series_high_watermark, current);
}

void ExtensionRuntime::note_statistics_sample_received() noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    ++diag_.statistics_samples_received;
}

void ExtensionRuntime::note_statistics_sample_dropped() noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    ++diag_.statistics_samples_dropped;
}

void ExtensionRuntime::note_statistics_unmapped_sample() noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    ++diag_.statistics_unmapped_samples;
}

void ExtensionRuntime::note_statistics_unsupported_query() noexcept {
    std::lock_guard<std::mutex> lock(diag_mutex_);
    ++diag_.statistics_unsupported_queries;
}

ExtensionDiagnostics ExtensionRuntime::snapshot() const noexcept {
    ExtensionDiagnostics out;
    {
        std::lock_guard<std::mutex> lock(diag_mutex_);
        out = diag_;
    }
    const auto pstats = payload_pool_->stats();
    out.generic_payload_bytes_current = pstats.current;
    out.generic_payload_bytes_high_watermark = pstats.high_watermark;
    out.generic_payload_allocation_failures = pstats.allocation_failures;
    const auto kstats = key_pool_->stats();
    out.generic_key_bytes_current = kstats.current;
    out.generic_key_bytes_high_watermark = kstats.high_watermark;
    out.generic_key_allocation_failures = kstats.allocation_failures;
    return out;
}

}  // namespace dmw::impl
