# DCL 详细开发计划（Implementation Plan）

日期：2026-12-27
状态：C++ 核心运行时初步完成；dclpy 核心绑定与 facade 已实现；下一步补齐类型接入与完整验证
依据：`docs/dcl.md` MD-V1-R3（含 D-23/D-24/D-25）、正式冻结记录 `dc07-preflight/dc07-freeze-record.md`（独立复审 PASS，用户最终批准）
说明：本文件是工程执行计划与工作规则，不是设计 Authority；设计与合同冲突时以 `docs/dcl.md` 为准，并回到设计修订流程。

## 1. 当前起点与总目标

已完成：

- 设计基线冻结：MD-V1-R3 + D-24（Fast DDS/Fast CDR/foonathan 跟随目标 ROS 2 Humble 自带库，不固定版本；Fast DDS-Gen 版本也不固定）+ D-25（repo `mini`、版本 `0.1.0`/SONAME `.so.0`、CycloneDX 1.5 JSON SBOM、§6.8/§6.9 生成合同、发布 scope）。
- 独立正式 DC-07 复审 PASS（P0=0/P1=0），用户确认最终批准，状态 `CONTRACT_READY_FROZEN — PASS_FINAL_APPROVED`。
- IM-01-01：目标 Humble 依赖发现、configure-time 编译/链接兼容性探测、依赖 fingerprint manifest、Fast DDS-Gen jar 校验与 fail-closed 已实现并通过资格驱动。
- C++ 核心运行时：Context/Node/Executor/Publisher/Subscriber/Client/Server/ResponseFuture、ROS 2 `*PubSubType` 直接接入与现有 CTest 已完成并验证。
- dclpy 核心绑定：pybind11 扩展 `dclpy._dclpy`、`python/dclpy` facade、`_dclpy_factory` 类型适配协议与测试类型扩展已实现；支持 CPython 3.10 与 3.12 分别构建发布；自动 Python 类型生成仍保持 deferred。
- 发布与集成：支持 `find_package(dclcpp)` 与 `add_subdirectory`/`FetchContent` 第三方消费；CPack 生成 `.tar.gz`/`.zip` 发布包与 `SHA256SUMS`；安装包携带 Fast DDS/Fast CDR/tinyxml2 头文件与共享库。

总目标（D-26 同步后）：完成 V1 `dclcpp` C++ runtime、公共 API/ABI、文档与 `tools/ros2/convert_ros.py` 官方工具薄封装；类型直接使用 Fast DDS-Gen 生成的 stock C++ `*PubSubType`。`dclpy` 核心绑定/facade 已开始实现；完整 `dcl-idl`/`dclcpp_generate_types` 生成器、clean public value class/adapter emitter、自动 Python 类型生成及 GEN/G-IDL 对应任务仍标记 deferred/out of V1 scope。过程中保证代码质量和规范，开发阶段只做必要测试，完成后统一执行适用的测试与发布验证。

## 2. 协作与推进规则（减少反复审核）

### 2.1 默认自主推进

- 本计划已获用户授权执行；除第 2.2 节触发事件外，**不再每个任务/每次修改请求用户审核或批准**。
- 完成每个里程碑后，输出简洁进度摘要（完成项、变更文件、必要测试结果、风险/阻塞）；只有触发事件才暂停等待用户决策。
- 不自动执行 `git add`、`git commit`、`git push`、`git reset` 或任何改变暂存/提交状态的操作；代码留在工作树，除非用户明确要求提交。
- 不修改已冻结设计文件 `docs/dcl.md`、`dc07-preflight/*` 的被审指纹；如需修改设计或冻结项，必须停止并回到设计修订/重新冻结流程。
- 证据/日志放在外部资格目录（如 `/home/siyuey/workspace/dcl-mini-qualification/20261226/<task>/run/`）或构建目录，不提交生成日志/构建产物。

### 2.2 必须暂停并请用户决策的触发事件

以下事件超出本计划授权范围，发生时先报告：

