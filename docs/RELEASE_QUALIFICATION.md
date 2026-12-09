# DCL Release Qualification (DI-V1-R2 · Release Candidate Frozen)

> **Release Approval Status: PENDING USER GATE APPROVAL (`G-API`, `G-MCAP`, `G-REL`, GitHub Push/CI & Release Tag).**
> Prior controlled-SDK qualification applies only to historical commit `fd456a8f` and is not inherited. `G-NR` and `G-TA` are retired product contracts.

Authoritative design & live project status: [00 · Project Status](https://app.notion.com/p/41cda2b2a80f81318a3ce1995f1c3ec9), [01 · Implementation Plan](https://app.notion.com/p/426da2b2a80f815a898adf193c167fa6).

---

## 1. Stock-SDK & Product Boundary

- **Zero Downstream Patch**: Uses only unmodified official Fast DDS and Fast CDR from the target ROS 2 distribution. Zero `dcl_fastdds_` symbols in `libdmw.so.1`; zero `libfastrtps`/`libfastdds`/`libfastcdr`/`librclcpp` direct `DT_NEEDED` entries in `libdclcpp.so.1`.
- **Provider-Only V1 Scope (Legacy APIs Removed in RC-01)**: Unkeyed Typed/ROS 2 Topic, Service, Action, Parameter, Graph, Clock/Timer, WaitSet, Event, and installed Provider CDR serialization. Revoked `Generic`, `RuntimeType`, `TypeArchive`, active TypeLookup, custom MCAP binary codecs, and legacy Python compatibility shims (`QoSProfile`, `ReliabilityPolicy`, `DurabilityPolicy`, `LivelinessPolicy`, `HistoryPolicy.*`, `ParameterServices`, `Time`, `ExecutorState` top-level export, `get_actual_qos`, `destroy_node`, `Parameter(..., type_=...)`, `resolve_rosidl_type`) are removed.
- **Public Header & Export Surface**:
  - **DMW**: 43 public `dmw/*.hpp` headers (zero Fast DDS/Fast CDR includes) + 1 explicit `dmw/fastdds/message_type.hpp` provider hook = **44** headers (`dmw/tools/public_api_headers.sha256`).
  - **DCLCPP**: **25** public `dclcpp/*.hpp` headers + **2** private template-bridge headers (`dclcpp/private/callback.hpp`, `dclcpp/private/runtime_bridge.hpp`) = **27** installed headers under `include/dclcpp/` (plus generated `<pkg>_dcl/*.hpp` provider headers); zero Fast DDS/Fast CDR/`rclcpp` includes.
  - **DCLPY**: Frozen **157** `__all__` exports (zero extra non-157 top-level imports), **18** `.pyi` stubs, `py.typed`, `DCLPY_INTERFACE_BINDING_ABI = 1` (`interface_binding.h`).
  - **DCLTool**: Strictly canonical 157-export `dclpy` APIs + official Python `mcap==1.7.0` SDK.

---

## 2. Verified SDK & Toolchain Baselines (`x86_64` Linux)

| Line | OS / Arch | Official Fast DDS | Official Fast CDR | Toolchain / Python |
| --- | --- | --- | --- | --- |
| **ROS 2 Humble** | Ubuntu 22.04 `x86_64` | `2.6.12-1jammy.20261031.123121` | `1.0.29-1jammy.20260226.010952` | g++ `11.4.0`, pybind11 `2.9.1`, Python `3.10.12` |
| **ROS 2 Jazzy** | Ubuntu 24.04 `x86_64` | `2.14.7-1noble.20260911.035053` | `2.2.8-1noble.20260901.205404` | g++ `13.3.0`, pybind11 `2.11.1`, Python `3.12.3` |

---

## 3. Qualification Matrix (Production Source `8dc8015`, Frozen RC)

| Scope | Humble (`2.6.12 / 1.0.29`) | Jazzy (`2.14.7 / 2.2.8`) | Basis / Notes |
| --- | --- | --- | --- |
| **DMW Build/Install, ROS 2 Interop & Public API Inventory** | `PASS` (94/94; excl. stock-SDK EDR-04 probe `dmw.native_listener_drain`) | `PASS` (95/95) | Zero downstream patch; `dmw.native_listener_drain` reflects stock Fast DDS 2.6.12 non-draining `set_listener(nullptr)` (**EDR-04**). |
| **DCLCPP Build/Install, 7 Standard Providers, ROS 2 Peer & Out-of-Tree C++17 Consumer** | `PASS` (11/11 + lifetime probe) | `PASS` (11/11 + lifetime probe) | Direct `DT_NEEDED` verified with `readelf -d`; C++17. |
| **DCLPY Native CTest, Installed Unit Suite & Custom External Provider** | `PASS` (4/4 native, 334/334+4 py3.10 skip, 5/5 dynamic) | `PASS` (4/4 native, 338/338, 5/5 dynamic) | Frozen 157-export parity, runtime-vs-stub alignment, and revoked-legacy-API boundary test verified on `8dc8015`. |
| **DCLTool CLI, Cross-Language Parity & Official MCAP SDK (`mcap==1.7.0`)** | `PASS` (39/39) | `PASS` (39/39) | Unchunked/uncompressed V1; Data CRC validated by SDK; Summary CRC explicitly `not_checked_by_sdk`; unknown opcodes `skipped_by_sdk`. |
| **Explicit Local UDPv4-Only (`DeploymentOptions(TransportPolicy.UDPv4)`)** | `PASS` (`rc02-udpv4-humble.log`) | `PASS` (`rc02-udpv4-jazzy.log`) | `FASTDDS_BUILTIN_TRANSPORTS=<unset>`, `data_sharing().off()`, Topic + Service + Action verified in isolated `--network=none` loopback container. |
| **One-Shot First-RPC After Availability (`first_request_probe.py`)** | `PASS` (service & action; 10/10 + RC-01 `2/2`) | `FAIL` / `NOT QUALIFIED` (service & action timeout) | On Jazzy, Graph Availability can precede full bidirectional endpoint discovery; immediate first `VOLATILE` Service/Action RPC may time out (`calls=0` on `call1`, `call2` succeeds 6/6), while established-peer regressions pass. Not claimed as a confirmed upstream Fast DDS defect. |
| **DMW & DCLCPP ASan/UBSan (`detect_leaks=0`, SDK/DMW uninstrumented)** | `PASS` (10/10 DMW, 8/8 DCLCPP on `8dc8015`) | `PASS` (10/10 DMW, 8/8 DCLCPP on `8dc8015`) | Zero ASan/UBSan errors (`rc02-sanitizers-{humble,jazzy}.log`). |
| **DCLPY Core Binding ASan/UBSan (`detect_leaks=0`, 145 tests, SDK/DMW/Providers uninstrumented)** | `PASS ON RERUN` / `INTERMITTENT ABORT UNRESOLVED` (RC-02 `145/145` on `8dc8015`) | `PASS` (`145/145` on `8dc8015`) | Humble initial R07 run hit 1 `SIGABRT` on test 145 (no ASan/UBSan banner); rerun + 20/20 isolated + 3/3 batch + RC-02 `145/145` passed with zero errors; original abort log retained. |
| **DMW Targeted TSan** | `NOT QUALIFIED` (**EDR-05**) | `BLOCKED` (host env) | Linux 6.8 32-bit ASLR + Docker seccomp blocks `setarch -R` (`Operation not permitted`). |
| **Hosted GitHub Actions CI (`.github/workflows/ci.yml`)** | `NOT EXECUTED` (local-only candidate) | `NOT EXECUTED` (local-only candidate) | Workflow YAML-validated locally; remote execution awaits user push authorization (RC-04). |

---

## 4. Transport Qualification Scope

- **DataSharing**: Unconditionally disabled (`qos.data_sharing().off()`) on all DMW DataWriters and DataReaders.
- **Proven Local Isolated UDPv4-Only (`PASS`)**:
  - **DCL ↔ DCL Explicit UDPv4**: `DeploymentOptions(transport=TransportPolicy.UDPv4)` sets `user_transports = [UDPv4TransportDescriptor]` only (SHM excluded, DataSharing off) and passed Topic, Service, and Action verification on both Humble (`rc02-udpv4-humble.log`) and Jazzy (`rc02-udpv4-jazzy.log`) with `FASTDDS_BUILTIN_TRANSPORTS` unset.
  - **DCL ↔ ROS 2 `rclcpp` Interop**: ROS 2 peers ran with `FASTDDS_BUILTIN_TRANSPORTS=UDPv4` (UDPv4-only) and DMW disables DataSharing.
- **Default DCL `Context()` (`UDPv4AndSHM`)**: DMW sets `use_builtin_transports = false` and defaults to `TransportPolicy.UDPV4_AND_SHM`, so `FASTDDS_BUILTIN_TRANSPORTS=UDPv4` does not constrain default DCL contexts.
- **Unproven Transport Scopes (`NOT TESTED` / `NOT QUALIFIED`)**: Multi-host / physical-NIC UDPv4, SHM-only production endurance, multi-host Discovery Server, and DataSharing (disabled by design).

---

## 5. Retained Third-Party & Out-of-Scope Limits

- **EDR-01..EDR-07**:
  - **EDR-04**: Stock Fast DDS `2.6.12` (Humble) `set_listener(nullptr)` non-draining probe (`dmw.native_listener_drain`).
  - **EDR-05**: Humble full-native TSan (`NOT QUALIFIED`).
  - **EDR-06**: pybind11 allocation-fault sweep (`NOT QUALIFIED`).
  - **EDR-07**: Stock SDK concurrent type-unregister / reader `SubscriberImpl::type_in_use` topology (`NOT QUALIFIED`).
- **Jazzy First-RPC (`NOT QUALIFIED`)**: `service_is_ready()` / `server_is_ready()` reflect client-observed availability, not a synchronous remote-server match barrier. Callers on Jazzy must not assume an unretried one-shot `VOLATILE` request sent immediately upon availability will succeed; use bounded `operation_timeout_sec` with caller-controlled retry (where idempotent) or established-peer confirmation.
- **Humble DCLPY ASan Intermittent Abort (`PASS ON RERUN / INTERMITTENT ABORT UNRESOLVED`)**: Historical R07 first-run `SIGABRT` root cause remains uncaptured; zero ASan/UBSan findings across all subsequent reruns including RC-02 on `8dc8015`.
- **MCAP SDK `1.7.0` Scope**: Unchunked, uncompressed V1 `.mcap` only; Summary CRC (`not_checked_by_sdk`) and unknown opcodes (`skipped_by_sdk`) are explicitly reported and not claimed validated.
- **Unverified Platforms (`NOT TESTED` / `NOT QUALIFIED`)**: ARM64 hardware/images, field Fast DDS `2.6.9` wire peer, multi-host UDPv4, additional CPython minors (`3.11`/`3.13`), unverified SDK patch versions, and Hosted GitHub Actions execution (pending RC-04 push approval).
