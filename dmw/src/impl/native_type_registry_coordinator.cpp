#include "impl/native_type_registry_coordinator.hpp"

#include <cstring>
#include <dlfcn.h>

#include "dmw/error.hpp"

namespace dmw::impl {

namespace {

template <typename Fn>
Fn load_symbol(const char* name) noexcept {
    Fn fn = nullptr;
    void* raw = dlsym(RTLD_DEFAULT, name);
    if (raw != nullptr) {
        std::memcpy(&fn, &raw, sizeof(fn));
    }
    return fn;
}

using StatsFn = bool (*)(void*) noexcept;
using ConfigureFn = bool (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t) noexcept;
using AdmitIdFn = bool (*)(const char*, const void*, std::uint32_t*) noexcept;
using AdmitObjFn = bool (*)(const char*, const void*, const void*, std::uint32_t*) noexcept;
using AdmitAliasFn = bool (*)(const char*, const char*, std::uint32_t*) noexcept;
using SetRemoteFn = void (*)(bool) noexcept;
using GetRemoteFn = bool (*)() noexcept;

struct GateSymbols {
    StatsFn stats{nullptr};
    ConfigureFn configure{nullptr};
    AdmitIdFn admit_id{nullptr};
    AdmitObjFn admit_obj{nullptr};
    AdmitAliasFn admit_alias{nullptr};
    SetRemoteFn set_remote{nullptr};
    GetRemoteFn get_remote{nullptr};
    bool ready{false};

    GateSymbols() noexcept {
        stats = load_symbol<StatsFn>("dcl_fastdds_type_registry_stats_v1");
        configure = load_symbol<ConfigureFn>("dcl_fastdds_type_registry_configure_v1");
        admit_id = load_symbol<AdmitIdFn>("dcl_fastdds_type_registry_admit_identifier_v1");
        admit_obj = load_symbol<AdmitObjFn>("dcl_fastdds_type_registry_admit_object_v1");
        admit_alias = load_symbol<AdmitAliasFn>("dcl_fastdds_type_registry_admit_alias_v1");
        set_remote =
            load_symbol<SetRemoteFn>("dcl_fastdds_type_registry_set_remote_discovery_enabled_v1");
        get_remote =
            load_symbol<GetRemoteFn>("dcl_fastdds_type_registry_remote_discovery_enabled_v1");
        ready = stats && configure && admit_id && admit_obj && admit_alias && set_remote &&
                get_remote;
    }
};

const GateSymbols& gate_symbols() noexcept {
    static const GateSymbols symbols;
    return symbols;
}

Result<void> map_admit_status(bool ok, std::uint32_t status) {
    if (ok && status == 0) return Result<void>::success();
    switch (status) {
        case 1:
            return Result<void>::failure(Error(
                ErrorCode::ResourceExhausted,
                "Process-global native TypeObjectFactory budget exhausted"));
        case 2:
            return Result<void>::failure(Error(
                ErrorCode::InvalidState,
                "Conflicting native TypeObjectFactory registration rejected before mutation"));
        case 3:
            return Result<void>::failure(Error(
                ErrorCode::InvalidArgument, "Invalid native TypeObjectFactory registration input"));
        default:
            return Result<void>::failure(
                Error(ErrorCode::DDSError, "Native TypeObjectFactory admission failed"));
    }
}

}  // namespace

NativeTypeRegistryCoordinator::NativeTypeRegistryCoordinator() noexcept = default;

NativeTypeRegistryCoordinator& NativeTypeRegistryCoordinator::instance() noexcept {
    static NativeTypeRegistryCoordinator coordinator;
    return coordinator;
}

bool NativeTypeRegistryCoordinator::preventive_admission_available() const noexcept {
    return gate_symbols().ready;
}

Result<NativeTypeRegistryStats> NativeTypeRegistryCoordinator::stats() const {
    const auto& sym = gate_symbols();
    if (!sym.ready) {
        return Result<NativeTypeRegistryStats>::failure(Error(
            ErrorCode::Unsupported,
            "Controlled native TypeObjectFactory preventive admission is unavailable"));
    }
    NativeTypeRegistryStats out{};
    if (!sym.stats(&out)) {
        return Result<NativeTypeRegistryStats>::failure(
            Error(ErrorCode::DDSError, "Failed to query native TypeObjectFactory stats"));
    }
    return Result<NativeTypeRegistryStats>::success(out);
}

Result<void> NativeTypeRegistryCoordinator::configure_budget(
    std::uint64_t max_objects, std::uint64_t max_bytes, std::uint64_t max_identifiers,
    std::uint64_t max_aliases) {
    const auto& sym = gate_symbols();
    if (!sym.ready) {
        return Result<void>::failure(Error(
            ErrorCode::Unsupported,
            "Controlled native TypeObjectFactory preventive admission is unavailable"));
    }
    if (!sym.configure(max_objects, max_bytes, max_identifiers, max_aliases)) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Native TypeObjectFactory limits must be positive"));
    }
    return Result<void>::success();
}

Result<void> NativeTypeRegistryCoordinator::admit_identifier(
    const std::string& type_name, const eprosima::fastrtps::types::TypeIdentifier& identifier) {
    const auto& sym = gate_symbols();
    if (!sym.ready) {
        return Result<void>::failure(Error(
            ErrorCode::Unsupported,
            "Controlled native TypeObjectFactory preventive admission is unavailable"));
    }
    if (type_name.empty()) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Type name must not be empty"));
    }
    std::uint32_t status = 3;
    const bool ok = sym.admit_id(type_name.c_str(), &identifier, &status);
    return map_admit_status(ok, status);
}

Result<void> NativeTypeRegistryCoordinator::admit_object(
    const std::string& type_name, const eprosima::fastrtps::types::TypeIdentifier& identifier,
    const eprosima::fastrtps::types::TypeObject& object) {
    const auto& sym = gate_symbols();
    if (!sym.ready) {
        return Result<void>::failure(Error(
            ErrorCode::Unsupported,
            "Controlled native TypeObjectFactory preventive admission is unavailable"));
    }
    if (type_name.empty()) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Type name must not be empty"));
    }
    std::uint32_t status = 3;
    const bool ok = sym.admit_obj(type_name.c_str(), &identifier, &object, &status);
    return map_admit_status(ok, status);
}

Result<void> NativeTypeRegistryCoordinator::admit_alias(
    const std::string& alias_name, const std::string& target_type) {
    const auto& sym = gate_symbols();
    if (!sym.ready) {
        return Result<void>::failure(Error(
            ErrorCode::Unsupported,
            "Controlled native TypeObjectFactory preventive admission is unavailable"));
    }
    if (alias_name.empty() || target_type.empty()) {
        return Result<void>::failure(
            Error(ErrorCode::InvalidArgument, "Alias name and target type must not be empty"));
    }
    std::uint32_t status = 3;
    const bool ok = sym.admit_alias(alias_name.c_str(), target_type.c_str(), &status);
    return map_admit_status(ok, status);
}

bool NativeTypeRegistryCoordinator::remote_discovery_enabled() const noexcept {
    const auto& sym = gate_symbols();
    return sym.ready ? sym.get_remote() : false;
}

Result<void> NativeTypeRegistryCoordinator::set_remote_discovery_enabled(bool enabled) {
    const auto& sym = gate_symbols();
    if (!sym.ready) {
        return Result<void>::failure(Error(
            ErrorCode::Unsupported,
            "Controlled native TypeObjectFactory preventive admission is unavailable"));
    }
    sym.set_remote(enabled);
    return Result<void>::success();
}

}  // namespace dmw::impl