1. 需要修改冻结设计合同、公共 API/ABI、D-24/D-25 决策或冻结记录；
2. 需要新增/变更外部依赖、系统包安装、SDK/Gen 版本策略或工具链；
3. 涉及真实机器人环境、真实控制 Topic/指令、外部物理网络或新硬件；
4. 需要改变发布 scope、版本/SONAME、SBOM 格式或性能预算（D-21）；
5. 需要执行 Git 暂存/提交/推送/分支变更；
6. 发现不可在本计划内解决的 BLOCKED/FAIL，或需要接受新的 P1 风险；
7. 需要用户最终签署发布/资格结论（IM-10-02 最终审查与发布批准）。

## 3. 代码质量与代码规范基线

### 3.1 总体原则

- **正确性优先于速度**：严格遵守 `docs/dcl.md` 的 ownership、生命周期、线程/锁序、错误映射、无伪造错误码、无隐藏重试/无限队列。
- **单一实现**：当前 V1 只保留 `dclcpp` 运行时与文档/极简封装；不引入完整生成器、额外 layer、兼容 shim、动态类型或跨版本适配层；Python/完整生成器按 D-26 deferred。
- **公开/私有边界**：公共 C++ 头只依赖 C++17 标准库，零 Fast DDS/Fast CDR include/类型；Fast DDS 仅存在于私有实现和 `src/fastdds/`；内部桥接声明放 `include/dclcpp/bridge/`。
- **类型生成边界**：官方 Fast DDS-Gen stock C++ 输出由应用构建使用（应用生成目录），不手改生成文件；DCL 公共头保持零 SDK 暴露（D-26）。
- **少而清晰**：优先小而明确的实现；禁止为通过测试放宽合同、吞异常、跳过错误路径或引入未批准的全局状态。

### 3.2 C++ 规范

- 标准：C++17；禁止依赖编译器扩展；源码/头文件按 `docs/dcl.md` §7.1 的目录职责放置。
- 编译质量：项目代码在 `-Wall -Wextra -Wpedantic` 下零警告，CI/开发构建将项目警告视为错误；第三方/生成代码单独分类审计。
- 格式与静态检查：使用仓库 `.clang-format`；关键风险规则使用 clang-tidy（包括生命周期/锁/空指针/悬垂/溢出等）；变更文件通过格式与静态检查。
- 所有权与资源：RAII；避免裸 owning pointer；控制块所有权严格遵循 §2/§5；析构/清理路径 `noexcept` 且不泄漏/不重复释放；错误路径先回滚后报告。
- 异常与错误：公共失败统一 `dclcpp::Error`（`ErrorCode`/`operation`/`endpoint`/可选 `fastdds_code`）；`fastdds_code` 只在确实存在 Fast DDS RetCode 时填写；不伪造、不吞异常、不在 callback 中传播普通异常。
- 并发：锁顺序文档化并保持一致；callback 不持内部锁执行用户代码；不使用固定 sleep 掩盖竞态；共享状态使用明确锁/atomic；测试缝支持 barrier/clock。
- 公开符号：内部默认隐藏，仅 `DCLCPP_API` 导出公共/桥接符号；公共头可独立编译；`find_package`/install/export 合同遵循 §6.8/§7.4 冻结值（版本 0.1.0、SONAME `.so.0`）。
- 注释与文档：注释解释非显然约束/原因，不复述代码；公共 API 说明输入/返回/错误/线程/ownership/超时/失败；TODO 必须带明确任务/原因，不遗留无主 TODO。

### 3.3 CMake / 构建规范

- 根 `CMakeLists.txt` 仅做项目配置、依赖解析、子目录组织；构建模块化放 `cmake/`，测试与质量检查脚本放 `tests/`；使用现代 target 用法（明确 target_include_directories/target_link_libraries，不污染全局 flags）。
- 目标环境依赖遵循 D-24：不固定 Fast DDS/Fast CDR/foonathan 版本；configure-time 记录实际包版本/库路径/SHA256/SONAME/ABI；缺失或不兼容 fail closed。
- Fast DDS-Gen 遵循 D-24/D-25：不固定版本；jar 不存在时记录 `precondition_pending`/`BLOCKED_PENDING_GEN`；提供 jar 时必须校验 SHA256、CLI version/help 与 parser/AST 类；不兼容 fail closed。
- 生成/安装路径严格遵循 §6.3/§6.8 冻结值；公共头零 SDK 扫描作为构建/安装检查固定项。

