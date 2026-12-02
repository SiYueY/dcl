#ifndef DMW_IMPL__NATIVE_TYPE_REGISTRY_COORDINATOR_HPP_
#define DMW_IMPL__NATIVE_TYPE_REGISTRY_COORDINATOR_HPP_

#include <cstdint>
#include <string>

#include <fastrtps/types/TypeIdentifier.h>
#include <fastrtps/types/TypeObject.h>

#include "dmw/result.hpp"

namespace dmw::impl {

/// Process-global statistics and limits observed from the controlled native
/// Fast DDS TypeObjectFactory preventive-admission gate (G-NR).
struct NativeTypeRegistryStats {
    std::uint64_t live_identifiers{0};
    std::uint64_t live_objects{0};
    std::uint64_t live_aliases{0};
    std::uint64_t live_bytes{0};
    std::uint64_t high_watermark_objects{0};
    std::uint64_t high_watermark_bytes{0};
    std::uint64_t rejected_budget{0};
    std::uint64_t rejected_conflict{0};
    std::uint64_t max_identifiers{0};
    std::uint64_t max_objects{0};
    std::uint64_t max_aliases{0};
    std::uint64_t max_bytes{0};
};

/// Process-wide coordinator for Fast DDS 2.x TypeObjectFactory preventive
/// admission (Extensions §4.18, G-NR).
///
/// Fails closed (ErrorCode::Unsupported) whenever the active libfastrtps does
/// not export the controlled preventive-admission hooks, ensuring untrusted
/// remote type ingress or TypeArchive native mutations never bypass global
/// hard limits.
class NativeTypeRegistryCoordinator {
public:
    static NativeTypeRegistryCoordinator& instance() noexcept;

    bool preventive_admission_available() const noexcept;

    Result<NativeTypeRegistryStats> stats() const;

    /// Configure process-wide hard limits (private / process-level authority,
    /// not a per-Context ContextOptions knob).
    Result<void> configure_budget(
        std::uint64_t max_objects, std::uint64_t max_bytes,
        std::uint64_t max_identifiers, std::uint64_t max_aliases);

    Result<void> admit_identifier(
        const std::string& type_name,
        const eprosima::fastrtps::types::TypeIdentifier& identifier);

    Result<void> admit_object(
        const std::string& type_name,
        const eprosima::fastrtps::types::TypeIdentifier& identifier,
        const eprosima::fastrtps::types::TypeObject& object);

    Result<void> admit_alias(
        const std::string& alias_name, const std::string& target_type);

    bool remote_discovery_enabled() const noexcept;
    Result<void> set_remote_discovery_enabled(bool enabled);

private:
    NativeTypeRegistryCoordinator() noexcept;
};

}  // namespace dmw::impl

#endif  // DMW_IMPL__NATIVE_TYPE_REGISTRY_COORDINATOR_HPP_
