# DCL 1.0.0 Release Qualification & Conformance Summary

- **Version**: `1.0.0` (`libdmw.so.1.0.0`, `libdclcpp.so.1.0.0` + 7 `dclcpp::*_dcl` C++ providers, `dclpy 1.0.0` ABI V1 + 19 canonical `.pyi` stubs + 7 Python providers, `dcl-cli 1.0.0`)
- **Authoritative Design**: [Notion DCL](https://app.notion.com/p/41cda2b2a80f81e69befd347f7ade4f3) | [01 · Plan](https://app.notion.com/p/426da2b2a80f815a898adf193c167fa6) | [00 · Status](https://app.notion.com/p/41cda2b2a80f81318a3ce1995f1c3ec9)
- **Verification Scope**: **x86_64 Humble (`2.6.12`) & Jazzy (`2.14.7`)** implementation conformance & contract closure verified; external `arm64`, field Fast DDS `2.6.9` wire peer, and user `G-API` Final Baseline Sign-off remain explicitly open (see §7).
- **Reproducible Verification Runner**: `./scripts/verify_contract_closure.sh --distro {humble|jazzy}` and `.github/workflows/ci.yml` (static boundary & 191-symbol stub parity CI).

## 1. Engineering Gate Status Matrix

| Gate | Status | Evidence Summary |
| --- | --- | --- |
| **G-DX** | **CLOSED** | Approved public API freeze & dual-distro prototypes (`00 §4`) |
| **G-TA** | **VERIFIED** | Format 1.0 deterministic canonical TypeArchive (`DclArchOuter` SHA-256 `3884e36d304e0d79f5c5439ec52b32021af313b582d55137d95c4fbe72d157e5`), SCC/annotations/malicious preflight rejections, bit-exact Humble (`2.6.12`) ↔ Jazzy (`2.14.7`) cold restore (`s4-04-extended.log`) |
| **G-NR** | **VERIFIED (x86_64)** | Preventive native admission guards before native mutation across controlled Fast DDS `2.6.12` & `2.14.7` SDKs; 10/10 ASan+UBSan+LSan PASS and 10/10 core DMW TSan suites zero-suppression PASS (`dmw_native_type_registry_test`, `s4-05-native-sanitizers.log`; see §7.1 for upstream Fast DDS `2.6.12` `get_publication_matched_status` TSan note) |
| **G-NATIVE** | **VERIFIED (x86_64) / PENDING (arm64 & field 2.6.9)** | Controlled Fast DDS `2.6.12` & `2.14.7` SDKs, keyed native receive safety, bounded payload pools, 10/10 ASan+UBSan+LSan PASS, 10/10 core zero-suppression TSan PASS (`s4-05-native-sanitizers.log`). Native `arm64` & external field `2.6.9` peer remain pending (§7.2) |
| **G-MCAP** | **VERIFIED** | Standard MCAP 0.1 codec (zero private opcodes, full DataEnd/Attachment/Summary CRC32 verified against official `mcap==1.3.0`), `dcl.channel_kind=keyed_data_observation` v1 companion correlation, atomic queue/rotation/no-replace publish, TOCTOU inode pinning, missing/duplicate/orphan/out-of-order/profile-mismatch rejections, lifecycle skip exit 8 (`s3-11-12-acceptance-{humble,jazzy}.log`, `s4-04-extended.log`) |
| **G-API** | **IMPLEMENTATION CONFORMANT — PENDING USER FINAL SIGN-OFF** | Following post-`da02a99` Client Library Contract Closure (C1–C8), all P0/P1 public API gaps in DCLCPP & DCLPY have been closed and verified against the frozen API oracles (`dclcpp.contract_closure`, `dclcpp.install_consumer`, `test_contract_closure.py` 191/191 `__all__` + 18-submodule `.pyi` parity). Final Baseline Approval requires user sign-off |
| **G-REL** | **QUALIFIED (x86_64) / PENDING EXTERNAL TARGETS & USER SIGN-OFF** | Implementation & x86_64 Humble/Jazzy qualification closed with 0 known P0/P1 contract gaps; final production release remains gated by §7 external items |

## 2. Client Library Contract Closure Audit (Post-`da02a99` C1–C8)

An authoritative code-vs-design review of `da02a99` identified real P0/P1 contract gaps that made earlier `44/44` / `P0/P1 = 0` claims premature. Every identified gap has since been closed and verified on both Humble and Jazzy:

1. **DCLCPP Official ROSIDL Providers & Zero-Leak Packaging (P0)**: Added `dclcpp/tools/generate_cpp_providers.py` and `DCLCPP_BUILD_STANDARD_PROVIDERS=ON` generating and installing 7 official C++ providers (`dclcpp::{builtin_interfaces,unique_identifier_msgs,action_msgs,std_msgs,std_srvs,example_interfaces,rcl_interfaces}_dcl`) with zero Fast DDS/Fast CDR includes in public headers and canonical `DCLSCHEMA1` SHA-256 registration. Upgraded `dclcpp/tests/package_consumer` to link and exercise installed providers end-to-end.
2. **DCLCPP Real `AsyncParametersClient` & Automatic Node Parameter Services/Events (P0/P1)**: Replaced the stubbed `AsyncParametersClient` with 6 real typed ROS 2 service clients + shared-deadline `wait_for_service()`, and wired `NodeOptions::enable_parameter_services` (6 services) and `enable_parameter_events` (`/parameter_events` publisher) automatically in `RuntimeMode::ROS2` via a `dlopen`-backed runtime hook so `libdclcpp.so.1.0.0` `DT_NEEDED` still contains zero Fast DDS/Fast CDR/`rclcpp` dependencies.
3. **DCLCPP Parameter `MutationCoordinator` & `Application` Contracts (P1)**: Added per-Node mutation admission guard (`Busy` on concurrent cross-thread mutation, `InvalidState` on recursive mutation inside `on_set`/`post_set`), fixed `init(argc, argv)` `ROS_DOMAIN_ID` parsing once, rejected ambiguous `options.runtime.arguments` + `argc > 1`, created the default `SingleThreadedExecutor` immediately in `init()`, and auto-attached `create_node()` nodes to it.
4. **DCLPY Frozen 191-Symbol Public API & 19 Canonical `.pyi` Stubs (P0/P1)**: Updated `dclpy/pyproject.toml` to `1.0.0`; implemented top-level `init`/`create_node`/`ok`/`spin`/`spin_once`/`spin_until_future_complete`/`shutdown`; implemented `Context.create_node()`, `Context.resource_usage()` (13 `ResourceKind` counters, surfaced in `dcl doctor`), `DeploymentOptions`/`NativeResourceLimits`/`ResourcePolicy`; fixed `Node.set_parameters()`/`set_parameters_atomically()` to return `SetParameterResult` with `on_set`/`post_set` callbacks, per-Node `MutationCoordinator` (`BusyError`/`InvalidStateError`), and automatic ROS 2 parameter services & `/parameter_events`; added frozen `Qos` + `check_qos_compatibility`, `Publisher`/`Subscription` `actual_qos`/`matched_*`/`create_event`/`wait_for_all_acked`/`assert_liveliness`, `Event`/`GuardCondition`/`TimeJumpEvent`/`Logger`; synced all 19 canonical `.pyi` files (`__init__.pyi` + 18 submodules) verified by `test_frozen_pyi_exact_all_and_submodule_parity`.
5. **DMW Type Registry Observation Diagnostics (P1)**: Replaced silent `catch (...) {}` and silent capacity drops in `dmw/src/impl/type_registry.cpp` with `runtime_->note_resolution_failure()` and diagnostic stderr reporting.

## 3. Layer Boundary & Zero-Leak Audit

- `dmw/include/dmw/*.hpp` (55 public headers): 0 `#include` of `fastdds/`, `fastrtps/`, `fastcdr/`, `rclcpp/`, or `rcl/`. Fast DDS binding isolated to `dmw::fastdds_binding` (`include/dmw/fastdds/`).
- `dclcpp/include/dclcpp/*.hpp` (25 public headers) and installed `<pkg>_dcl/**/*.hpp` provider headers: 0 Fast DDS / Fast CDR / `rclcpp` / `rosidl_typesupport_fastrtps` includes. `readelf -d libdclcpp.so.1.0.0` confirms `SONAME=libdclcpp.so.1` and `DT_NEEDED` contains ONLY `libdmw.so.1` plus standard C/C++ runtime libraries.
- `dclpy`: `include/dclpy/interface_binding.h` (`DCLPY_INTERFACE_BINDING_ABI = 1`, `measure_sample`, `schema_digest`), `py.typed` + 19 canonical `.pyi` stubs installed, `build_info()["dclpy_version"] == "1.0.0"`, `pyproject.toml` version `1.0.0`, 7 standard ROSIDL provider packages installed with `format_major=1` and 64-hex SHA-256 `schema_digest`.
- `dcltool` (`dcl_cli`): AST audit proves 0 imports of `_dclpy`, `dmw`, `fastdds`, `fastrtps`, `rclpy`, or `rclcpp`, and 0 accesses to `._native`.

## 4. Reproducible Build & Verification Matrix (x86_64)

| Item | Humble Line (`dcl:humble`) | Jazzy Line (`dcl:jazzy`) |
| --- | --- | --- |
| OS / Arch | Ubuntu 22.04.5 LTS (`x86_64`) | Ubuntu 24.04.4 LTS (`x86_64`) |
| Compiler / CMake | GCC 11.4.0 / CMake 3.22.1 | GCC 13.3.0 / CMake 3.28.3 |
| Python / pybind11 | CPython 3.10.12 / pybind11 2.9.1 | CPython 3.12.3 / pybind11 2.11.1 |
| Controlled Fast DDS / Fast CDR | `2.6.12` / `1.0.29` | `2.14.7` / `2.2.7` |
| `libdmw.so.1.0.0` | `SONAME=libdmw.so.1`, **97/97 full CTest** + C5 targeted **2/2 PASS** | `SONAME=libdmw.so.1`, **97/97 full CTest** + C5 targeted **2/2 PASS** |
| `libdclcpp.so.1.0.0` + 7 C++ providers | `SONAME=libdclcpp.so.1`, **8/8 CTest PASS** (incl. upgraded `install_consumer` & `contract_closure`) | `SONAME=libdclcpp.so.1`, **8/8 CTest PASS** (incl. upgraded `install_consumer` & `contract_closure`) |
| `dclpy 1.0.0` + 19 `.pyi` + 7 Python providers | **2/2 CTest + 63/63 pytest PASS** (191/191 `__all__` oracle) | **2/2 CTest + 63/63 pytest PASS** (191/191 `__all__` oracle) |
| `dcltool` (`dcl` CLI + MCAP/G-MCAP) | **13/13 pytest PASS** (incl. `mcap==1.3.0` cross-check & `doctor resource_usage`) | **13/13 pytest PASS** (incl. `mcap==1.3.0` cross-check & `doctor resource_usage`) |

## 5. Cross-Container UDPv4 ROS 2 Interop Matrix

Executed across isolated Docker containers over a dedicated bridge network (`FASTDDS_BUILTIN_TRANSPORTS=UDPv4`, separate IPC/network namespaces — zero SHM):

| DCL Build × ROS 2 Peer | Topic Bi-dir | Service Bi-dir | Action + Feedback | Remote Param CLI | TimeSource | Graph Association |
| --- | --- | --- | --- | --- | --- | --- |
| `dcl:humble` × `ros:humble` | PASS | PASS (`42`/`42`) | PASS (`[0,1,1,2,3,5]`, 4 fb) | PASS (`get`/`set`) | PASS | Full (`/s4_ros_peer`) |
| `dcl:jazzy` × `ros:jazzy` | PASS | PASS (`42`/`42`) | PASS (`[0,1,1,2,3,5]`, 4 fb) | PASS (`get`/`set`) | PASS | Full (`/s4_ros_peer`) |
| `dcl:humble` × `ros:jazzy` | PASS | PASS (`42`/`42`) | PASS (`[0,1,1,2,3,5]`, 4 fb) | PASS (`get`/`set`) | PASS | Cross-layout: empty node (no fabrication/mis-decode) |
| `dcl:jazzy` × `ros:humble` | PASS | PASS (`42`/`42`) | PASS (`[0,1,1,2,3,5]`, 4 fb) | PASS (`get`/`set`) | PASS | Cross-layout: empty node (no fabrication/mis-decode) |

## 6. Honest Performance Characterization (x86_64)

Measured locally on `x86_64` (200× `std_msgs/msg/String` round-trip latency; 2000× 256B publish burst; descriptive observations only, not an SLA):

- **Humble (`2.6.12`, CPython 3.10)**: RTT `p50=229.6 µs`, `p95=259.7 µs`, `p99=303.5 µs`, `max=331.8 µs`; publish throughput **`38,171 msg/s`** (`52.4 ms`).
- **Jazzy (`2.14.7`, CPython 3.12)**: RTT `p50=214.0 µs`, `p95=224.8 µs`, `p99=268.0 µs`, `max=337.3 µs`; publish throughput **`37,844 msg/s`** (`52.8 ms`).

## 7. Open / External Qualification Items & User Sign-Off

1. **Upstream Fast DDS `2.6.12` TSan Observation**: On the Humble `2.6.12` TSan SDK, 10/10 core DMW suites pass with zero suppressions; concurrent polling of `DataWriterImpl::get_publication_matched_status()` triggers a known upstream Fast DDS `2.6.12` unsynchronized read (`DataWriterImpl.cpp:1264/1291`, fixed upstream in Fast DDS `2.10+`).
2. **External Hardware & Field Wire Peer Scope**: This verification host is `x86_64/amd64` with Humble (`2.6.12`) and Jazzy (`2.14.7`) Docker environments. Native `arm64` builds and wire-peer smoke against an external field Fast DDS `2.6.9` host are **not yet executed** and remain required before `arm64`/field production release.
3. **User Governance Actions**: Final **G-API Baseline Sign-off** and `git push` to `origin/main` remain explicitly with the user.