### 3.4 Python / Java 规范

- Python 3.10：PEP8、类型注解、简洁 docstring；不复制 C++ 核心逻辑；GIL/release/acquire、异常翻译、weak slot/GC 生命周期遵循 §3.3/§5.4–5.5；生成 Python 包仅暴露 IDL scope 子模块，不生成顶层 alias。
- Java Emitter：确定性输出、清晰诊断码（IDL-E01..E08）、无隐式写入/覆盖；不修改上游 jar/源码；生成前校验输入/owner/依赖。
- 生成 stub（`.pyi`/`__init__.pyi`）与 runtime 类型/字段/服务 alias 一致；生成器失败不留下可消费 partial 输出。

### 3.5 提交前个人质量自检（开发阶段）

每个实现小步完成后、进入下一步前做轻量自检：

- 代码是否违背 `docs/dcl.md` 的合同/边界/错误语义/生命周期不变量；
- 是否有未处理的错误路径/资源释放/异常安全/线程安全风险；
- 公共头是否零 SDK 暴露；实现是否仅使用目标 Humble 系统库/允许工具；
- 是否引入硬编码版本、绝对路径、隐藏全局状态、无界缓冲或未批准依赖；
- 是否新增无主 TODO/死代码/重复逻辑；命名、错误码、诊断是否一致；
- 必要测试是否通过、证据是否留存。

## 4. 测试策略：开发期只做必要测试，完成后全面验证

### 4.1 开发阶段“必要测试”（轻量、快速、面向变更）

目标：尽早发现明显错误、保证每一步可编译可运行、控制开发时间；**不执行完整资格矩阵、长时性能、物理网络或全量 sanitizer 套件**。

每个任务/小步仅做：

1. **编译/链接检查**：目标文件干净 configure + build；公共头 standalone compile（涉及公共头时）；警告视为错误。
2. **公共头零 SDK 扫描**：新增/修改公共头时运行快速扫描（Fast DDS/Fast CDR include/类型不得出现）。
3. **针对性单元/小 fixture 测试**：只覆盖本次新增/修改的逻辑与关键负向边界（例如QoS 零值限制字段解析、错误映射、rollback 分支、生成负向诊断、并发状态机小规模 barrier 用例）；规模控制在秒级、确定性、无外部网络。
4. **最小 smoke**：每个里程碑至少一个端到端本地 smoke（如最小 Topic pub/sub、最小 Server/Client 请求、官方工具 `rosidl translate` + `fastddsgen -typeros2` 生成 `*PubSubType` 直接用于 DCL）；用于证明接线正确，不替代最终资格。
5. **按需定向 sanitizer**：仅在修改并发/生命周期/内存敏感代码且怀疑有问题时，针对该测试运行 ASan/UBSan 或 TSan 定位；不要求开发期每次全量 sanitizer。
6. **不做的内容（留到最终阶段）**：完整 TOP/SVC/LIFE/EXEC/WIRE 矩阵、长时/压力 benchmark、30min×3、双物理机、全量 ASan/UBSan/TSan 多轮、正式 clean install/uninstall/SBOM、目标环境全部重验矩阵；D-26 已 deferred 的完整生成器/自动 Python 类型生成及 GEN/G-IDL 矩阵不作 V1 门禁。

开发测试结果仅需记录摘要（命令、退出码、关键日志位置）；失败必须修复或明确标记阻塞，不伪造 PASS。

### 4.2 开发完成后“全面测试与资格验证”（最终阶段）

所有实现完成并达到可运行状态后，进入完整验证阶段，按 `docs/dcl.md` §8.1/附录 A/B 执行并保存可复核证据：

