# DCL 1.0.0 Release Qualification & Conformance Summary (S5-01..S5-05)

- **Version**: `1.0.0` (`libdmw.so.1.0.0`, `libdclcpp.so.1.0.0`, `dclpy 1.0.0` ABI V1, `dcl-cli 1.0.0`)
- **Authoritative Design**: [Notion DCL](https://app.notion.com/p/41cda2b2a80f81e69befd347f7ade4f3) | [01 · Plan](https://app.notion.com/p/426da2b2a80f815a898adf193c167fa6) | [00 · Status](https://app.notion.com/p/41cda2b2a80f81318a3ce1995f1c3ec9)
- **Work Packages Verified**: **44 / 44** (`S1-01..06`, `S2-01..14`, `S3-01..13`, `S4-01..06`, `S5-01..05`)

## 1. Engineering Gate Closure Matrix (S5-01)

| Gate | Status | Evidence Summary |
| --- | --- | --- |
| **G-DX** | **CLOSED** | Approved public API freeze & dual-distro prototypes (`00 §4`) |
| **G-TA** | **VERIFIED** | Format 1.0 deterministic canonical TypeArchive (`DclArchOuter` SHA-256 `3884e36d304e0d79f5c5439ec52b32021af313b582d55137d95c4fbe72d157e5`), SCC/annotations/malicious preflight rejections, bit-exact Humble (2.6.12) ↔ Jazzy (2.14.7) cold restore (`s4-04-extended.log`) |
| **G-NR** | **VERIFIED** | Preventive native admission guards before native mutation across controlled Fast DDS 2.6.12 & 2.14.7 SDKs; 0 ASan/UBSan/LSan/TSan failures (`dmw_native_type_registry_test`, `s4-05-native-sanitizers.log`) |
| **G-NATIVE** | **VERIFIED (x86_64)** | Controlled Fast DDS 2.6.12 & 2.14.7 SDKs, keyed native receive safety, bounded payload pools, 10/10 ASan+UBSan+LSan PASS, 10/10 zero-suppression TSan PASS (`s4-05-native-sanitizers.log`). See §6 for target-hardware scope (`arm64` & external field `2.6.9` peer) |
| **G-MCAP** | **VERIFIED** | Standard MCAP 0.1 codec (zero private opcodes, full DataEnd/Attachment/Summary CRC32 verified against official `mcap==1.3.0`), `dcl.channel_kind=keyed_data_observation` v1 companion correlation, atomic queue/rotation/no-replace publish, TOCTOU inode pinning, missing/duplicate/orphan/out-of-order/profile-mismatch rejections, lifecycle skip exit 8 (`s3-11-12-acceptance-{humble,jazzy}.log`, `s4-04-extended.log`) |
| **G-API** | **READY FOR USER FINAL SIGN-OFF** | Contract Ready + Implementation Conformance + Installed SDK Qualification all verified across Humble & Jazzy (`s3-13-acceptance-{humble,jazzy}.log`, `s5-release-qualification-20261203/API_ABI_SHA256SUMS.txt`). Final Baseline Approval requires user sign-off |
| **G-REL** | **QUALIFIED (x86_64)** | S1–S5 complete with 0 P0/P1 implementation mismatches; residual external environment items documented transparently in §6 |

## 2. Implementation Conformance Review (S5-02)

- **P0 / P1 Mismatches**: **0**
- **Layer Boundary & Zero-Leak Audit**:
  - `dmw/include/dmw/*.hpp` (55 public headers): 0 `#include` of `fastdds/`, `fastrtps/`, `fastcdr/`, `rclcpp/`, or `rcl/`. Fast DDS binding isolated to `dmw::fastdds_binding` (`include/dmw/fastdds/`).
  - `dclcpp/include/dclcpp/*.hpp` (25 public headers): 0 Fast DDS / Fast CDR / `rclcpp` includes. `readelf -d libdclcpp.so.1.0.0` confirms `SONAME=libdclcpp.so.1` and `DT_NEEDED` contains ONLY `libdmw.so.1` plus standard C++ runtime libraries.
  - `dclpy`: `include/dclpy/interface_binding.h` (`DCLPY_INTERFACE_BINDING_ABI = 1`, `measure_sample`, `schema_digest`), `py.typed` installed, `build_info()` reports `dclpy_version=1.0.0`, `dmw_version=1.0.0`, `dmw_soversion=1`, 7 standard ROSIDL provider packages installed with `format_major=1` and 64-hex SHA-256 `schema_digest`.
  - `dcltool` (`dcl_cli`): AST audit proves 0 imports of `_dclpy`, `dmw`, `fastdds`, `fastrtps`, `rclpy`, or `rclcpp`, and 0 accesses to `._native`.

## 3. Reproducible Build & Dependency Manifests (S4-01 / S5-03)

| Item | Humble Line (`dcl:humble`) | Jazzy Line (`dcl:jazzy`) |
| --- | --- | --- |
| OS / Arch | Ubuntu 22.04.5 LTS (`x86_64`) | Ubuntu 24.04.4 LTS (`x86_64`) |
| Compiler / CMake | GCC 11.4.0 / CMake 3.22.1 | GCC 13.3.0 / CMake 3.28.3 |
| Python / pybind11 | CPython 3.10.12 / pybind11 2.9.1 | CPython 3.12.3 / pybind11 2.11.1 |
| Controlled Fast DDS / Fast CDR | `2.6.12` / `1.0.29` | `2.14.7` / `2.2.7` |
| `libdmw.so.1.0.0` | `SONAME=libdmw.so.1`, **97/97 CTest PASS** | `SONAME=libdmw.so.1`, **97/97 CTest PASS** |
| `libdclcpp.so.1.0.0` | `SONAME=libdclcpp.so.1`, **7/7 CTest PASS** | `SONAME=libdclcpp.so.1`, **7/7 CTest PASS** |
| `dclpy` + 7 ROSIDL providers | **2/2 CTest + 58/58 pytest PASS** (90 interfaces) | **2/2 CTest + 58/58 pytest PASS** (94 interfaces) |
| `dcltool` (`dcl` CLI + MCAP/G-MCAP) | **13/13 pytest PASS** (incl. `mcap==1.3.0` cross-check) | **13/13 pytest PASS** (incl. `mcap==1.3.0` cross-check) |

## 4. Cross-Container UDPv4 ROS 2 Interop Matrix (S4-02 / S4-03)

Executed across isolated Docker containers over a dedicated bridge network (`FASTDDS_BUILTIN_TRANSPORTS=UDPv4`, separate IPC/network namespaces — zero SHM):

| DCL Build × ROS 2 Peer | Topic Bi-dir | Service Bi-dir | Action + Feedback | Remote Param CLI | TimeSource | Graph Association |
| --- | --- | --- | --- | --- | --- | --- |
| `dcl:humble` × `ros:humble` | PASS | PASS (`42`/`42`) | PASS (`[0,1,1,2,3,5]`, 4 fb) | PASS (`get`/`set`) | PASS | Full (`/s4_ros_peer`) |
| `dcl:jazzy` × `ros:jazzy` | PASS | PASS (`42`/`42`) | PASS (`[0,1,1,2,3,5]`, 4 fb) | PASS (`get`/`set`) | PASS | Full (`/s4_ros_peer`) |
| `dcl:humble` × `ros:jazzy` | PASS | PASS (`42`/`42`) | PASS (`[0,1,1,2,3,5]`, 4 fb) | PASS (`get`/`set`) | PASS | Cross-layout: empty node (no fabrication/mis-decode) |
| `dcl:jazzy` × `ros:humble` | PASS | PASS (`42`/`42`) | PASS (`[0,1,1,2,3,5]`, 4 fb) | PASS (`get`/`set`) | PASS | Cross-layout: empty node (no fabrication/mis-decode) |

## 5. Honest Performance Characterization (S4-06)

Measured locally on `x86_64` (200× `std_msgs/msg/String` round-trip latency; 2000× 256B publish burst; descriptive observations only, not an SLA):

- **Humble (`2.6.12`, CPython 3.10)**: RTT `p50=229.6 µs`, `p95=259.7 µs`, `p99=303.5 µs`, `max=331.8 µs`; publish throughput **`38,171 msg/s`** (`52.4 ms`).
- **Jazzy (`2.14.7`, CPython 3.12)**: RTT `p50=214.0 µs`, `p95=224.8 µs`, `p99=268.0 µs`, `max=337.3 µs`; publish throughput **`37,844 msg/s`** (`52.8 ms`).

## 6. Transparent Scope Notes & User Sign-Off Items (S5-05)

1. **Upstream Fast DDS 2.6.12 TSan observation**: Under zero-suppression TSan on the Humble 2.6.12 SDK, 10/10 core DMW suites pass cleanly; concurrent polling of `DataWriterImpl::get_publication_matched_status()` triggers a known upstream Fast DDS 2.6.12 unsynchronized read (`DataWriterImpl.cpp:1264/1291`, fixed upstream in Fast DDS 2.10+).
2. **External Hardware / Field Peer Scope**: This host is `x86_64/amd64` with Humble (`2.6.12`) and Jazzy (`2.14.7`) Docker environments. Native `arm64` builds and wire-peer smoke against an external field Fast DDS `2.6.9` host should be executed when deploying to those target machines.
3. **User Actions**: Final G-API Baseline Approval sign-off and `git push` to `origin/main` remain explicitly with the user.
