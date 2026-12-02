#ifndef DMW_EXTENSION_RESOURCE_POLICY_HPP_
#define DMW_EXTENSION_RESOURCE_POLICY_HPP_

#include <cstddef>

namespace dmw {

struct ExtensionResourcePolicy {
    std::size_t max_type_registry_entries{4096};
    std::size_t max_type_resolution_inflight{64};
    std::size_t max_type_resolution_waiters{256};
    std::size_t max_type_dependencies_per_root{1024};
    std::size_t max_type_identifier_bytes{4096};
    std::size_t max_type_object_bytes{1048576};
    std::size_t max_type_archive_entries{1024};
    std::size_t max_type_archive_bytes{16777216};
    std::size_t max_schema_bytes{1048576};
    std::size_t max_schema_cache_bytes{16777216};
    std::size_t max_generic_payload_bytes{16777216};
    std::size_t max_generic_key_bytes{65536};
    std::size_t generic_payload_pool_bytes{134217728};
    std::size_t max_live_generic_key_bytes{16777216};
    std::size_t max_dynamic_value_depth{64};
    std::size_t max_dynamic_sequence_elements{1048576};
    std::size_t max_dynamic_value_bytes{33554432};
    std::size_t max_live_archive_bytes{67108864};
    std::size_t max_live_dynamic_value_bytes{134217728};
    std::size_t max_live_type_descriptor_bytes{67108864};
};

}  // namespace dmw

#endif  // DMW_EXTENSION_RESOURCE_POLICY_HPP_