- **G-BUILD**：Release/Debug clean build、header standalone compile、公共头零 SDK 扫描、CMake install/export/clean consumer、`tools/ros2/convert_ros.py` 官方工具 smoke（不要求构建 `dcl-idl`/Python 自动生成类型）。
- **G-API**：C++/Python 公共 API 合同、`Context::Options`/QoS 默认字段/`is_stopped()`/`ResponseFuture`/错误码/异常/默认值全矩阵。
- **G-TOPIC**：TOP-01..08（C++/Python 组合、QoS、domain、invalid、TransientLocal 条件项等）。
- **G-SVC**：SVC-01..13（真实 request/response、多 Client/Server、deadline/cancel/stop/close/reset、foreign/late/dup、CV/terminal、wait_for_service）。
- **G-LIFE**：LIFE-01..04（ownership/rollback、并发 close、delete failure、cleanup retry、GIL/GC/exit、sanitizer 全量回归）。
- **G-WIRE**：WIRE-01/SVC-12 及 GEN-11..14 的转换类型 wire 互操作；容器与授权物理双机测试按既有边界执行（不连接真实机器人）。
- **类型接入 smoke（D-26）**：官方 `rosidl translate`/`rosidl_adapter` + `fastddsgen -typeros2` 生成 `*PubSubType` 直接用于 DCL 编译/运行、Humble type-name/CDR/payload/service identity 核对；GEN-01..13/G-IDL-01..07/Python 自动类型生成 deferred，不冒充通过。
- **G-PERF（Q-08/IM-09-04）**：相同环境 stock vs DCL C++/Python，1.5ms LowState 流，warm-up + 30min×3、压力组、CPU/RSS/latency/pending/stop，验证 D-21 相对阈值；不在开发期提前宣称。
- **G-REL（IM-10）**：目标 Humble 环境实际依赖版本/库 hash/ABI/Gen 版本指纹、clean install/uninstall、无开发机 RPATH/绝对路径、ABI/SONAME/符号、CycloneDX 1.5 JSON SBOM、许可证、可复现构建、发布范围核对。
- **D-24 目标环境重验**：所有历史 pinned SDK/Gen 2.1.3 证据不可替代目标 ROS 2 Humble 自带库与环境 Gen 的正式验证；按 IM 门禁逐项完成，未通过项保持 FAIL/BLOCKED。
- **最终独立审查/发布**：IM-10-02 独立审查与发布批准；全量证据日志、版本/指纹和残余限制归档。

## 5. 分阶段开发计划（IM 任务路线）

> 任务细节、Owner/估算与依赖以 `docs/dcl.md` 附录 B.2 为 Authority；以下按实现顺序和开发期必要测试归纳。全部 52 个 IM 任务均需完成。

### Phase 0：基础设施（IM-01）

| 任务 | 内容 | 开发期必要测试/产物 |
| --- | --- | --- |
| IM-01-01 ✅ 已完成 | 目标 Humble DDS 库 discovery、configure-time 兼容性校验、依赖 fingerprint manifest；Gen jar 校验与 fail-closed/precondition | `CMakeLists.txt`、`cmake/FastDDS.cmake`、`tests/qualification/im01_01/`、外部证据 `im01-01/run/` |
| IM-01-02 | `dclcpp::dclcpp` target/公共头/导出/安装骨架；`dclpy`/`dcl-idl` 安装骨架 deferred/out of V1（D-26）；目录按 §7.1 | 干净 configure/build、公共头 standalone compile、最小 header scan、空/最小 consumer smoke |
| IM-01-03 | CMake presets、编译告警、sanitizer preset、CI 分层、依赖许可证；公共头零 SDK 扫描与双语言产物检查入口脚本 | preset 配置成功、最小 build/header scan；不跑全量 sanitizer/矩阵 |
| IM-01-04 | `src/fastdds/boundary.hpp`、deterministic clock/barrier/fault-injection fixture harness、证据日志入口 | 小型 fake/clock/barrier/fault-injection smoke；确保不进入公共头/生产故障注入 |

