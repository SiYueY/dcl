#ifndef DMW_EXTENSION_DIAGNOSTICS_HPP_
#define DMW_EXTENSION_DIAGNOSTICS_HPP_

#include <cstdint>

namespace dmw {

struct ExtensionDiagnostics {
    std::uint64_t type_registry_entries{0};
    std::uint64_t type_registry_high_watermark{0};
    std::uint64_t type_resolution_inflight{0};
    std::uint64_t type_resolution_success{0};
    std::uint64_t type_resolution_timeout{0};
    std::uint64_t type_resolution_failure{0};
    std::uint64_t type_conflict_count{0};

    std::uint64_t type_archive_export_bytes{0};
    std::uint64_t type_archive_import_bytes{0};
    std::uint64_t type_archive_reject_count{0};

    std::uint64_t generic_payload_bytes_current{0};
    std::uint64_t generic_payload_bytes_high_watermark{0};
    std::uint64_t generic_payload_allocation_failures{0};
    std::uint64_t generic_key_bytes_current{0};
    std::uint64_t generic_key_bytes_high_watermark{0};
    std::uint64_t generic_key_allocation_failures{0};
    std::uint64_t generic_samples_taken{0};
    std::uint64_t generic_samples_written{0};

    std::uint64_t metric_series_count{0};
    std::uint64_t metric_series_high_watermark{0};
    std::uint64_t statistics_samples_received{0};
    std::uint64_t statistics_samples_dropped{0};
    std::uint64_t statistics_unmapped_samples{0};
    std::uint64_t statistics_unsupported_queries{0};
};

}  // namespace dmw

#endif  // DMW_EXTENSION_DIAGNOSTICS_HPP_
