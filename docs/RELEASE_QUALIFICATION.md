# DCL Release Qualification (DI-V1-R2)

> **Release Approval Status: PENDING USER GATE APPROVAL (`G-API`, `G-MCAP`, `G-REL`).**
> Prior controlled-SDK qualification applies only to historical commit `fd456a8f` and is not inherited. `G-NR` and `G-TA` are retired product contracts.

Authoritative design & live project status: [00 · Project Status](https://app.notion.com/p/41cda2b2a80f81318a3ce1995f1c3ec9), [01 · Implementation Plan](https://app.notion.com/p/426da2b2a80f815a898adf193c167fa6).

---

## 1. Stock-SDK & Product Boundary

- **Zero Downstream Patch**: Uses only unmodified official Fast DDS and Fast CDR from the target ROS 2 distribution. Zero `dcl_fastdds_` symbols in `libdmw.so.1`; zero `libfastrtps`/`libfastdds`/`libfastcdr`/`librclcpp` direct `DT_NEEDED` entries in `libdclcpp.so.1`.
- **Provider-Only V1 Scope**: Unkeyed Typed/ROS 2 Topic, Service, Action, Parameter, Graph, Clock/Timer, WaitSet, Event, and installed Provider CDR serialization. Revoked `Generic`, `RuntimeType`, `TypeArchive`, active TypeLookup, and custom MCAP binary codecs are absent.
- **Public Header & Export Surface**:
  - **DMW**: 43 public `dmw/*.hpp` headers (zero Fast DDS/Fast CDR includes) + 1 explicit `dmw/fastdds/message_type.hpp` provider hook = **44** headers (`dmw/tools/public_api_headers.sha256`).
  - **DCLCPP**: **25** public `dclcpp/*.hpp` headers + **2** private template-bridge headers (`dclcpp/private/callback.hpp`, `dclcpp/private/runtime_bridge.hpp`) = **27** installed headers under `include/dclcpp/` (plus generated `<pkg>_dcl/*.hpp` provider headers); zero Fast DDS/Fast CDR/`rclcpp` includes.
  - **DCLPY**: Frozen **157** `__all__` exports, **18** `.pyi` stubs, `py.typed`, `DCLPY_INTERFACE_BINDING_ABI = 1` (`interface_binding.h`).
  - **DCLTool**: Strictly public `dclpy` APIs + official Python `mcap==1.7.0` SDK.

---

## 2. Verified SDK & Toolchain Baselines (`x86_64` Linux)

| Line | OS / Arch | Official Fast DDS | Official Fast CDR | Toolchain / Python |
| --- | --- | --- | --- | --- |
| **ROS 2 Humble** | Ubuntu 22.04 `x86_64` | `2.6.12-1jammy.20261031.123121` | `1.0.29-1jammy.20260226.010952` | g++ `11.4.0`, pybind11 `2.9.1`, Python `3.10.12` |
| **ROS 2 Jazzy** | Ubuntu 24.04 `x86_64` | `2.14.7-1noble.20260911.035053` | `2.2.8-1noble.20260901.205404` | g++ `13.3.0`, pybind11 `2.11.1`, Python `3.12.3` |

---

## 3. Qualification Matrix & Standardized Statuses

| Scope | Humble (`2.6.12 / 1.0.29`) | Jazzy (`2.14.7 / 2.2.8`) | Basis / Notes |
| --- | --- | --- | --- |
| **DMW Build/Install, ROS 2 Interop & Public API Inventory** | `PASS` (94/94; excl. stock-SDK EDR-04 probe `dmw.native_listener_drain`) | `PASS` (95/95) | Zero downstream patch; `dmw.native_listener_drain` reflects upstream Fast DDS 2.6.12 non-draining `set_listener(nullptr)` (**EDR-04**). |
| **DCLCPP Build/Install, 7 Standard Providers, ROS 2 Peer & Out-of-Tree C++17 Consumer** | `PASS` (11/11 + lifetime probe) | `PASS` (11/11 + lifetime probe) | Direct `DT_NEEDED` checked with `readelf -d`; C++17. |
| **DCLPY Native CTest, Installed Unit Suite & Custom External Provider** | `PASS` (4/4 native, 334/334+4 py3.10 skip, 5/5 custom probe) | `PASS` (4/4 native, 338/338, 5/5 custom probe) | Frozen 157-export parity & runtime-vs-stub signature alignment verified. |
| **DCLTool CLI, Cross-Language Parity & Official MCAP SDK (`mcap==1.7.0`)** | `PASS` (39/39) | `PASS` (39/39) | Unchunked/uncompressed V1; Data CRC validated by SDK; Summary CRC explicitly `not_checked_by_sdk`; unknown opcodes `skipped_by_sdk`. |
| **One-Shot First-RPC After Availability (`first_request_probe.py`)** | `PASS` (service & action; 10/10 after FQ-02 test-contract fix) | `FAIL` / `NOT QUALIFIED` (service & action timeout) | Jazzy Fast DDS `2.14.7` asymmetric SEDP matching drops immediate `VOLATILE` first request before server matches client (`call1` timeout with `calls=0`, `call2` succeeds 6/6). |
| **DMW & DCLCPP ASan/UBSan (`detect_leaks=0`, SDK uninstrumented)** | `PASS` (10/10 DMW, 8/8 DCLCPP) | `PASS` (10/10 DMW, 8/8 DCLCPP) | Zero ASan/UBSan errors. |
| **DCLPY Core Binding ASan/UBSan (`detect_leaks=0`, 145 tests)** | `PASS ON RERUN` (`INTERMITTENT ABORT UNRESOLVED`) | `PASS` (145/145) | Humble initial R07 run hit 1 `SIGABRT` on test 145 (no ASan/UBSan error); subsequent rerun + 20/20 isolated + 3/3 full-batch reruns passed with zero errors; original abort log retained. |
| **DMW Targeted TSan** | `NOT QUALIFIED` (**EDR-05**) | `BLOCKED` (host env) | Linux 6.8 32-bit ASLR + container seccomp blocks `setarch -R` (`Operation not permitted`) in local Docker environment. |
| **Hosted GitHub Actions CI (`.github/workflows/ci.yml`)** | `NOT EXECUTED` (local-only candidate) | `NOT EXECUTED` (local-only candidate) | Workflow updated & locally validated; remote run awaits user push authorization. |

---

## 4. Transport Qualification Scope (Intent vs Effective Transport)

- **DataSharing**: Unconditionally disabled (`qos.data_sharing().off()`) on all DMW DataWriters and DataReaders.
- **Proven UDPv4-only Paths (`PASS`)**:
  - **DCL ↔ ROS 2 `rclcpp` Interop**: ROS 2 peers ran with `FASTDDS_BUILTIN_TRANSPORTS=UDPv4` (UDPv4-only) and DMW disables DataSharing, proving UDPv4 interop on both Humble and Jazzy.
  - **DCL ↔ DCL Explicit UDPv4**: `DeploymentOptions(transport=TransportPolicy.UDPv4)` sets `user_transports = [UDPv4TransportDescriptor]` only (SHM excluded) and passed Topic, Service, Action, and `dmw.deployment` verification on both Humble and Jazzy.
- **Default DCL ↔ DCL Local Suites (`UDPv4AndSHM`)**: DMW sets `use_builtin_transports = false` and defaults to `TransportPolicy.UDPv4AndSHM` (`user_transports = [UDPv4, SHM]`). Therefore, `FASTDDS_BUILTIN_TRANSPORTS=UDPv4` configures ROS 2 peers only and does **not** restrict default DCL `Context()` instances to UDPv4-only.
- **Unproven Transport Scopes (`NOT TESTED` / `NOT QUALIFIED`)**: Multi-host / physical-NIC UDPv4, SHM-only production endurance, multi-host Discovery Server, and DataSharing (disabled by design).

---

## 5. Retained Third-Party & Out-of-Scope Limits

- **EDR-01..EDR-07**:
  - **EDR-04**: Stock Fast DDS `2.6.12` (Humble) `set_listener(nullptr)` does not drain in-flight callbacks (`dmw.native_listener_drain` probe).
  - **EDR-05**: Humble full-native TSan (`NOT QUALIFIED`).
  - **EDR-06**: pybind11 allocation-fault sweep (`NOT QUALIFIED`).
  - **EDR-07**: Stock SDK concurrent type-unregister / reader `SubscriberImpl::type_in_use` topology (`NOT QUALIFIED`).
- **Jazzy First-RPC (`Fast DDS 2.14.7`)**: `NOT QUALIFIED` for unretried one-shot `VOLATILE` Service/Action calls immediately at `service_is_ready()` / `server_is_ready()`; callers on Jazzy should apply bounded timeouts with caller-controlled retry (when idempotent) or established-peer confirmation.
- **MCAP SDK `1.7.0` Scope**: Unchunked, uncompressed V1 `.mcap` only; Summary CRC (`not_checked_by_sdk`) and unknown opcodes (`skipped_by_sdk`) are explicitly reported and not claimed validated.
- **Unverified Platforms (`NOT TESTED` / `NOT QUALIFIED`)**: ARM64 hardware/images, field Fast DDS `2.6.9` wire peer, additional CPython minors (`3.11`/`3.13`), and hosted GitHub Actions execution (pending push approval).