### Phase 1：核心类型、错误、QoS、Context/Node 与基础生命周期（IM-02）

| 任务 | 内容 | 开发期必要测试 |
| --- | --- | --- |
| IM-02-01 | `ErrorCode`/`Error`、`Context::Options`/`QoS` 默认字段解析与校验/Fast DDS 映射 | 默认值/零值/非法范围/错误码/异常映射的小型单元测试 |
| IM-02-02 | Context 内部控制块 participant/pub/sub 创建事务、domain/profile 优先级、process-global XML 路径一次加载与白名单 | fake boundary 阶段失败 rollback、domain/options 小测试；XML 全局状态独立子进程 smoke |
| IM-02-03 | Context control mutex、maintenance、Fast DDS op count、静止拓扑独占、cleanup retry | barrier 并发 admission/close 小测试；running Busy 负向 |
| IM-02-04 | Context-local TypeEntry/TopicEntry/TopicLease、owner fingerprint、QoS 冲突 | 同名引用计数/冲突拒绝小测试 |
| IM-02-05 | Node 创建/附着/逻辑名/弱 wrapper 与 endpoint 创建基础 | Node/Endpoint 生命周期最小单元测试 |
| IM-02-06 | idle shutdown、reverse rollback、失败树保留、final-owner fallback | 失败注入/rollback/cleanup retry 小测试 |

### Phase 2：ROS 2 转换文档、薄封装与直接消费生成 C++（D-26）

| 任务 | 内容 | 开发期必要测试/产物 |
| --- | --- | --- |
| IM-03-01 | 新增 `docs/ros2-msg-srv.md` 官方工具步骤（`rosidl translate`/`rosidl_adapter` + `fastddsgen -typeros2`）与 `tools/ros2/convert_ros.py` 极简封装；不打包 Java/Python/ROS，不生成 DCL 胶水 | `--help`/缺失工具诊断、本机官方工具端到端转换 smoke、type-name 检查 |
| IM-03-02 | 公共 API 直接接受生成的 `*PubSubType`：移除 `TypeTraits`/`message.hpp`/用户 `type_identifier`；运行时从实际 `TopicDataType` 取 name/自动本地 fingerprint；更新测试适配类型 | 构建、runtime tests、`PubSubType::type` 直接发布/订阅/Client/Server smoke、public-header zero SDK scan |
| IM-03-03 | deferred/out of V1：完整 `dcl-idl`/`dclcpp_generate_types`、clean value class/adapter emitter、Python 类型生成、GEN-01..13/G-IDL-01..07 | 记录 D-26 范围决策，不作 V1 门禁；后续恢复需重新设计评审 |

### Phase 3：Topic 端点、匹配与执行器（IM-04 / IM-05）

| 任务 | 内容 | 开发期必要测试 |
| --- | --- | --- |
| IM-04-01 | 名称映射、QoS endpoint 配置、直接匹配诊断 | 名称/QoS/匹配诊断小测试 |
| IM-04-02 | Typed Publisher 与 write/validation/operation lock | 最小 pub 写入/校验失败 smoke |
| IM-04-03 | Typed Subscriber 与 take/validation/callback 分发基础 | 最小 sub 接收 smoke |
| IM-05-01 | Context 唯一 Executor 共享调度控制块、wrapper view、single spin owner、静态拓扑 snapshot | 双 spin Busy/状态查询小测试 |
| IM-05-02 | 每次 spin 局部 WaitSet、persistent guard、短 control mutex 下 reset/trigger | barrier pretrigger/reset 小测试 |
| IM-05-03 | RR scan/batch、spin_once 推进/idle timeout/sticky stop 返回路径、`is_stopped()`、deadline sweep | 小规模 RR/spin_once/stop 单测 |
| IM-05-04 | Sticky stop/reset、idle/running sweep、close/drain、无跨 Context 拓扑 | stop/reset/close 竞争小测试（必要时定向 TSan/ASan） |
| IM-05-05 | 完整生命周期/故障/竞态回归基础与 sanitizer 接口 | 本阶段核心路径定向回归；全量后面统一跑 |

### Phase 4：Server/Client 请求—响应（IM-06）

| 任务 | 内容 | 开发期必要测试 |
| --- | --- | --- |
| IM-06-01 | Server/Client pair 创建、ServiceTraits wire name、sample identity | 最小请求/响应 smoke、pair rollback |
| IM-06-02 | Client pending/preallocated capacity/写入/commit 与本地取消 | 容量/pending/cancel 小单测 |
| IM-06-03 | deadline-first terminal arbitration、cancel、CV wait/result、stop/close/reset | 小规模终态竞争/超时/CV smoke |
| IM-06-04 | Server 接收/串行 handler/响应发送/错误处理 | 最小 Server handler smoke |
| IM-06-05 | 多 Client/foreign/late/dup/错误响应、wait_for_service、停止/清理 | 两 Client 小规模关联、foreign 过滤、wait_for_service 状态小测试 |

### Phase 5：Python 绑定与生命周期（IM-07，deferred/out of V1 scope）

> D-26：自动生成 Python 类型绑定及相关 tasks 为 deferred；以下保留设计方向，不作为当前 V1 交付门禁。

| 任务 | 内容 | 开发期必要测试 |
| --- | --- | --- |
| IM-07-01 | `dclpy` facade、`dclpy._dclpy` 模块、错误映射、`Executor::is_stopped()` Python 接口 | 最小 import/类型/错误/API smoke |
| IM-07-02 | pybind typed factory、weak slot/GC 生命周期、callback 线程/stop/close 基础 | 少量循环 GC/阻塞 callback/close 小测试 |
| IM-07-03 | Python 生成类型/Service 绑定、setter 校验/值拷贝语义 | 最小生成类型/字段 setter/Python↔C++ 类型 smoke |
| IM-07-04 | Python scope 子模块/`__init__.pyi`/ABI 校验/canonical class 共享 | 两种 import 顺序/包布局 smoke |
| IM-07-05 | Python Topic/Server/Client 组合 smoke 与错误/信号路径 | 最小 Python 端到端 smoke |
| IM-07-06 | Python Server/Client 请求终态/超时/cancel/stop/close 集成 | 最小请求终态 smoke |
| IM-07-07 | Python 安装/卸载与解释器退出/多线程回归基础 | 最小安装/子进程退出 smoke；完整矩阵留最终阶段 |

### Phase 6：文档、示例与安装/导出（IM-08）

| 任务 | 内容 | 开发期必要测试 |
| --- | --- | --- |
| IM-08-01 | C++ install + 官方生成 `PubSubType` 直接使用 Topic/Server 示例；包含 ROS 2 消息包 `examples/ros2/interfaces/dcl_example_interfaces`（参考 Humble `example_interfaces`）与 talker/listener、AddTwoInts server/client | 示例编译/运行最小 smoke |
| IM-08-02 | deferred/out of V1：Python 自动生成类型示例 | 不作当前 V1 门禁 |
| IM-08-03 | `docs/ros2-msg-srv.md` 官方工具转换/直接消费指南与 `convert_ros.py` 薄封装示例 | 文档示例命令与本机官方工具 smoke |
| IM-08-04 | 安装/发布说明、构建矩阵与用户工作流验证 | 干净安装/README 快速路径 smoke |

### Phase 7：完整测试、资格验证与性能（IM-09）— 开发完成后统一执行

| 任务 | 内容 | 最终验证 |
| --- | --- | --- |
| IM-09-01 | 安装后 Topic/Server-Client 全矩阵（含 Humble 与官方工具生成 C++ fixtures；Python 自动类型生成 deferred） | 实际 payload/identity/负向矩阵 |
| IM-09-02 | 物理双机隔离 UDP/domain/QoS 资格 | 重新授权环境执行，不使用真实机器人控制 |
| IM-09-03 | 故障注入/生命周期/GIL/sanitizer 独立回归 | ASan/UBSan/TSan 全量目标回归 |
| IM-09-04 | Stock vs installed DCL C++/Python 666Hz baseline/load/stress | 30min×3 + 压力组 + RSS/CPU/latency/stop，D-21 阈值 |
| IM-09-05 | 需求覆盖与缺陷关闭独立测试报告 | 全需求/全 case 证据与残余缺陷报告 |

### Phase 8：发布候选、SBOM 与最终审查（IM-10）

| 任务 | 内容 | 最终验证 |
| --- | --- | --- |
| IM-10-01 | Release candidate `dclcpp` 打包/clean install（D-26：不打包 `dcl-idl`/自动 Python 类型包） | clean install/uninstall、ABI/SONAME/符号、依赖/许可证/hash；CycloneDX 1.5 JSON SBOM |
| IM-10-02 | 独立代码/设计审查与发布资格 | 全 P0/P1 关闭、实际产物回归、无 legacy/shim |
| IM-10-03 | Release manifest/用户指南/版本/可复现构建归档 | 精确产物/版本/校验和、可复现构建日志、已知限制、批准记录 |

## 6. 里程碑与进度记录方式

- 每完成一个 Phase（或关键任务）：
  1. 运行该阶段“开发期必要测试”；
  2. 记录简短进度摘要（任务 ID、文件变更、必要测试结果、未解决问题/阻塞）；
  3. 只有触发第 2.2 节事件才向用户请求决策；
  4. 全部实现完成并达到可运行状态后，统一进入 Phase 7/8 全面测试与资格验证（不提前用局部测试宣称最终 PASS）。
- 当前测试进度（2026-12-27）：已完成按领域拆分的 C++/Python 功能与并发测试、C++↔Python 互通、ASan/UBSan、Python 3.10/3.12 双版本与 CPack TGZ/ZIP 发布包验证；详情与残余限制见 `docs/test-report.md`。本轮修复了并发 Client 请求响应先于提交到达的竞态与 `wait_for_service(None)` 关闭瞬态错误处理；TSan 结果受本机 libstdc++ `wait_until` 拦截缺口及 Fast DDS 未插桩限制。
- 当前下一步：补齐 `dclpy` 类型接入/测试与文档同步；完整 `dcl-idl`/自动 Python 类型生成仍 deferred；正式资格矩阵（30min×3 性能、物理双机、外部 ROS 2 wire、SBOM/可复现构建）待后续执行。
- 证据目录建议继续按任务记录：`/home/siyuey/workspace/dcl-mini-qualification/20261226/<im-task-id>/run/`；仓库内只保留必要的测试驱动/源码，不提交生成日志和构建目录。

## 7. 最终完成定义（DoD）

V1 开发完成的判断必须同时满足：

1. D-26 调整后的 V1 active IM 任务（不含 deferred 的完整生成器/自动 Python 类型生成任务）实现/文档/证据完成；
2. 所有 DCL 公共 header 零 SDK 暴露，C++ 公共 API 与 `docs/dcl.md` D-26 合同一致，生成的 stock C++ `*PubSubType` 可直接作为模板参数；
3. 目标 ROS 2 Humble 环境（不固定库版本）上的 G-BUILD/G-API/G-TOPIC/G-SVC/G-LIFE/G-WIRE/G-PERF/G-REL 全部有可复核证据；
4. `docs/ros2-msg-srv.md` 与 `tools/ros2/convert_ros.py` 的官方工具转换 smoke、生成 `*PubSubType` 直接编译/通信验证通过；GEN-01..13/G-IDL 为 deferred，不冒充通过；
5. 全量 sanitizer、性能 30min×3、clean install/uninstall、CycloneDX 1.5 JSON SBOM、许可证/可复现构建、版本/SONAME 核对完成；
6. 历史 pinned 证据与目标 Humble 环境证据边界清晰，未测项不得标 PASS；
7. 独立审查/发布批准记录完成，残余限制如实记录。
