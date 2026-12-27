# DCL 设计文档

> **文档版本/状态**：MD-V1-R3 · 工程设计候选（未冻结）
> **日期**：2026-12-26
> **设计/项目名**：DCL（DDS Client Library）
> **代码接口名**：C++ `dclcpp`（namespace / `include/dclcpp/` / CMake 包、目标 `dclcpp::dclcpp`）；Python `dclpy`（import 包、`dclpy._dclpy` 扩展）
> **唯一设计 Authority**：本文件是 DCL 的唯一规范性设计说明。`docs/engineering-readiness-review.md` 是审查与决策历史记录，不构成设计 Authority；动态状态、证据与任务追踪以 §8 与附录 B/C 为准。

本文面向 DCL 的架构、实现、验证和评审人员，按“需求 → 架构 → 公共接口 → 运行时合同 → 生命周期与错误 → IDL 生成 → 构建与工程质量 → 验证与治理”组织。规范用语：**必须**表示强制要求，**应当**表示除非有记录理由否则必须遵守，**可以**表示可选。需求 ID（`MD-Fxx.x`、`MD-Qxx`）、测试 case ID（如 `TOP-01`）、风险 ID（`R-01..13`）、实施任务 ID（`IM-xx-xx`）与决策 ID（`D-01..D-25`）在全文档保持稳定；各自的总目录/追踪表见附录 A、附录 B 与 §8.4。

**术语与缩写**

| 术语 | 本文含义 |
| --- | --- |
| DDS / RTPS | 数据分发服务及其实时发布订阅线协议；使用目标 ROS 2 Humble 环境自带的 Fast DDS 库作为底层 DDS SDK（不固定具体版本，D-24） |
| CDR | Common Data Representation，DDS 样本的序列化表示；类型名、布局与 CDR 表示必须与 peer 兼容 |
| GUID / sequence | DDS writer/reader 身份与样本序号；Server 响应仅按两者与本地 pending 精确关联 |
| QoS | Reliability/Durability/KEEP_LAST/资源与时长限制字段等通信质量配置；非全部 DDS QoS 都暴露为公共 API |
| pending / terminal | 已接受但未完成的请求状态，以及 Succeeded/TimedOut/Cancelled/Stopped/Failed 等不可逆终态 |
| owner-input fingerprint | 构建期 owner/输入摘要（如 `type_identifier`），仅用于本地一致性与依赖校验，不进入 wire |
| Server/Client request/response pairing | 显式绑定 request/response topic 名称与 Request/Response 两个业务 struct 的构建清单；不是新的 wire 类型 |
| `ServiceTraits` | 本文对 Server/Client 的 Request/Response 静态 alias pair 的简称；不是独立模板或基类 |
| QoS 限制字段 | `QoS::max_samples` / `max_instances` / `max_samples_per_instance` / `max_blocking_time`；0 表示未配置并使用工程默认，见 §3.6 |
| ROS 2 msg/srv 转换 | 使用官方 `rosidl translate`/`rosidl_adapter` 将 `.msg`/`.srv` 转为 OMG IDL，再用官方 `fastddsgen -typeros2` 生成 stock C++；`tools/ros2/convert_ros.py` 仅为薄封装；DCL 直接消费生成的 `*PubSubType`，见 §6 |
| GIL | Python 全局解释器锁；dclcpp 不持 GIL，跨 Python 边界按 §5.4 显式获取/释放 |

> **D-26 类型接入简化提示**：自 D-26 起，V1 不实现完整 `dcl-idl`/`dclcpp_generate_types`、clean public value class/adapter emitter、manifest/原子发布或自动 Python 类型生成；ROS 2 `.msg`/`.srv` 由外部官方 `rosidl translate`/`rosidl_adapter` 转为 IDL，再由外部官方 `fastddsgen -typeros2` 生成 stock C++。DCL 公共模板直接以生成的 `*PubSubType` 为模板参数；应用不需要 `TypeTraits`/`MessageType` 胶水文件。下文凡涉及完整生成器/自动 Python 类型的段落均标记 deferred 或属于历史资格记录。

> **当前基线提示**：本文为 MD-V1-R3 工程设计候选（未冻结）。DC-01～DC-06 为 R3 收敛候选；PC-01..PC-09 设计级收口证据见 §8.4/B.2 与附录 C.6–C.12（PC-01..PC-03 预检、PC-04 授权物理双机、PC-05 依赖/预算/排期、PC-06 生成器/桥接/转换器、PC-07 运行时/生命周期/Server/Executor/Python、PC-08 SDK/ABI/性能、PC-09 DC-07 预检清单/缺口报告）。R-01～09、R-11～13 已完成设计级收口并按用户批准 D-23 映射实现阶段门禁；R-10 保持限定物理环境/原型对象 PASS；DC-05 设计级收口完成；R2 预检 REJECTED 仅作历史记录，DC-07 独立审查仍 NOT STARTED（预检证据包已备，不能由文档宣称 PASS）。本文件不改变任何正式实现/发行资格；生产代码实施尚未获批准。DDS 基线为 ROS 2 Humble 自带 Fast DDS/Fast CDR/foonathan 系统库（不固定具体版本；当前主机实测 Fast DDS 2.6.10 / Fast CDR 1.0.24 / foonathan-memory-vendor 1.2.0 仅作环境记录，D-24），Fast DDS-Gen 版本同样不固定（使用环境可用官方 Gen 并验证兼容性）；`dclcpp` + 自有 pybind11 绑定 `dclpy`、IDL-first、Topic 与 Server/Client 通信、ROS 2 Humble wire-only（ROS 2 msg/srv 仅 build-time 转换）。

**文档地图**

| 目标 | 章节 |
| --- | --- |
| 产品范围、需求与依赖基线 | §1 |
| 分层、所有权、资源边界、系统不变量 | §2 |
| C++/Python 公共 API、命名、QoS 与创建事务 | §3 |
| Topic 与 Server/Client 通信协议与 Executor 运行时 | §4 |
| 生命周期、关闭、错误与 Python/GIL 边界 | §5 |
| IDL 生成、类型 traits、语言绑定与生成工具 | §6 |
| 工程目录、构建、安装与质量规范 | §7 |
| 测试 Gate、性能计划、风险台账、DC-07 治理 | §8 |
| 逐 ID 测试用例目录、实施任务/追踪矩阵、历史证据 | 附录 A / B / C |

---

## 1. 概述、需求与范围

本章定义 DCL 的产品定位、目标用户、工作流、必须满足的功能与非功能需求、非目标及依赖基线。后续章节中的架构与实现合同都以此范围为边界；需求编号在附录 B 中追踪到设计条款、测试用例与实施任务。

### 1.1 文档定位与权威

- 本文件是 DCL 的唯一设计 Authority。
- `docs/engineering-readiness-review.md` 仅保留为审查、决策与历史处理记录（当前 D-01..D-25 决策见 §8.4）；它不是新的设计规范。
- 项目/仓库名为 DCL（DDS Client Library）；代码接口名为 C++ `dclcpp`、Python `dclpy`。
- 公共 C++ 头文件只依赖 C++17 标准库，不 include 或声明 Fast DDS/Fast CDR 类型；生成业务公共头的边界见 §2.3 与 §6。
- 设计原则：功能范围小但范围内合同完整；不削减异常处理、并发、资源释放、测试、诊断、安装和质量要求；直接基于 Fast DDS，保持单一 `dclcpp` 实现和单一 `dclpy` 绑定；不引入 C ABI、动态类型、通用中间件层或跨版本适配层；一份机制一个 Authority，状态与过程证据集中在 §8 和附录 C；正式开发准入必须经过 DC-07，原型 PASS 不等于生产系统 PASS。

### 1.2 产品定位与目标用户

DCL（DDS Client Library）是面向机器人及通用设备通信的轻量静态类型 DDS 客户端库。类型来源使用官方工具链：ROS 2 `.msg`/`.srv` 由官方 `rosidl translate`/`rosidl_adapter` 转为 OMG IDL，再由官方 `fastddsgen -typeros2` 生成 Fast DDS stock C++ 类型与 `PubSubType`。DCL 公共 C++ 模板直接以生成的 `PubSubType` 类作为模板参数（通过 `PubSubType::type` 取得消息数据类），不生成第二套 clean value class 或 DCL 胶水代码，也不需要用户手写 `TypeTraits`/`MessageType`。库本身不依赖 ROS 2 runtime、不实现 ROS 2 名称解析/Graph；产品采用 wire-first：通过匹配的 DDS type name、topic 名称、CDR 与 QoS 与 Fast DDS/ROS 2 Humble peer 完成 Topic 与 Server/Client 互通。`dclcpp` 公共头保持零 Fast DDS/Fast CDR include/类型；应用自行包含生成的 stock C++ 头并链接目标系统 Fast DDS/Fast CDR。完整 `dcl-idl` 生成器、clean public value class emitter、自动 Python 类型生成不在 V1 范围（deferred）。

| 用户 | 主要工作 | 产品责任 |
| --- | --- | --- |
| C++ 应用开发者 | 使用官方工具生成 stock C++ 类型；以生成的 `PubSubType` 作为 DCL 模板参数；发布/订阅、查询/配置设备 | 无需手写 DDS entity 生命周期、关联协议或序列化，也无需手写 DCL TypeTraits/胶水 |
| Python 应用开发者 | `dclpy` runtime 设计保留；IDL 自动生成 Python 类型绑定 deferred/out of V1 | 无需独立 Python DDS runtime；当前 V1 聚焦 C++ 路径 |
| 类型开发者 | 用官方 `rosidl_adapter`/`fastddsgen -typeros2` 生成 stock C++ 类型，或手写匹配 OMG IDL | 不使用自研 IDL/ROS parser；类型生成工具由环境提供，不随 DCL 打包 |
| 集成与运维人员 | 指定 domain、网络 profile、QoS、核对 peer 与实际通信、关闭服务 | Fast DDS 配置与基本匹配/异常诊断；不提供网络管理工具 |

### 1.3 使用场景与工作流

| 场景 | 输入与流程 | 成功观察 | 非保证 |
| --- | --- | --- | --- |
| SC-01 高频机器人状态 | 真实 LowState IDL；域 75，1.5ms 周期；C++ driver ↔ C++/Python consumer；显式 DDS topic 名称 | 正确字段、序列号、节拍和关闭；可靠模式与 BE 分别测量 | 不承诺硬实时/零丢包 |
| SC-02 指令 Topic | 真实 LowCmd IDL，显式 DDS topic 名称与 QoS；应用发布 | peer 收到正确 typed payload；publish 只表示 DDS 本地接受 | 不承诺物理执行或安全控制 |
| SC-03 查询/配置 Server | 自定义 Request/Response IDL；一个服务端，至少两个客户端并发，单 Client 多请求 | 每项响应正确关联且一次终态；timeout/cancel 可观测 | 无远端取消、重试、事务或 exactly-once |
| SC-04 Humble wire | 用官方 `rosidl translate`/`rosidl_adapter` 将 ROS 2 `.msg`/`.srv` 转为 IDL，再用官方 `fastddsgen -typeros2` 生成 stock C++；与 rmw_fastrtps_cpp peer 互通 Topic/Server/Client | 名称、类型、序列化、QoS、identity 一致，实际 payload oracle | 不承诺 ROS graph/CLI 可见；`.action`、运行时任意 ROSIDL 类型和自动 topic 名称拼接不支持 |
| SC-05 类型接入 | 官方工具生成 stock C++ → 应用直接包含并作为 DCL 模板参数编译 → 通信 → 显式关闭 | 无需 DCL 胶水；生成头由应用自行链接 Fast DDS/Fast CDR；错误可定位 | V1 不提供自动业务包生成器/安装器；不要求 runtime 安装 ROS |
| SC-06 多节点/资源隔离 | 同 Context 多 Node；多个 Context、不同 domain；反复创建/关闭 | 一个 Context 的关闭不破坏其他 Context；无 stale callback | 不提供自动跨域路由 |

开发者工作流：安装 dclcpp 与目标 Fast DDS/Fast CDR SDK → 用官方 `rosidl translate`/`rosidl_adapter` 将 ROS 2 `.msg`/`.srv` 转为 IDL（或直接准备 OMG IDL）→ 用官方 `fastddsgen -typeros2` 生成 stock C++ 类型与 `PubSubType`（可使用 `tools/ros2/convert_ros.py` 薄封装）→ 应用直接包含生成头并以生成的 `PubSubType` 作为 DCL 模板参数 → 创建 Context(domain/profile) → 创建 Node 和 typed endpoint → 同 Context 共享 Executor 调度 add/spin 或 spin_once → 完成通信 → request_stop → spin 退出 / caller join → idle close/shutdown。只有 Publisher 的应用不需要 Executor；所有 reader callback 与 Client response 推进需要 Executor。应用必须显式处理失败、停止并释放资源；详细 API 见 §3，ROS 2 转换步骤见 §6 与 `docs/ros2-msg-srv.md`。

### 1.4 功能需求（MD-F）

每个细分 ID 有独立验收，父编号保留既有 MD-F 追踪关系。具体参数、错误与实现边界归 §3、§4 与 §6，不在本节重复定义竞争行为。

| ID | 功能行为 | 独立验收（实际结果，不只是 exit code） |
| --- | --- | --- |
| MD-F01.1 | Context domain（显式或 profile/默认）、Fast DDS profile；创建失败不能返回半初始化对象 | 合法/非法 domain、配置加载失败、构造各步骤故障注入；无残余 entity |
| MD-F01.2 | 同 Context 多 Node；多个 Context 独立；由 Context/Node 层级拥有 Fast DDS entities，drop 公共句柄不隐式关闭；静止时显式 shutdown / close 幂等 | 同名 Node、跨 domain 隔离、交错关闭、旧 handle 拒绝、逆序清理 |
| MD-F02.1 | V1 使用官方 Fast DDS-Gen `-typeros2` 生成的 stock C++ 类与 `PubSubType`，直接作为 DCL 模板参数，无需 DCL 胶水/TypeTraits；DCL 公共头零 Fast DDS/FastCDR include/类型暴露 | 官方生成类型编译、`PubSubType::type` 直接用于 Publisher/Subscriber/Client/Server、正确 ROS 2 DDS type name 与 CDR roundtrip；自动 clean C++/Python 类型生成 deferred/out of V1 |
| MD-F02.2 | 支持官方工具生成的跨包/嵌套类型与显式 Service Request/Response `PubSubType` 双模板参数；自动 Python 类型生成 deferred | 跨包 include 输入、同 basename msg/srv 输出不冲突、生成的 `*PubSubType` 可直接编译消费 |
| MD-F02.3 | C++ 直接使用官方 stock 类型，保持值和序列化语义；不提供额外 DCL 字段校验/转换副本 | 生成类字段/容器/CDR roundtrip 正确；应用自行做业务字段校验 |
| MD-F03.1 | Publisher typed 同步发布，明确 QoS、匹配数及 Fast DDS 失败 | 正确 payload、拒绝非法数据/已关闭对象；无假成功或私有重试 |
| MD-F03.2 | Subscriber typed callback，仅合法有效数据、单 take owner | C++/Python 四组双向；invalid sample 不回调；回调异常与关闭竞态 |
| MD-F04.1 | typed Server/Client，无私有 wire payload；请求响应双向 | 四语言组合及 Humble 两端角色；真实 payload 与身份检查 |
| MD-F04.2 | 多 Client、多 pending；本地 deadline、cancel、capacity、晚/重复/foreign 处理 | 2 Client ×100 重叠 sequence，全部唯一终态；立即响应/失败/容量/关闭注入，pending=0 |
| MD-F04.3 | wait_for_service 有界 advisory；Server handler 串行、异常可诊断 | 未匹配/匹配/停止/错误；不伪造响应、不保证 peer 随后执行 |
| MD-F05.1 | caller-driven single-thread Executor，每 Context 一个调度状态，可静止 add/remove、spin/spin_once、stop/reset 与 `is_stopped()` 查询；运行中 publish/send/cancel/stop 正常，拓扑修改 Busy | 单 spin owner、单回调；高频 reader 与 Server 公平推进；guard 竞态、idle timeout、sticky stop 查询、running topology 无副作用拒绝 |
| MD-F05.2 | 线程安全 publish/send/cancel/stop；caller stop/join 后安全同步关闭；运行中外部 close Busy、callback 内 WouldDeadlock | 外部线程竞争、running close 拒绝且无副作用、idle drain、close 后无 callback，cleanup failure 可诊断 |
| MD-F06.1 | 显式 DDS Topic 名称、Server/Client 显式 request/response Topic 名称；domain、Fast DDS 网络配置 | name 正负例、domain 隔离、真实跨物理机 UDP；不隐式加前缀 |
| MD-F06.2 | Reliability/Durability/KEEP_LAST/depth/有限 Fast DDS write blocking 与 resource limits；Durability 基线为 Volatile，TransientLocal 为显式 opt-in 的条件支持 | QoS offered/requested 矩阵、非法组合、状态与不兼容诊断（TOP-07）；TransientLocal history/resource 与匹配语义（TOP-08，资格通过前不标 PASS）；不提供 KEEP_ALL 便捷 API |
| MD-F07.1 | 与 ROS 2 Humble peer 的 Topic 与 Server/Client wire 双向互操作，无 ROS runtime | 兼容 OMG IDL（可手写或由转换工具生成）、预配置 peer、C++/Python、匹配与不匹配案例；同机与物理双机证据分离 |
| MD-F07.2 | `tools/ros2/convert_ros.py` 薄封装调用外部官方 `rosidl translate`/`rosidl_adapter` 与 `fastddsgen -typeros2`；不实现自研解析器、不打包 Java/Python/ROS；DCL 直接消费生成的 C++ | `.msg`/`.srv` 经官方工具生成 IDL 与 stock C++；type name 为 `pkg::msg::dds_::Msg_` / `pkg::srv::dds_::Srv_Request_`/`_Response_`；Wrapper 参数/缺失工具/退出码诊断正确；无 DCL 胶水文件 |
| MD-F08.1 | `dclcpp` SDK 安装/卸载；不提供 `dcl-idl`/`dclcpp_generate_types` generator 安装；Python runtime/自动生成类型 deferred/out of V1 | 干净消费端 `find_package(dclcpp)` 编译运行；不需要 Python/Java/Python 生成包 |
| MD-F08.2 | 示例、API 文档、ROS 2 `.msg`/`.srv` 官方工具转换步骤与极简脚本说明、配置与依赖说明 | 从空目录按 `docs/ros2-msg-srv.md` 执行官方转换并编译消费生成的 `PubSubType`；clean install |

### 1.5 非功能质量合同（MD-Q）

| ID | 约束 | 验收依据 |
| --- | --- | --- |
| MD-Q01 | 单一 `dclcpp` 实现，无动态 provider、ROS runtime、Fast DDS Python/SWIG、通用框架及上游补丁；公共头文件不暴露或 include Fast DDS/Fast CDR 类型 | dependency graph、链接审计、公共头 include/类型扫描、源码审查 |
| MD-Q02 | 父 owning RAII、reverse rollback、显式 idle close、禁止 UAF/callback-after-close；失败不能伪装成功 | lifecycle 状态/交错测试、ASan/UBSan/TSan，§5.1–5.3 合同 |
| MD-Q03 | 有界资源：DDS history/limits 约束 sample/instance 数量、有限 pending 与配置的 Fast DDS write blocking；无应用无限队列或 tombstone。计数上限不等于字节上限：unbounded string/sequence、序列化及 SDK 内部资源仍随合法 payload/peer 增长；不承诺任意输入下 RSS 恒定 | bounded input、pending high-water/清零、长期 RSS；非可信输入不宣称安全 |
| MD-Q04 | C++17、最小 API、职责单一，公共 C++ 头零 Fast DDS/FastCDR 暴露，Python 不复制业务逻辑；CMake 现代 target | 独立 header compile（无 SDK include、warnings）、public header scan、format/static analysis、人工 review |
| MD-Q05 | 1.5ms 双向代表负载；独立 C++/Python 与 stock baseline 比对 CPU/RSS/throughput/loss/latency/stop | 30min x3、warm-up、正常/混合压力、独立 host/profile；阈值待 Q-08 后确认（见 §8.2、§8.4），不自行承诺 SLA |
| MD-Q06 | 使用目标 ROS 2 Humble 环境提供的 Fast DDS/Fast CDR/foonathan 系统库（不固定具体版本）；Linux Ubuntu 22.04 amd64/Python3.10 首版资格；实际包版本、库路径/ABI/hash 可追溯 | clean build/consumer、记录目标 Humble SDK/Gen/CDR/runtime fingerprint；构建与运行解析同一组系统库；不承诺跨 Humble 版本适配、不引入多版本兼容 shim |
| MD-Q07 | 错误含 operation、context/endpoint、可获得的 Fast DDS 错误码（bool/null 结果无 Fast DDS 错误码时必须明确缺失）；异常 callback 不使进程无故退出 | 错误映射、失败注入、用户异常、QoS mismatch、cleanup failure；日志不默认输出业务 payload |
| MD-Q08 | 设计资格、正式实现验证、发布验证独立 | 真实日志/脚本/产物指纹、测试报告、独立 review；任何 prototype PASS 不替代产品验收 |

性能、安装包大小、源代码行数不预先写成虚假硬阈值。源代码初估 2350–4300 行为历史 ROM，按手写 `dclcpp`/`dclpy`/Binding/Emitter/CMake 分别复核；不包含测试、示例、生成或第三方，不将安全检查当作可裁剪成本。

### 1.6 明确非目标与范围边界

不提供：DynamicData、动态类型注册/远程 type lookup、TypeArchive/provider discovery、运行时 ROSIDL msg/srv/action（构建期使用外部官方 `rosidl_adapter` + `fastddsgen -typeros2`，见 §6；`.action` 不支持）、ROS Graph/CLI/Parameter/Action/Remapping/clock、MCAP/recording、DDS vendor 抽象、插件、C ABI、通用 RPC/自动 retry/远端 cancel、自动路由/桥接、Fast DDS 官方 bug 下游 patch、多版本 Fast DDS/Jazzy 适配、零拷贝 API、REST/GUI/独立后台运行服务。

不降低已选 Topic/Server/Client 的完整通信行为、静态类型注册、生命周期、并发安全、错误传播、测试安装与维护要求。DDS Security、硬实时、跨不可信网络以及安全关键控制认证不在承诺内。ARM64 为后续平台资格，不作为首版架构必需，不声称已支持。

**能力支持矩阵**

| 能力 / 特性 | V1 状态 | 合同位置 / 说明 |
| --- | --- | --- |
| Typed Topic（显式 DDS 名称） | 必需 | §3.5、§4.1；仅静态生成类型，不提供动态类型或通用字节 payload API |
| Typed Service（Request/Response pair，Client/Server endpoint） | 必需 | §4.2–§4.4；使用显式 request/response DDS topic；与 ROS 2 peer 互通要求名称/类型/QoS 匹配，不提供私有 RPC 协议或远端 cancel/自动 retry |
| QoS：Reliability、Durability、KEEP_LAST、depth、资源/时间限制字段 | 必需；`TransientLocal` 条件支持 | §3.6；`Volatile` 为基线，`TransientLocal` 需显式 opt-in 与 TOP-08 资格 |
| Keyed IDL（`@key`） | 条件支持 | §6.6–§6.7；由 Fast DDS PubSubType 实现 key hash；应用必须显式配置足够的 `QoS::max_instances` |
| 其他 DDS QoS（partitions、content filters、deadline、liveliness、ownership、lifespan 等） | 不支持为公共 API | 不通过 DCL 公共 API 暴露；除白名单/合同字段外不得依赖 XML profile 改变行为，见 §3.6–§3.7 |
| Keyed instance 操作、dispose/unregister/write-with-handle | 不支持为公共 API | 只处理 valid data sample；invalid/dispose/unregister 不伪装为业务 callback |
| DDS Security、partitions/内容过滤、跨不可信网络、硬实时 | 不支持 | §2.7；仅可信网络与受控部署 |
| XTypes / DynamicData / 动态发现/远程 schema 校验 | 不支持 | §3.5、§6.5；owner fingerprint 不是 wire schema 证明，不启用 XTypes 类型一致性 |
| IDL：module/struct、基础类型、string、array、sequence、enum、typedef、const、include、必要静态 annotations | 必需或按业务语料资格化 | §6.6；`@key` 等按实际语料列资格，未支持明确拒绝 |
| IDL：union、map、wstring、fixed point、bitset/bitmask、optional | 暂不支持 | 显式拒绝并给出诊断，不悄悄生成错误绑定 |
| ROSIDL msg/srv/action、ROS Graph/Parameter/Action/Remapping/clock | runtime 不支持；msg/srv 由外部官方工具 build-time 转换 | DCL runtime 不依赖 ROS；`.msg`/`.srv` 由官方 `rosidl translate`/`rosidl_adapter` + `fastddsgen -typeros2` 生成 stock C++，`convert_ros.py` 仅薄封装；`.action`、ROS Graph/CLI/Parameter/Remapping/clock 不支持；不承诺 ROS 工具发现 DCL endpoint |
| 平台：Ubuntu 22.04 amd64 / GCC 11.4 / CMake 3.22 / Python 3.10 | 首个资格平台 | ARM64、Windows、macOS、其他 Python 版本不在 V1 承诺内 |

### 1.7 依赖与发行基线

| 项目 | 当前设计决策 |
| --- | --- |
| Fast DDS | 跟随目标 ROS 2 Humble 环境自带版本（不固定具体版本，D-24）；当前主机实测 `ros-humble-fastrtps 2.6.10-1jammy`（`libfastrtps.so.2.6.10`），仅作环境记录；构建/运行记录实际包版本、SONAME、hash 与库路径；历史 pinned 2.6.9 仅为 PC-05/PC-08 历史证据 |
| Fast CDR | 跟随目标 ROS 2 Humble 环境自带版本（不固定具体版本，D-24）；当前主机实测 `ros-humble-fastcdr 1.0.24-2jammy`（`libfastcdr.so.1.0.24`），仅作环境记录；历史 pinned 1.0.28 仅为 PC-05/PC-08 历史证据；PC-04 中 DCL 侧使用历史 pinned 2.6.9+1.0.28、对端为当时宿主 Humble 2.6.10+1.0.24 peer，仅证明 wire 互通，不证明目标 Humble 运行时基线 |
| foonathan_memory | 跟随目标 ROS 2 Humble 环境自带版本（不固定具体版本，D-24）；当前主机实测 `ros-humble-foonathan-memory-vendor 1.2.0-3jammy`（提供 `libfoonathan_memory-0.7.1.a`，仅作环境记录）；记录实际版本/hash/许可证 |
| Fast DDS-Gen | 不固定版本（D-24）；使用环境可用的官方 Fast DDS-Gen jar，配置/构建时记录版本、jar SHA256 并验证其 IDL parser/AST/生成代码与当前生成合同的兼容性，不兼容或缺席 fail closed；现有 Gen 2.1.3（SHA256 `71916341...`）仅为历史已验证实例，不是版本锁定要求；OpenJDK 仅生成端 |
| C++/Python | C++17；Python 3.10.12 + pybind11 2.9.1-2；IDL 默认同时生成 C++ 与 Python；C++ 消费不需要加载 Python 扩展；D-24 仅调整 Fast DDS 相关库/Gen 版本策略，构建/生成记录实际工具版本 |
| OS/ABI | Ubuntu 22.04 amd64；资格主机当前为 Ubuntu 22.04.5/GCC 11.4.0-1ubuntu1~22.04.5；PC-05 的 pinned SDK 构建编译器观察（GCC 11.4.0-1ubuntu1~22.04.3）仅为历史证据（PC-08 C.11），不自动承诺其他版本 |
| 系统依赖 | `libssl3 3.0.2-0ubuntu1.31`、`libtinyxml2-9 9.0.0+dfsg-3`、`libc6 2.35-0ubuntu3.20`、`libstdc++6 12.3.0-1ubuntu1~22.04.5`、CPython 3.10.12；PC-05 完整 pin/commit/SHA256/许可证清单为历史快照，目标 Humble 环境实际包版本/hash 与正式发行 SBOM 由 IM-01/IM-10 固化 |
| ROS | 仅 Humble 测试 peer 与目标 DDS 系统库来源；DCL runtime 只使用目标 ROS 2 Humble 提供的 Fast DDS/Fast CDR/foonathan 库与头文件，不链接/不依赖 `rclcpp`/`rmw`/`rosidl`/`rcl` 等 ROS runtime；类型生成阶段可由环境外部官方 `rosidl translate`/`rosidl_adapter` 与 `fastddsgen -typeros2` 完成，不随 DCL 打包 |

EV-26 与 PC-05/PC-08 在历史独立 pinned SDK（Fast DDS 2.6.9 + Fast CDR 1.0.28 + foonathan_memory 0.7.1、Gen 2.1.3）上完成独立 SDK、C++ consumer、Python typed Fast DDS communication、clean ldd/ABI/retcode smoke 与源级重建验证；原 build vendor 依赖已定位。D-24 调整后这些结果仅作为历史/环境限定证据，不证明目标 ROS 2 Humble 自带库或环境 Gen 版本；正式验证须在目标环境记录实际包版本、库路径/hash/ABI 并重验（含 clean build/consumer、SBOM、ABI/version、clean-install 与可复现构建），归 IM-01/IM-10/G-REL 门禁，不能以历史 PC 预检冒充产品发行资格。

**支持包络与发布平台政策**

- V1 首个交付资格为 Ubuntu 22.04 amd64、GCC 11.4、CMake 3.22、Python 3.10；其他 OS、架构或编译器版本在独立资格证据前不承诺，不支持多版本 Fast DDS 适配。
- 支持包络按“单进程多 Context / 同 Context 多 Node / 多语言进程互联”设计；容量、吞吐、延迟和 RSS 预算在 Q-08 与 DC-07 按 §8.2 的 benchmark 确定，不在设计文档中预先写成虚假 SLA。
- 适用：需要自定义静态 IDL、C++/Python 共享 DCL 语义、显式资源生命周期和 ROS 2 Humble wire 互操作的机器人/设备应用；不适用：安全关键控制认证、硬实时、公网/不可信网络、需要 ROS Graph/rclcpp API/ABI 兼容或动态类型的应用。

### 1.8 需求权威与追踪约定

本文件是产品需求、架构、API、生成、构建与验证的唯一权威入口。每条 `MD-F`/`MD-Q` 必须在附录 B.1 中有设计条款引用、风险/测试 case 与实施任务；每个测试 case 的定义与验收 oracle 在附录 A；每个实施任务的工作范围、前置与退出证据在附录 B.2；当前资格状态、风险与决策见 §8.4。任何扩大产品范围或改变基线版本的变更都必须由用户确认并更新相应需求 ID；同一机制的事实冲突不得在不同章节各写一份，应回到唯一对应章节修订并更新引用。

## 2. 系统架构

本章定义 DCL 的分层、模块边界、公开头与 Fast DDS 依赖隔离、所有权/静止拓扑、执行域、数据与控制路径以及系统级不变量。

### 2.1 架构决策与设计原则

采用单一 `dclcpp` C++ 库 + 自有 pybind11 绑定 `dclpy`。只保留 Fast DDS 实体、typed message 与请求响应机制，`dclcpp` 提供 C++ API；`dclpy` 是相同对象及行为的 Python 视图。Context/Node 是应用便捷抽象，不等于 rcl Context/Node；Executor 是单线程用户调度器，不建立通用调度平台。

```mermaid
flowchart TB
  CPP["C++ application"] --> API["C++17 public API"]
  PY["Python application"] --> B["pybind11 + minimal Python facade"]
  B --> API
  IDL["Business IDL"] --> GEN["Build-time: environment Fast DDS-Gen + Binding Emitter (C++ + Python)"]
  GEN --> TYPES["Clean public C++ types/traits + private PubSubType"]
  GEN --> BGEN["Generated Python bindings + typed factories"]
  BGEN --> B
  TYPES --> API
  API --> RUNTIME["DCL runtime: context / node / topic / server / executor"]
  RUNTIME --> DDS["Stock Fast DDS + Fast CDR (ROS 2 Humble system libs, private)"]
  DDS <--> NET["DDS peers / ROS 2 Humble wire"]
```

生成工具仅构建期使用，默认同时生成 C++ 与 Python 业务类型；dclcpp 不依赖 business schema、Python、Java 或 ROS。代码接口使用 `dclcpp`（C++）/`dclpy`（Python），项目名称保持 DCL；C++ 消费者不需要安装或加载 Python 扩展。公共 C++ 头文件不得 include 或声明 Fast DDS/Fast CDR 类型，重依赖仅存在于私有实现。C++ 公共头只依赖 C++17 标准库与 `include/dclcpp/` 内的不透明声明。

### 2.2 模块责任与复用策略

| 模块 | 直接复用 | 自研责任 / 不做 |
| --- | --- | --- |
| Context | DomainParticipantFactory/DomainParticipant、Publisher、Subscriber | 显式 domain、配置、生命周期、Fast DDS 对象一致性；无全局默认 Context |
| Node | 无对应 DDS Node | 轻量名称空间、endpoint factory、逻辑 owner；不发布 graph metadata |
| Typed Topic | TypeSupport、Topic、DataWriter、DataReader、QoS | 名称/类型检查、participant-local 唯一 Topic 与 endpoint 引用计数、typed publish/take；不维护动态类型仓库或独立数据封装。目标 ROS 2 Humble 自带 Fast DDS 在重复 create_topic 同名时返回 null、存在 Fast DDS endpoint 时 delete_topic 返回 PRECONDITION_NOT_MET（EV-15 历史实测，见附录 C.1；D-24 下以目标环境实际版本重验）；TypeSupport register 成功不证明 schema 等价 |
| Server / Client | 两个 Topic、DataWriter/DataReader、SampleIdentity、WriteParams | request/response topic 成组建立、关联、超时、pending map 与完成；不实现 RPC 序列化/Graph/远端取消 |
| Executor | WaitSet、StatusCondition、GuardCondition | 唯一 take/dispatch owner、wake/stop、deadline、有限批次与公平调度；不额外创建每 endpoint 工作线程或全局队列 |
| QoS / errors | Fast DDS（ROS 2 Humble 自带版本）QoS 和返回码 | 少量值类型、默认值、诊断及显式错误转换；不重建 DDS QoS 体系 |
| Type generation | Fast DDS-Gen 与其 IDL Parser AST | 生成工具封装、干净公共 C++ 头/traits、pybind11 emitter/stub、typed endpoint factory；默认同时生成 C++ 与 Python；不修改 parser 或写语法分析器 |
| Python | pybind11 | 同一 generated type/same DCL runtime；`dclpy` 运行时与 `dclpy._dclpy` 扩展；GIL/回调/异常/对象保活；不重复实现 Server/Client、Executor 或发现 |

### 2.3 逻辑组件与编译/依赖边界

| 逻辑组件 / 内部类候选 | 持有的数据 | 提供接口 / 依赖 | 禁止行为 |
| --- | --- | --- | --- |
| Context（内部实现：Context 内部控制块） | domain/options、Fast DDS participant/pub/sub、type/topic index、owned Node index 与唯一 Executor 共享调度控制块、control mutex | Context.create_node/shutdown；SDK factory；内部 acquire_topic | 全局默认 Context、跨 participant 复用 Fast DDS pointer |
| Node（内部实现：Node 内部控制块） | name、owned endpoint index、idle attached state | typed factory；Context maintenance 下 endpoint registration、close；不持 DDS Node | graph metadata、额外线程、按 Node name 构造 DDS type |
| Type/Topic、TypeManager/TopicManager | actual registered type name、auto local fingerprint、TypeSupport、Topic pointer、lease count | context-local typed acquire/release；TypeManager 管理类型注册表，TopicManager 管理 Topic 实体与引用计数；仅依赖 Fast DDS SDK 与生成的 `PubSubType` | 动态类型发现、按 type/address 猜 fingerprint、跨进程 registry |
| Publisher 内部控制块 / Subscriber 内部控制块 | Fast DDS writer/reader、Topic entry count、close flags、typed callback；由用户 owning handle 持有，Node 保存弱索引 | Context op admission、Fast DDS write/take；析构自动关闭并注销；Subscriber 仅 Executor 读取或 polling `subscribe` | 独立 sample queue、直接 Fast DDS listener callback |
| Client / Server（各含内部控制块） | 两个 TopicLease、Fast DDS request/response entities、身份、pending/handler | typed ServiceTraits、Fast DDS WaitSet reader dispatch、steady clock | 自定义请求 header、自动重试、per-client worker |
| ResponseFuture 共享控制块 | deadline、owned response/error、weak client link、CV | 请求观察/cancel，经同一 Client 内部控制块仲裁；terminal 后独立可读 | 自建 timer 线程、强引用回 Client 形成环 |
| Executor（共享调度控制块） | Context-owned unique scheduler、attached Nodes、local per-spin WaitSet、GuardCondition、spin owner、ready cursor、sticky stop | idle add/remove、caller dispatch loop、deadline scan、stop；Context control 保证拓扑稳定 | 全局调度器、每 endpoint worker、无限 mutation queue |
| Error/QoS/Options | 小型值类型、错误上下文；无 entity 所有权 | public config + internal mapping；标准库 + SDK | 日志框架、通用 Result ABI、可插拔 middleware |
| Generated stock C++ / PubSubType | 官方 Fast DDS-Gen 生成的数据类、`PubSubType`/`TopicDataType`、CDR 序列化；嵌套 `type` alias | 由应用直接编译，生成的 `*PubSubType` 直接作为 DCL 模板参数 | DCL 生成胶水、clean value class adapter、修改官方 generated C++ |
| Python binding / facade | Python GC-visible Slot owner、weak DCL binding adapter、typed generated factory | 同 `dclcpp` 运行时共享实例；GIL/lifetime adapter；不直接管 DDS，不使用 deferred reaper | 重复 Server/Client/Executor/timeout 算法 |

这些是职责划分，不等于每一项独立 shared library 或抽象基类；声明示例中的 `dds::Context`、`dds::Node`、`dds::Endpoint`、`dds::Executor`、`dds::ResponseFuture` 也只是内部桥接占位名，不构成公共 ABI。本文用 Context 内部控制块、Node 内部控制块、Endpoint 内部控制块、Executor 共享调度控制块、Client 内部控制块、Server 内部控制块、ResponseFuture 共享控制块等占位概念表示内部控制块，它们不是公共 API、不是用户状态机，也不要求实现使用这些具体类名；ROS 2 公共 API 同样不暴露逐实体 `*State` 类。内部可调度对象统一 `Waitable` 最小接口（`is_usable`、`add_to_wait_set`、`is_ready`、`execute`），仅 Executor 需要有限类型擦除（`weak_ptr<Waitable>`），typed 数据与用户接口仍保持编译期类型。优先用具体类、小型 RAII/lease、私有模板；不给每个内部类引入虚接口，除非实际异构 reader 调度需要。

**编译和运行依赖约束**

| Target | Public link/API | Private / build only | 禁止 |
| --- | --- | --- | --- |
| dclcpp::dclcpp | C++17 标准库与公共头 `include/dclcpp/`；公共头零 Fast DDS/FastCDR include/类型，仅暴露 `dclcpp` API 与不透明句柄 | 官方 fastrtps/fastcdr（PRIVATE）、内部控件/WaitSet/Fast DDS 桥接、标准线程库 | Fast DDS/FastCDR 进入 public include/link interface；Python、Java、ROS、业务 packages |
| generated C++ types | 官方 Fast DDS-Gen 输出（stock 数据类 + `PubSubType` + 序列化）作为应用构建输入；`PubSubType` 直接作为 DCL 模板参数 | 应用自行编译并链接 Fast DDS/Fast CDR；DCL 不生成/安装第二套类型 | DCL 完整生成器、clean public 类型/Python 生成 deferredDK、生成工具仅 build step | 安装官方 Gen/Fast DDS 类型或头；`dclcpp` 反向指向业务类型 |
| common `dclpy._dclpy` | `dclcpp::dclcpp` shared + pybind11/Python ABI；Python 公共 facade 为 `dclpy` | binding helper，Python signal/callable shim | statically duplicate dclcpp runtime/SDK |
| business `_types` | generated C++ shared + `dclpy` runtime shared | generated binder、common binding import | 业务 C++ 类型重复定义、重复注册 |
| generator | 默认生成 C++ + Python 产物；Gen jar + Java Emitter + CMake invocation | JDK/preprocessor only | 被运行时 `dclcpp` 加载或要求 |
| test/examples | 以上明确 targets | ROS Humble peer、pytest、sanitizer | 流入发布 runtime |

系统层 adapter 仅是 `dclcpp`、Python 绑定、构建期生成三个边界。任何新增 target/依赖须说明必要性、安装成本和测试责任。

### 2.4 Ownership、静止拓扑与资源归属

```mermaid
flowchart LR
  C["Context 内部控制块: Fast DDS owner"] --> DP["Participant + pub/sub"]
  C --> TI["Type/Topic index"]
  C -. "weak index" .-> N["Node 内部控制块"]
  N -. "weak index" .-> EP["Endpoint 内部控制块"]
  EP --> E["Fast DDS writer/reader"]
  EP --> N
  C --> EX["唯一 Executor 共享调度控制块"]
  EX -. "attached Node identity" .-> N
  H["Node owning handle / Endpoint owning handle"] --> N
  H --> EP
  X["Executor wrapper"] --> C
  X -. "weak view" .-> EX
  O["Context wrapper / active op"] --> C
  EP --> P["Pending map"]
  R["ResponseFuture handle"] --> RS["ResponseFuture 共享控制块: independent"]
  P --> RS
  RS -. "weak client" .-> EP
```

RAII ownership：Context 内部控制块强拥有 participant/pub/sub、type/topic index、唯一 Executor 共享调度控制块，Node 通过弱索引登记；public Context wrapper 强拥有 Context 内部控制块并在析构时无条件 shutdown。public Node wrapper 强拥有 Node 内部控制块；Node 内部控制块以弱引用索引 Endpoint；每个 Endpoint 内部控制块由用户 public owning `shared_ptr<Publisher/Subscriber/Client/Server>` 持有，并强持其 Node 内部控制块以保持父关系。最后一个 endpoint handle 释放时自动关闭 Fast DDS entity、释放 Topic lease 并从 Node 弱索引移除；Node/Context close/shutdown 仍可提前关闭并将现有 handle 置为 Closed。`close()` 是可选的显式提前关闭入口，`is_closed()` 不作为公共 endpoint/Node 接口。Context wrapper、Executor wrapper 和 active Fast DDS op strong-pin Context 内部控制块；Context 内部控制块不反持公共 wrapper，Executor 共享调度控制块不反持 Context，正常路径无 strong cycle；若 endpoint 在 callback/maintenance 中析构，资源清理进入 Context 有界 deferred cleanup，在安全维护点或 spin 退出后执行。ResponseFuture terminal snapshot 独立 Fast DDS owner。

Context 多 Node、多个 Context/domain 独立。一个 Context 一个 scheduler state；Executor(Context&) 获取该唯一 state 的 view，多个 view 不构成多个调度器，关闭任何 view 的 scheduler 使其它旧 views 失效；另一个 Context 有独立调度器。一个 Executor 不跨 Context。拓扑仅静止修改；spin 时实体、附属列表、指针稳定，运行中 create/add/remove/close 返回 Busy（callback WouldDeadlock），支持外部并发 publish/send/cancel/request_stop。停止后 caller 自行 join，再静止 close/reset/reconfigure。用户必须保持 Subscriber owning handle 才能继续接收（Node 仅弱索引）；Context/Node/Endpoint RAII ownership 清楚。详细行为、错误与例外归 §4.5–4.6、§5.1–5.3。

**资源归属与关闭条件**

| 资源 | 唯一责任者 | 删除前提 |
| --- | --- | --- |
| participant/pub/sub | Context 内部控制块 | 全部 child/Topic 已成功删除，pub/sub 后 participant |
| TypeSupport | Context type index | 注册后保留至 participant 删完 |
| Topic | Context TopicEntry | Fast DDS endpoint count 为零，删除成功移除；失败保留 |
| writer/reader | Node-owned Endpoint 内部控制块 | idle/no WaitSet、maintenance 禁入、已 admitted Fast DDS operations drain |
| WaitSet / condition | spin local scope / SDK reader | attach/detach 本次 spin 内；先 WaitSet 销毁再释放 spin owner；reader 之后才可删除 |
| Executor 共享调度控制块 | Context 内部控制块 | idle stop/sweep/detach；close 使 views inert；无独立调度线程 |
| ResponseFuture 共享控制块 | pending / ResponseFuture handle | 单终态、脱离 map；独立于 Fast DDS 生命周期 |
| C++ callable | Endpoint 内部控制块 | Fast DDS close/drain 成功后，锁外释放 |
| Python callable | Python Context 的 GC-visible Slot | 同 DCL close 确认后持 GIL 释放；DCL binding adapter 只 weak SlotHandle |

显式 cleanup failure 保留具体 pointer/dependency 与 owner，阻断继续创建/删除 parent；重试未完成步骤，正常 path 无 quarantine。最后 Context strong owner 析构失败的可诊断 fallback 由 §5.1–5.3，不能以非法 free 换“零残留”。

### 2.5 执行域与同步最小集合

| 域 | 责任 | 限制 |
| --- | --- | --- |
| 应用线程 | typed publish/send/cancel，idle topology，停止/等待 | 不在 callback 里同步等待/关闭 |
| Context control_mu + maintenance | admission count、spin owner、sticky stop、静止拓扑独占、guard | 不持锁运行 Fast DDS write/user code/GIL，不建 mutation/ack queue |
| Executor caller | 本地 WaitSet、轮转、take、deadline、串行 dispatch | 无后台线程、无 Fast DDS listener user callback |
| per writer / client pending mutex | Fast DDS write serialization + request terminal | 不持 DCL control lock/GIL/user code |
| ResponseFuture result mutex/CV | terminal snapshot 与 observation | 不反向取得 pending lock |
| Fast DDS threads | discovery/transport/history | 不访问 Python 或用户 callback |
| Python facade/GC owner | GIL、typed snapshot、weak adapter、显式 stop/join/close | 无 Fast DDS reaper/全局 Python holder registry |

只有一个 Context 独占拓扑门与 in-flight Fast DDS operation count；无需每 Node/Endpoint gate、generation/epoch、动态 detach ack、deferred cleanup owner；异构调度只使用最小 `Waitable`（condition/execute）与 Client deadline hook。保留实际必要的互斥和错误处理，不用代码行数裁剪安全检查。EV-19/20/21 证明部分机制在隔离原型/声明可行，完整运行合同仍由 §8.4 的风险台账追踪。

### 2.6 数据与控制路径

```mermaid
sequenceDiagram
  participant A as Application
  participant P as Typed Publisher
  participant D as Fast DDS (ROS 2 Humble)
  participant E as Executor
  participant S as Subscriber
  A->>P: publish(T)
  P->>D: Fast DDS write(&T)
  D-->>E: StatusCondition DATA_AVAILABLE
  E->>D: take_next_sample(T, SampleInfo)
  E->>S: valid typed value
  S->>A: callback(value)
```

策略：typed C++ 数据直接使用 Fast DDS-Gen 生成的 stock 数据类与 `PubSubType`，经 Fast DDS/CDR 默认序列化；不引入第二套 clean value class、字段转换适配器、CDR envelope、动态反射或二次 CDR。DCL 运行时不复制/转换消息值；跨 callback 的数据生命周期由应用按生成类型值语义处理。Python 自动类型生成 deferred。

```mermaid
sequenceDiagram
  participant C as Client
  participant RQ as Request DDS Topic
  participant S as Service
  participant RR as Reply DDS Topic
  C->>RQ: typed request + identity metadata
  RQ->>S: request and SampleInfo
  S->>S: user handler (Executor)
  S->>RR: typed response + related identity
  RR->>C: related SampleIdentity
  C->>C: correlate + complete once
```

Control path：Context/Node/entity create/close、Executor attach/detach/wakeup/stop。Data path：publish/take/dispatch、pending map。禁止将重型 lifecycle manager、通用 command framework 或每条 sample 通过通用消息总线传递引入 `dclcpp`。

### 2.7 Wire 与部署边界

- 所有 Topic 使用调用方给定的显式 DDS topic 名称，不在库内做前缀生成、名称拼接或 ROS 2 名称重写；Client/Server 显式接收 request/response 两个 DDS topic 名称，详见 §3.5。业务类型由用户提供 OMG IDL 或官方 `rosidl_adapter`/`rosidl translate` 从 ROS 2 `.msg`/`.srv` 转换后，经官方 `fastddsgen -typeros2` 生成 stock C++；DDS registered name、CDR representation、类型布局和 QoS 必须兼容。
- 与 ROS 2 Humble peer 互通时，由调用方选择与 peer 匹配的 DDS 名称、类型和 QoS（例如 ROS 2 约定的 `rt/`、`rq/`、`rr/` 名称）；官方 `rosidl_adapter`/`rosidl translate` + `fastddsgen -typeros2` 可在构建期生成兼容 stock C++（`tools/ros2/convert_ros.py` 仅薄封装）；DCL runtime 本身不实现 ROS 2 名称规则、ROS Graph 可见性或 ROS runtime 兼容。ROS 工具可能无法发现未发布 Graph 的 DDS endpoint；wire 路径需由明确类型与名称的 peer 验证。
- 运行：标准 UDP 可用网络和 Fast DDS transport。`dclcpp` 对所有 DataWriter/DataReader（含 Client/Server 两端）强制 `data_sharing().off()` 作为互操作合同；其余 Fast DDS transport、XML profile、接口白名单等由 Fast DDS 配置决定。V1 互操作测试采用明确的 common profile（data sharing off）；跨实际主机验证 UDP，不把同机 SHM 通过视为网络资格。
- 配置不自行实现 YAML/XML parser；可用 Fast DDS XML/profile（显式载入时失败即报告；不自动读取业务路径），`dclcpp` 必须确保自身 profile 无冲突并记录生效的最小参数；进程级一次性加载与拒绝规则见 §3.7。无环境变量或 ROS 配置的隐式强制依赖。
- Ubuntu 22.04 amd64 是首个交付资格；具体 SDK dependency fingerprint 由 §8.1 的 Gate 固定。ARM64 在独立实际目标上验证前不承诺。默认可信网络，未支持 DDS Security/公网发布。

### 2.8 系统不变量与架构退出条件

| ID | 不变量 | 验证入口 |
| --- | --- | --- |
| MD-I01 | 同一业务 typed 路径跨语言、不依赖 ROS | MD-F02/F07、UC-04/05/08；安装/link |
| MD-I02 | 单 participant ownership 与 child-before-parent teardown，无引用环 | MD-F01/Q02、UC-03/07 |
| MD-I03 | reader 一个 take owner，callback 单线程/gil 安全，禁止锁内 user code | MD-F05/Q02、UC-05/07 |
| MD-I04 | Server 完成一次且匹配正确，不被其他 Client/已超时消息完成 | MD-F04/Q03、UC-06 |
| MD-I05 | 不新增协议、动态类型、版本分支或上游补丁 | MD-F07/Q01/Q06、UC-01/08 |
| MD-I06 | 资源有界、错误可观测、Fast DDS 清理失败不伪装成功 | MD-Q02/Q03/Q07、UC-06/07/09 |
| MD-I07 | 性能以可重复 workload 与基线对比，不以行数降低质量 | MD-Q04/Q05/Q08、UC-09/10 |
| MD-I08 | 公共 C++ 头与 Python 绑定接口零 Fast DDS/Fast CDR include 与 Fast DDS 类型暴露；公共 C++ 头只用 C++17 标准库可独立编译 | MD-Q01/Q04；§8.1 G-BUILD/G-API；GEN-01/07、G-IDL-01/07 |

DC-02 退出：组件职责、依赖方向、文件边界、资源删除条件、执行域和不变量与 §1–§6 一致；Q-03、Q-06、Q-09 等关键机制取得证据，独立复审无 P0/P1。此 R3 为收敛候选；隔离探针不替代整体资格与 DC-07 冻结。

## 3. 公共 API、类型与 QoS 合同

本章定义 C++17 与 Python 公共接口、命名与公共头边界、C++/Python 类型映射、用户示例、Wire 名称、QoS 配置以及 Context/Node/TypeSupport 的创建事务。错误处理与线程/生命周期细节分别见 §4 与 §5，验收 case 定义见附录 A。

**用户可见保证与非保证速查**

| 主题 | 保证 | 非保证 / 边界 |
| --- | --- | --- |
| `publish` | 同步 Fast DDS write 成功表示本地 DDS writer 接受；非法 payload/已关闭对象被拒绝 | 不保证远端收到、不承诺顺序/延迟/实时 deadline、不自动重发或缓存 |
| `wait_for_service` | 有界返回当前 compatible matched 状态，超时返回 false | advisory；不保证匹配端点属于同一逻辑 server，也不保证下一次请求成功 |
| Server/Client | 每个已接受请求恰好一个本地终态；响应按 GUID/sequence 与本地 pending 关联 | 无远端取消、自动 retry、事务、exactly-once，也不保证远端未执行已本地取消的请求 |
| `Executor` | 单 caller 线程串行回调；所有 reader callback/response 推进需要 Executor | 无后台线程；回调时长与批量预算影响其他 reader 的推进，不承诺硬实时或严格全局 FIFO |
| 生命周期 | Endpoint owning handle 析构自动关闭；Node/Context shutdown 与可选 close() 幂等；cleanup failure 可诊断（close/shutdown 一次性完成关闭状态转换，不保留 cleanup_failed 重试状态）；callback/maintenance 中析构走 deferred cleanup | 最后 owner 析构的 fallback 不保证 Fast DDS 清理失败下零资源残留；不承诺任意并发下无 Busy |
| Python | `DclpyError` 携带稳定 `code`；字段值复制语义与 C++ 一致 | 回调普通异常只做本地诊断、不向 `spin()` 传播；无零拷贝、动态反射或任意字段初始化 |
| 诊断 | 错误可按 `ErrorCode` 机器分支（Fast DDS 基础码 + DCL 扩展），诊断不记录业务 payload | `what()` 文本不承诺稳定格式；V1 不提供日志框架或可配置 sink |

### 3.1 API 设计规则、代码命名与公共头边界

项目/设计名称为 **DCL**；代码中 C++ namespace/包名使用 `dclcpp`（公共头目录 `include/dclcpp/`，CMake 目标 `dclcpp::dclcpp`），Python 包名使用 `dclpy`。公共命名采用常见 C++/Python 约定（snake_case 函数/字段、PascalCase 类型）；API 设计参考 DDS/ROS 2 使用习惯，但不承诺 rcl API/ABI 兼容。只定义通信所需接口，不提供通用 Result 框架/类型擦除 factory。所有公开 C++ 头文件只依赖 C++17 标准库，**不得 include 或声明 Fast DDS/Fast CDR 头/类型**（如 `eprosima::*`、`TypeSupport`、`PubSubType`、`TopicDataType`）；typed 模板通过公共不透明 `dclcpp::MessageTypeDescriptor` 与导出的非模板桥接函数访问 `dclcpp` 内部实现。C++ API 类型名与声明是候选合同，DC-05 验证未闭合前不得作为已发布 ABI。

**公共接口目录与职责**

| 对象 | 核心接口（候选） | 合同 |
| --- | --- | --- |
| Context | Context(options), create_node(name), shutdown(), is_shutdown() | 允许多个独立实例；创建错误明确，无默认全局单例 |
| Node | get_name(), create_publisher<T>(topic_name, qos), create_subscriber<T>(topic_name, qos, callback), create_subscriber<T>(topic_name, qos)（polling）, create_client<ServiceT>(request_topic, response_topic, options), create_server<ServiceT>(request_topic, response_topic, handler, qos), close()（可选提前关闭） | 逻辑所有者；Node 名称不影响 DDS 名称/类型；无 ROS graph；Server 接收显式 request/response DDS topic 与 QoS |
| Publisher<T> | bool publish(const T&), get_subscriber_count(), get_qos(), get_topic_name(), close()（可选提前关闭） | synchronous Fast DDS write，返回 bool 表示本地提交是否成功；false 仅表示 writer 未接受该样本，非远端送达确认；closed/无效参数仍抛 Error |
| Subscriber<T> | subscribe(Message&, timeout=0), get_publisher_count(), get_qos(), get_topic_name(), close()（可选提前关闭） | callback 模式由 Executor 单一 take/dispatch owner；polling 模式由调用者通过 subscribe 读取；两种模式互斥；回调 const T& 仅在调用期间有效 |
| Client<ServiceT> | wait_for_service(timeout), service_is_ready(), async_send_request(req,timeout), get_request_topic_name(), get_response_topic_name(), close()（可选提前关闭） | 有界 pending，返回 ResponseFuture<Response>；异步完成；必须挂载在未停止的 Executor 上（见 §4.5–4.6） |
| Server<ServiceT> | get_request_topic_name(), get_response_topic_name(), close()（可选提前关闭） | request->response 的同步 handler，在 Executor 执行；无远端取消/自动重试 |
| ResponseFuture<R> | get(), wait_for(duration), cancel(), done() | 一次终态；等待超时与请求 deadline 分离；get 可抛 Error；本地 cancel 不撤销 wire |
| Executor | add_node(node), remove_node(node), spin(), spin_once(timeout), is_stopped(), request_stop(), reset_stop(), close() | caller-thread spin、无后台线程；一个 node 只能注册一次；`is_stopped()` 读取 sticky stop 且无副作用；阻塞调用边界见 §4.5–4.6 |
| QoS / Context::Options / Client<RequestType, ResponseType>::Options | 小型值类型 | 有明确默认值、合法性检查；创建/调用时按值快照，拒绝未知/不兼容组合；QoS 使用直接 `max_*`/`max_blocking_time` 字段，0 表示未配置默认 |

C++ endpoint 返回的 `std::shared_ptr<Publisher/Subscriber/Client/Server>` 是 owning handle：最后一个 handle 释放时自动关闭 Fast DDS entity、从 Node 注销并释放 Topic lease；Node 只保存 endpoint 弱引用，endpoint 内部强持有 Node 以保持父子控制块存活。Context 只保存 Node 弱引用，Context 析构时无条件 shutdown 并关闭仍存活的 Node/Endpoint；`close()` 保留为可选的提前关闭/错误报告入口，`is_closed()` 不再作为公共 endpoint/Node 接口（关闭后调用方法抛 `Closed`）。不暴露 Fast DDS entity 指针给应用。Client/Server 的模板参数直接是生成的 Request/Response `*PubSubType` 对，不要求独立 ServiceTraits/TypeTraits 类型。公共值类型保留在各自头文件（`qos.hpp`、`error.hpp`、`message.hpp`、`visibility.hpp`）；`include/dclcpp/dds.hpp` 是非模板桥接声明头，include 这些共享公共类型；公共 `Context`/`Node`/`Executor` 为薄 wrapper；内部 `src/` 直接使用这些基础值类型/桥接类型，仅禁止依赖公共 wrapper 头（`context.hpp`/`node.hpp`/`executor.hpp` 及 typed endpoint 头）；DCL 公共头不 include/声明 Fast DDS/Fast CDR 类型，应用生成的 stock C++ 头自行包含并链接 SDK。`QoS`、`Context::Options`、`Client<RequestType, ResponseType>::Options` 以值传递并在创建对应对象时复制快照；创建后修改原值对象不影响已经创建的 Context/Endpoint/Client。`create_subscriber` 要求显式传入 QoS（不提供隐式默认），避免用户在不知情的情况下接受默认接收历史和阻塞策略；`create_publisher` 默认 `QoS::reliable()`。

### 3.2 C++17 公共声明合同

当前公共 C++ 声明以 `include/dclcpp/` 实际头文件为准。核心类型参数不再是消息数据类 `T`，而是 Fast DDS-Gen 生成的 `PubSubType` 类；`PubSubType` 提供 Fast DDS `TopicDataType` 实现和嵌套 `using type = DataClass;`。DCL 公共头不包含 Fast DDS/Fast CDR 头，也不要求 `TypeTraits<T>` 或用户命名的 `MessageTypeDescriptor`；`dclcpp::MessageTypeDescriptor` 由 `message.hpp` 提供，供公共模板、`dds.hpp` 桥接声明和内部实现直接使用。

```cpp
namespace dclcpp {

using Duration = std::chrono::nanoseconds;
enum class Reliability { BestEffort, Reliable };
enum class Durability { Volatile, TransientLocal };
enum class ErrorCode { /* 与 include/dclcpp/dds.hpp 一致 */ };
enum class RequestState { Pending, Succeeded, TimedOut, Cancelled, Stopped, Failed };
struct QoS { /* reliability/durability/depth/max_* 字段 + reliable()/best_effort() */ };

class Context {
public:
    struct Options { std::optional<uint32_t> domain_id; std::string xml_path; std::string participant_profile; };
    explicit Context(Options options = {});
    std::shared_ptr<Node> create_node(std::string name);
    void shutdown();
    bool is_shutdown() const noexcept;
};

class Node {
public:
    const std::string& get_name() const noexcept;
    template <class MessageType>
    std::shared_ptr<Publisher<MessageType>> create_publisher(
        std::string topic_name, QoS qos = QoS::reliable(),
        typename Publisher<MessageType>::Options options = {});
    template <class MessageType>
    std::shared_ptr<Subscriber<MessageType>> create_subscriber(
        std::string topic_name, QoS qos,
        std::function<void(const typename MessageType::type&)> callback,
        typename Subscriber<MessageType>::Options options = {});
    template <class MessageType>
    std::shared_ptr<Subscriber<MessageType>> create_subscriber(
        std::string topic_name, QoS qos,
        typename Subscriber<MessageType>::Options options = {});
    template <class RequestType, class ResponseType>
    std::shared_ptr<Client<RequestType, ResponseType>> create_client(
        std::string request_topic, std::string response_topic,
        typename Client<RequestType, ResponseType>::Options options = {});
    template <class RequestType, class ResponseType>
    std::shared_ptr<Server<RequestType, ResponseType>> create_server(
        std::string request_topic, std::string response_topic,
        std::function<typename ResponseType::type(const typename RequestType::type&)> handler,
        QoS qos = QoS::reliable());
    void close();
};

template <class MessageType> class Publisher {
public:
    using Message = typename MessageType::type;
    bool publish(const Message& value);
    std::size_t get_subscriber_count() const;
    QoS get_qos() const;
    std::string get_topic_name() const;
    void close();
};

template <class MessageType> class Subscriber {
public:
    using Message = typename MessageType::type;
    bool subscribe(Message& out, Duration timeout = Duration::zero());
    std::size_t get_publisher_count() const;
    QoS get_qos() const;
    std::string get_topic_name() const;
    void close();
};

template <class RequestType, class ResponseType> class Client {
public:
    using Request = typename RequestType::type;
    using Response = typename ResponseType::type;
    struct Options { QoS qos; std::size_t pending = 64; Duration default_timeout = 1s; };
    bool wait_for_service(Duration timeout);
    bool service_is_ready() const;
    std::string get_request_topic_name() const;
    std::string get_response_topic_name() const;
    ResponseFuture<Response> async_send_request(const Request& value);
    ResponseFuture<Response> async_send_request(const Request& value, Duration timeout);
    void close();
};

template <class RequestType, class ResponseType> class Server {
public:
    using Request = typename RequestType::type;
    using Response = typename ResponseType::type;
    std::string get_request_topic_name() const;
    std::string get_response_topic_name() const;
    void close();
};

template <class R> class ResponseFuture {
public:
    R get() const;
    bool wait_for(Duration wait) const;
    bool cancel();
    bool done() const;
    RequestState state() const;
};

class Executor {
public:
    explicit Executor(Context& context);
    void add_node(std::shared_ptr<Node> node);
    void remove_node(const std::shared_ptr<Node>& node);
    void spin();
    void spin_once(Duration timeout);
    bool is_stopped() const noexcept;
    void request_stop();
    void reset_stop();
    void close();
    bool is_closed() const noexcept;
};

}  // namespace dclcpp
```

Node/Publisher/Subscriber/Client/Server/Executor 的生命周期、线程、错误与 QoS 合同沿用 §4–§5。类型相关语义：

- 模板参数 `MessageType` 是环境官方 Fast DDS-Gen `-typeros2` 生成的 `*PubSubType` 类；它必须提供嵌套 `type` 数据类和 Fast DDS `TopicDataType` 实现；
- 消息数据类 `typename MessageType::type` 就是 Fast DDS-Gen 生成的生成类（例如 `my_pkg::msg::Sample`），DCL 不生成干净包装类，也不做字段转换；
- DCL 不使用 `TypeTraits<T>`、常量 `dds_name`、用户 `type_identifier` 或 `validate`；运行时从实际生成的 `TopicDataType` 获取 wire type name，并在内部自动计算 64 位小写十六进制本地类型标识；
- 生成的 stock C++ 头可包含 Fast DDS/Fast CDR，并由应用直接编译；`include/dclcpp/` 公共头仍保持零 Fast DDS/Fast CDR 暴露。

### 3.3 Python API mapping

```py
from enum import Enum
from typing import Callable, Generic, Optional, TypeVar, Protocol
M = TypeVar("M")
Q = TypeVar("Q")
R = TypeVar("R")
T = TypeVar("T")
class Reliability(Enum):
    BEST_EFFORT = ...
    RELIABLE = ...
class Durability(Enum):
    VOLATILE = ...
    TRANSIENT_LOCAL = ...
class ErrorCode(Enum):
    OK = ...
    ERROR = ...
    UNSUPPORTED = ...
    BAD_PARAMETER = ...
    PRECONDITION_NOT_MET = ...
    OUT_OF_RESOURCES = ...
    NOT_ENABLED = ...
    IMMUTABLE_POLICY = ...
    INCONSISTENT_POLICY = ...
    ALREADY_DELETED = ...
    TIMEOUT = ...
    NO_DATA = ...
    ILLEGAL_OPERATION = ...
    NOT_ALLOWED_BY_SECURITY = ...
    CANCELLED = ...
    CLEANUP_FAILED = ...
class RequestState(Enum):
    PENDING = ...
    SUCCEEDED = ...
    TIMED_OUT = ...
    CANCELLED = ...
    STOPPED = ...
    FAILED = ...
class QoS:
    reliability: Reliability
    durability: Durability
    depth: int
    max_samples: int
    max_instances: int
    max_samples_per_instance: int
    max_blocking_time: float
    def __init__(self, reliability: Reliability = Reliability.RELIABLE,
                 durability: Durability = Durability.VOLATILE, depth: int = 10,
                 max_samples: int = 0,
                 max_instances: int = 0,
                 max_samples_per_instance: int = 0,
                 max_blocking_time: float = 0.0) -> None: ...
    @staticmethod
    def reliable(depth: int = 10) -> QoS: ...
    @staticmethod
    def best_effort(depth: int = 10) -> QoS: ...
class DclpyError(RuntimeError):
    @property
    def code(self) -> ErrorCode: ...
class ServiceType(Protocol[Q, R]):
    Request: type[Q]
    Response: type[R]
def init(*, domain_id: Optional[int] = None, xml_path: str = "",
         participant_profile: str = "") -> None: ...
def shutdown(*, context: Optional[Context] = None) -> None: ...
def ok(*, context: Optional[Context] = None) -> bool: ...
def create_node(node_name: str, *, context: Optional[Context] = None) -> Node: ...
def spin(node: Node, executor: Optional[Executor] = None) -> None: ...
def spin_once(node: Node, *, executor: Optional[Executor] = None,
              timeout_sec: Optional[float] = None) -> None: ...
def spin_until_future_complete(node: Node, future: ResponseFuture,
                               executor: Optional[Executor] = None,
                               timeout_sec: Optional[float] = None) -> None: ...
class Context:
    def __init__(self, domain_id: Optional[int] = None, *, xml_path: str = "",
                 participant_profile: str = "") -> None: ...
    def create_node(self, name: str) -> Node: ...
    def shutdown(self) -> None: ...
    def is_shutdown(self) -> bool: ...
    def __enter__(self) -> Context: ...
    def __exit__(self, exc_type, exc, tb) -> None: ...
class Node:
    def __init__(self, node_name: str, *, context: Optional[Context] = None) -> None: ...
    def get_name(self) -> str: ...
    def create_publisher(self, msg_type: type[M], topic_name: str,
                         qos: Union[QoS, int, None] = None) -> Publisher[M]: ...
    def create_subscriber(self, msg_type: type[M], topic_name: str,
                          callback: Optional[Callable[[M], None]],
                          qos: Union[QoS, int, None] = None) -> Subscriber[M]: ...
    def create_client(self, service_type: type[ServiceType[Q,R]],
                      request_topic: str, response_topic: str, *,
                      options: Optional[Client.Options] = None) -> Client[Q,R]: ...
    def create_server(self, service_type: type[ServiceType[Q,R]],
                      request_topic: str, response_topic: str,
                      callback: Callable[[Q, R], Optional[R]], *,
                      qos: Union[QoS, int, None] = None) -> Server[Q,R]: ...
    def destroy_publisher(self, publisher: Publisher) -> bool: ...
    def destroy_subscriber(self, subscriber: Subscriber) -> bool: ...
    def destroy_client(self, client: Client) -> bool: ...
    def destroy_server(self, server: Server) -> bool: ...
    def destroy_node(self) -> None: ...
    def close(self) -> None: ...
class Publisher(Generic[M]):
    def publish(self, value: M) -> None: ...
    def get_subscriber_count(self) -> int: ...
    def get_qos(self) -> QoS: ...
    def get_topic_name(self) -> str: ...
    def destroy(self) -> None: ...
    def close(self) -> None: ...
class Subscriber(Generic[M]):
    def subscribe(self, message: M, timeout: float = 0.0) -> bool: ...
    def get_publisher_count(self) -> int: ...
    def get_qos(self) -> QoS: ...
    def get_topic_name(self) -> str: ...
    def destroy(self) -> None: ...
    def close(self) -> None: ...
class Client(Generic[Q,R]):
    class Options:
        qos: QoS
        pending: int
        default_timeout: float
        def __init__(self, qos: Union[QoS, int, None] = None,
                     pending: int = 64,
                     default_timeout: float = 1.0) -> None: ...
    def wait_for_service(self, timeout_sec: Optional[float] = None) -> bool: ...
    def service_is_ready(self) -> bool: ...
    def get_request_topic_name(self) -> str: ...
    def get_response_topic_name(self) -> str: ...
    def call_async(self, request: Q) -> ResponseFuture[R]: ...
    def async_send_request(self, value: Q, timeout: Optional[float] = None) -> ResponseFuture[R]: ...
    def destroy(self) -> None: ...
    def close(self) -> None: ...
class Server(Generic[Q,R]):
    def get_request_topic_name(self) -> str: ...
    def get_response_topic_name(self) -> str: ...
    def destroy(self) -> None: ...
    def close(self) -> None: ...
class ResponseFuture(Generic[R]):
    def result(self) -> Optional[R]: ...
    def exception(self) -> Optional[DclpyError]: ...
    def wait_for(self, timeout: float) -> bool: ...
    def cancel(self) -> None: ...
    def cancelled(self) -> bool: ...
    def done(self) -> bool: ...
    def state(self) -> RequestState: ...
    def add_done_callback(self, callback: Callable[[ResponseFuture[R]], None]) -> None: ...
class Executor:
    def __init__(self, context: Optional[Context] = None) -> None: ...
    def add_node(self, node: Node) -> bool: ...
    def remove_node(self, node: Node) -> None: ...
    def spin(self) -> None: ...
    def spin_once(self, timeout_sec: Optional[float] = None) -> None: ...
    def spin_until_future_complete(self, future: ResponseFuture,
                                   timeout_sec: Optional[float] = None) -> None: ...
    def is_stopped(self) -> bool: ...
    def request_stop(self) -> None: ...
    def reset_stop(self) -> None: ...
    def close(self) -> None: ...
    def is_closed(self) -> bool: ...
```

这是 Python 3.10 公共接口合同；API 交互风格对齐 rclpy：支持模块级 `init/shutdown/ok/create_node/spin/spin_once/spin_until_future_complete`、`Node(node_name, context=...)` 直接构造、订阅回调优先参数、Service callback 接收 `(request, response)` 并返回 response、`call_async` 与 done callback Future；同时保留 dclcpp 的 `ResponseFuture.state()/wait_for()/cancelled()` 终态信息。`create_publisher/create_subscriber` 的 QoS 参数支持 `QoS`、`int` depth 或 `None`。`publish` 失败抛 `DclpyError`（成功返回 `None`），回调/Server handler 普通异常仅本地诊断，不伪造 Server response，也不跨入无 GIL 的 DCL 执行域。`QoS` 的 `max_*` 字段默认 0 表示未配置并采用 §3.6 的工程默认；`Client.Options` 的 `pending`/`default_timeout` 默认 64/1.0 且必须为正。`Executor.is_stopped()` 与 C++ 相同：只读取 sticky stop 的 atomic snapshot，不抛关闭错误、不获取 maintenance。枚举成员名与 C++ 一一对应；Python 枚举的数值不构成 wire/ABI 承诺，应用应使用成员而非整数值。`None` 在 domain_id/qos/options/timeout 中仅代表未指定/同一默认值、不代表无限等待；`domain_id=None` 使用 profile 或 SDK 默认域，显式整数覆盖 profile，见 §3.6–§3.7。显式 timeout 必须为有限正数（`wait_for` 观测可为 0），所有秒数转换为纳秒须检查有限性与溢出。Python 用户不能取得可操作的 Fast DDS 指针或绕过 Context owner 的 Executor spin。

**Python 使用注意**

- Python 生成包只按 IDL scope 导入（`from <package>.<module> import Type`），不生成包顶层类型 alias（D-06）；不要再使用 `from <package> import Type` 这种示例。
- `msg.joints.append(...)` 不会更新原消息：属性返回的是值快照，必须执行 `items = msg.joints; items.append(...); msg.joints = items` 后整体赋值。非法赋值失败时原字段不变；这是值语义而非可变 view。
- `spin()`/`spin_once()` 由调用线程驱动；另一线程调用 `request_stop()` 才会让 `spin()` 返回。主线程收到 `KeyboardInterrupt` 时绑定会请求 stop、完成 sweep 并保留异常原样抛出；signal handler 不应直接调用 DCL/Fast DDS API。
- callback/handler 内的普通 Python 异常只产生本地有界诊断（不向 `spin()` 调用者传播）；需要业务错误反馈时应通过 Server response 或应用自己的日志/状态通道处理。

### 3.4 用户示例

**C++ Topic 示例**

```cpp
#include <dclcpp/dclcpp.hpp>
#include <my_pkg/msg/LowState.h>
#include <my_pkg/msg/LowStatePubSubTypes.h>
#include <my_pkg/msg/LowCmd.h>
#include <my_pkg/msg/LowCmdPubSubTypes.h>

int main() {
    dclcpp::Context::Options options;
    options.domain_id = 75;
    dclcpp::Context context(options);
    auto node = context.create_node("controller");

    auto pub = node->create_publisher<my_pkg::msg::LowCmdPubSubType>(
        "rt/lowcmd", dclcpp::QoS::reliable(10));
    auto sub = node->create_subscriber<my_pkg::msg::LowStatePubSubType>(
        "rt/lowstate", dclcpp::QoS::best_effort(10),
        [](const my_pkg::msg::LowState& state) { /* 使用或复制 state */ });

    dclcpp::Executor executor(context);
    executor.add_node(node);
    my_pkg::msg::LowCmd cmd;
    pub->publish(cmd);
    executor.spin_once(std::chrono::milliseconds(10));
    // 离开作用域：Endpoint/Node/Context 自动清理；也可提前 close()/shutdown()
}
```

C++ Server/Client 使用 `.srv` 生成的 `Request` / `Response` 两个 `PubSubType` 作为模板参数：

```cpp
auto server = node->create_server<my_pkg::srv::Query_RequestPubSubType,
                                  my_pkg::srv::Query_ResponsePubSubType>(
    "rq/robot/queryRequest", "rr/robot/queryReply", handler);
auto client = node->create_client<my_pkg::srv::Query_RequestPubSubType,
                                  my_pkg::srv::Query_ResponsePubSubType>(
    "rq/robot/queryRequest", "rr/robot/queryReply");
auto future = client->async_send_request(request, std::chrono::milliseconds(200));
```

C++ 不需要手写 `TypeTraits`、`MessageTypeDescriptor` 或任何 DCL 胶水文件；只需包含 Fast DDS-Gen 生成的 `*.h`/`*PubSubTypes.h` 并把生成的 `*PubSubType` 放入模板参数。

**Python 核心绑定**

`dclpy` 已实现 pybind11 核心绑定与 Python facade（`DCLCPP_BUILD_PYTHON`，默认开启；纯 C++ 构建可设为 `OFF`），覆盖 Context/Node/Executor/Publisher/Subscriber/Client/Server/ResponseFuture 与 QoS/错误模型。消息类型通过 `_dclpy_factory` capsule 接入，当前提供测试消息类型验证 Topic/Service 全链路；自动 Python 类型生成与安装包流程仍为 deferred/out of V1 scope，且核心绑定不要求 ROS runtime 或 Java 运行时。

**最小端到端快速路径**

1. 若输入是 ROS 2 `.msg`/`.srv`，按 [docs/ros2-msg-srv.md](ros2-msg-srv.md) 或 §6 使用官方 `rosidl translate`/`rosidl_adapter` 转为 OMG IDL；
2. 使用官方 `java -jar fastddsgen.jar -replace -typeros2 -d <cpp-out> -I <idl-root> <idl>` 生成 stock C++ 类型与 `*PubSubType`；也可以使用仓库中 `tools/ros2/convert_ros.py` 极简封装；
3. 应用 CMake 加入生成目录 include path，编译生成的 `.cxx`，并链接 `dclcpp::dclcpp` 与目标系统 Fast DDS/Fast CDR；
4. 在应用代码中 `#include` 生成头与 `<dclcpp/dclcpp.hpp>`，用 `create_publisher<...PubSubType>` / `create_subscriber<...PubSubType>` / `create_client<ReqPubSubType, RespPubSubType>` / `create_server<...>`；不需要 DCL 胶水文件；
5. 按 §4–§5 创建 Context/Node/Executor，显式传入 DDS 名称并处理 stop/close/shutdown。

示例的生成命令、输出路径和限制见 `docs/ros2-msg-srv.md`，其中明确不生成 clean public value class、不生成 `TypeTraits`/`MessageTypeDescriptor` 胶水、不打包 Java/Python/ROS 工具。

### 3.5 Topic 与 Server/Client DDS 名称与类型身份

| 输入 | API 含义 | DDS wire 名称 |
| --- | --- | --- |
| Topic | `create_publisher` / `create_subscriber` 的 `name` | 原样使用的 DDS topic 名称；不自动加/去前缀，不拼接 Node 名称 |
| Server/Client request-response | `create_client` / `create_server` 的 `request_topic`、`response_topic` | 两个显式 DDS topic 名称，必须不同；例如与 ROS 2 Humble 约定对齐时可传入 `rq/robot/queryRequest` 与 `rr/robot/queryReply` |

所有名称都是调用方提供的字面 DDS 名称；DCL 只做合法性校验（非空、无 NUL、长度/字符集符合 Fast DDS topic 合同），不提供额外名称模式、名称重写、名称拼接或 ROS 2 名称解析。Node 的 `name` 只用于 DCL 诊断/标识，不影响 DDS 名称或类型名。与 ROS 2 Humble peer 互通时，应用自行传入与 peer 匹配的 DDS topic 名称（例如 `rt/...`、`rq/...Request`、`rr/...Reply`）；库本身不实现 ROS 2 名称规则或 Graph。

DDS type name 来自应用传入的 `PubSubType` 实际实现的 `TopicDataType` 注册名（由 `get_type_name()`/`getName()` 获取），不得只靠结构相似自动匹配；`dclcpp` 内部使用该实际名称完成类型/Topic 注册一致性检查。DCL 不再要求公共 `TypeTraits<T>::dds_name` 或用户提供的 `type_identifier`：运行时根据实际 `TopicDataType` 名称与本地 C++ 类型身份自动计算 64 位小写十六进制本地标识，仅用于同进程类型冲突检测，不进入 wire，也不能证明远端 schema 等价。ROS 2 peer 使用相应 IDL wire type names（例如经过验证的 `std_msgs::msg::dds_::String_`、`example_interfaces::srv::dds_::AddTwoInts_Request_` / `_Response_`）；用户需提供兼容 OMG IDL（可直接编写或由官方 `rosidl_adapter`/`rosidl translate` 从 `.msg`/`.srv` 转换）和对应 peer；runtime 不直接解析 ROS 2 文件。类型映射、序列化/CDR、key/annotations 由官方工具与目标 SDK 定义。不同 peer 的 CDR representation/QoS 必须有交集，不能以单个端点 discovery 宣称通信成功。

**Wire/CDR/XTypes 互操作边界**

| 项目 | V1 合同 |
| --- | --- |
| 序列化 | 使用目标 ROS 2 Humble 自带 Fast DDS / Fast CDR 对官方 Fast DDS-Gen 生成的 stock C++ 类型采用默认 CDR 表示（版本不固定，记录实际环境版本/哈希，D-24）；DCL 不新增 CDR envelope、自定义 serializer 或字段转换副本；应用直接使用生成的 stock 类型 |
| 匹配前置 | DDS type name、类型布局/字段与 CDR 表示、topic/service 名称、Reliability/Durability/History 等 QoS 必须被 Fast DDS SDK 判定兼容；单方 discovery 或结构相似不等于兼容 |
| ROS 2 Humble | 仅承诺经过 WIRE-01/SVC-12 验证的 Humble wire 行为；需匹配 OMG IDL、类型名与兼容 QoS；`.msg`/`.srv` 由官方 `rosidl translate`/`rosidl_adapter` + `fastddsgen -typeros2` 在构建期生成兼容 C++；不承诺 Graph/CLI 可见、`.action` 或运行时任意 ROSIDL 转换 |
| XTypes / 类型一致性 | 不启用 XTypes type consistency / 动态类型校验；本地 `type_identifier` 与 `dds_name` 不能证明远端 schema 与二进制布局等价 |
| 传输 | 使用 Fast DDS UDP 等 transport 与受控 XML profile 白名单；所有 DataWriter/DataReader 强制 `data_sharing().off()`；具体支持矩阵以 §2.7 与 WIRE-01 为准 |
| 端序/表示 | 依赖目标 ROS 2 Humble 自带 Fast DDS CDR 与 peer 协商结果；不承诺跨端序以外的第三方 CDR 变体或自定义表示 |

### 3.6 QoS 与配置校验

| 配置项 | 候选默认与行为 |
| --- | --- |
| Topic reliability | RELIABLE；提供 best_effort(depth) / reliable(depth) 工厂 |
| durability | `VOLATILE` 为 V1 基线；`TRANSIENT_LOCAL` 为显式 opt-in 的条件支持（D-05）：应用必须显式设置 `Durability::TransientLocal`，`dclcpp` 配置 Fast DDS durability 与 history/resource limits，按 DDS 规则向 late-join reader 提供 history；DCL 不额外排队、不扩大 history，不承诺跨进程重启历史；Server endpoint 仍固定 `VOLATILE` |
| history | KEEP_LAST、depth 默认 10，正整数；不提供 KEEP_ALL 便捷 API；`TransientLocal` 下 depth/资源限制必须满足 Fast DDS history 约束，非法配置在创建 endpoint 时拒绝 |
| QoS 资源/时间限制 | `QoS` 直接使用 `max_samples`、`max_instances`、`max_samples_per_instance`、`max_blocking_time` 字段，默认均为 0（未配置）；解析后的默认值为 `max_samples=max(depth,128)`、`max_instances=1`、`max_samples_per_instance=max(depth,128)`、`max_blocking_time=100ms`，分别映射 Fast DDS resource limits / blocking；显式正数覆盖默认，负数/溢出或 SDK consistency 违规拒绝；keyed topic 未配置不会自动放大，`@key` 业务必须显式配置足够的 `max_instances`/`max_samples`，否则创建时给出明确诊断；上限及配置校验在生成/创建前确定 |
| Fast DDS write 阻塞 | RELIABLE `max_blocking_time` 默认解析为 `100ms`（0 表示未配置），必须为有限正时长；拒绝负/无限/溢出阻塞；本地 deadline 不承诺能中断已进入 Fast DDS write |
| Server QoS | RELIABLE + VOLATILE + KEEP_LAST(10)；可配置 depth、`max_samples`/`max_instances`/`max_samples_per_instance` 与有限 `max_blocking_time`；不使用 transient service history |
| data sharing | 互操作基线 OFF：`dclcpp` 对所有 DataWriter/DataReader（含 Client/Server 两端）强制 `data_sharing().off()`；Fast DDS SDK/XML profile 扩展不得覆盖本合同；非零拷贝承诺 |
| domain | `domain_id` 未设置（`std::nullopt`）时采用 XML/profile 的 domain（若配置），否则采用 Fast DDS 默认 0；显式整数覆盖 profile。所有有效值在创建前检查允许范围（候选 0..232，按目标 ROS 2 Humble 自带 Fast DDS 与 UDP port/domain 配置验证；历史 2.6.9 结果仅历史证据，D-24），不默默截断/回退；诊断记录实际生效 domain |

DDS 按 offered/requested 匹配；RELIABLE/BE 与 VOLATILE/TRANSIENT_LOCAL 的兼容性由 SDK 决定，不伪造 match。`Publisher::get_subscriber_count()`/`Subscriber::get_publisher_count()` 返回当前匹配计数而非累计。显式域/QoS options 优先于 profile；profile 仅允许覆盖 §3.7 白名单中的 participant 配置和未违反 DCL 合同字段的 endpoint 默认值，合同强制字段（包括 data sharing off、Server 的 RELIABLE/VOLATILE/KEEP_LAST 底线）不可被覆盖；冲突 profile 必须拒绝或按白名单显式覆盖，不得静默采用未记录的 Fast DDS 默认值。`dclcpp` 必须记录生效 profile/domain/QoS，候选默认值由 DC-05 实际确认，不得未经验证作为性能保证。`QoS`、`Context::Options` 与 `Client<RequestType, ResponseType>::Options` 都是值类型快照：创建对象后修改原值对象不会改变已创建的 Context/Endpoint/Client。

**QoS 限制字段未配置（0）解析表（候选工程默认，D-16）**

| 字段 | 未配置时解析为 | 备注 |
| --- | --- | --- |
| `QoS::max_samples` | `max(depth, 128)` | 显式正数覆盖默认 |
| `QoS::max_instances` | `1` | keyed 类型必须显式提供足够值，不自动放大 |
| `QoS::max_samples_per_instance` | `max(depth, 128)` | 与 Fast DDS history/resource consistency 校验 |
| `QoS::max_blocking_time` | `100ms` | 有限正数 |
| `Client<RequestType, ResponseType>::Options::pending` | 默认 `64` | 正容量；必须 > 0 |
| `Client<RequestType, ResponseType>::Options::default_timeout` | 默认 `1s` | 有限正数；无 timeout 重载使用该值 |

QoS 的 `max_*`/`max_blocking_time` 字段 0 表示未配置，解析在创建 endpoint/Client 或构造配置快照时完成，之后原配置对象的修改不影响已创建对象；`Client::Options` 的 `pending`/`default_timeout` 使用直接默认值，0 或负值拒绝。

**配置校验和 Fast DDS 映射**

| 入口 / 参数 | 校验 / 生效规则 | 错误 |
| --- | --- | --- |
| Context domain | `std::nullopt` 表示采用 profile/SDK 默认；显式值覆盖 profile；无论来源都校验有效值 0..232（并依据实际 UDP profile/port 校验），不回退到 0，并记录生效 domain | BadParameter / Error |
| Context XML/profile | `xml_path` 为空不显式加载；首个非空 `xml_path` 必须由首个成功的 DCL Context 提供（进程级加载一次；重复同 canonical path + content hash 接受，不同拒绝）；`participant_profile` 需 SDK 可查；显式 domain/QoS 优先；profile 仅允许 §3.7 白名单字段；不承诺第三方 profile 隔离 | BadParameter / Error |
| Node name | 非空 token，ASCII 字母数字下划线；首字符字母或下划线；仅作 DCL 标识，不影响 DDS 名称 | InvalidArgument |
| Topic name | 非空、无 NUL、符合 Fast DDS topic 字符/长度限制；原样传递 | BadParameter / Error |
| Server/Client request/response topics | 两个显式 DDS topic 名称分别合法且不相等；拒绝空名/重复；不做 ROS 2 名称解析或 prefix 映射 | InvalidArgument |
| QoS 限制字段 | 0 先解析为该字段工程默认；显式正数生效；拒绝负数、NaN/Infinity、溢出及一致性违规；映射 Fast DDS 使用解析后的字段值 | InvalidArgument |
| QoS | depth>0；未配置限制按 `max_samples=max(depth,128)`、`max_instances=1`、`max_samples_per_instance=max(depth,128)`、`max_blocking_time=100ms` 解析；`max_samples>=depth`、`max_samples_per_instance>=depth`、`max_samples>=max_instances`（并校验 SDK consistency）；非 keyed 默认 `max_instances=1`；`TransientLocal` 必须满足 Fast DDS history/resource 约束；`max_blocking_time` 为有限正上界 | InvalidArgument / QosConflict |
| keyed QoS | `@key` 类型不自动调整默认 `max_instances=1`；生成元数据与创建校验必须检测 keyed 属性，要求显式设置足够的 `max_instances`/`max_samples`，或明确拒绝并诊断；未配置的 0 不得被当作“无限制” | InvalidArgument / QosConflict |
| Client::Options / Server QoS | RELIABLE/VOLATILE/KEEP_LAST 固定；Client `pending` 默认 `64`、`default_timeout` 默认 `1s`，必须为正且 deadline 转换无溢出；Server 只接收 QoS | InvalidArgument |
| callback / handler | C++ 空 `std::function` 或 Python 非 callable 在创建 endpoint 时拒绝；空 handler 不得延迟到首次请求才失败 | InvalidArgument |
| Duration | 观察 wait/spin_once/wait_for 可 0；请求 deadline、`Client<RequestType, ResponseType>::Options.default_timeout`、`QoS.max_blocking_time` 必须为正；Python 秒转换为纳秒，finite、不溢出；拒绝负数/NaN/Infinity；domain_id/qos/options/timeout 的 None 等同未指定/默认、非无限 | InvalidArgument |

明确 Fast DDS（ROS 2 Humble 自带版本）映射：DataWriterQos/DataReaderQos reliability.kind、durability.kind、history.kind=KEEP_LAST_HISTORY_QOS、history.depth、resource_limits.max_samples=`解析后的 QoS.max_samples`、resource_limits.max_instances=`解析后的 QoS.max_instances`、resource_limits.max_samples_per_instance=`解析后的 QoS.max_samples_per_instance`；writer reliability.max_blocking_time=`解析后的 QoS.max_blocking_time`；所有 writer/reader 强制 `data_sharing().off()`（含 XML profile 场景）作为互操作合同。profile 只允许提供 §3.7 白名单的 participant 配置和非合同 endpoint 默认值；endpoint QoS 显式构造后覆盖合同字段，无法保证合同不变的 profile 配置必须拒绝，不保留含糊的“其他 Fast DDS 配置”行为；读取实际生效 QoS 与诊断，不默默使用 profile 的不同默认。EV-27 在独立 SDK 实测 XML profile 名称/域生效、missing profile 被拒，默认 depth10 / Fast DDS 默认 resource limits（有效 `max_samples=128`、`max_instances=1`、`max_samples_per_instance=128`）可创建与实际通信，并验证 BE writer/RELIABLE reader 无 match 且两端 incompatible QoS status 正确；该历史探针不验证公共 QoS 限制字段 API。其他 getter/retcode、process-global XML 路径冲突 facade 仍需 Q-01/09 资格，不凭新版本 API 假定。

匹配计数通过 `Publisher::get_subscriber_count()` / `Subscriber::get_publisher_count()` 查询 Fast DDS publication/subscription matched 状态的当前计数（非累计）；查询不消费 Executor data_available condition；endpoint Closed/CleanupFailed 时按 §5.3 抛出对应 `Error`。当前不提供 QoS event callback；QoS 不匹配本身不是 publish error，match=0 合法。`wait_for_service` 仅 advisory，两端 matched 都非零为 true，timeout false，实体关闭/Executor stop 由对应错误退出。`Client::service_is_ready()` 执行相同的非阻塞匹配检查，不要求 Executor。

### 3.7 创建事务与故障回滚

Context：创建 participant→publisher→subscriber，任一步骤失败反向删除已获取对象。Node：仅本地状态，逻辑名称合法；同 name 可多个 Node，不使用 name 作为 wire identity。Endpoint：验证 state/type/qos→取得 type/topic lease→创建 Fast DDS writer/reader→注册 control block→公开 handle；Client/Server 成组创建两端，仅两端都成立才公布。同一 participant 内同 Topic name 只能对应一个兼容 type/TopicQos；同名不同 type 或不同本地 schema 指纹拒绝。TypeSupport::register_type 的成功不证明 schema 等价（两独立同生成类型实例均成功，见 EV-15（附录 C.1））。同 Topic 的冲突生成 type registration 不沉默复用，§6.5 定义 fingerprint。Topic 索引仅内部静态 lease，不是全局类型注册平台。创建或注册失败回滚，清理失败保留主错误并附清理上下文，不返回半初始化 handle。

**Context/Node/TypeSupport 创建算法及故障回滚**

Context 内部控制块持唯一 Fast DDS participant/pub/sub、type index（registered name→static owner fingerprint、TypeSupport）、topic index（topic name→Fast DDS Topic、type fingerprint、TopicQos、Fast DDS endpoint count）、强拥有 Nodes；Node 内部控制块强拥有 Endpoints。Endpoint 内部控制块不强持父节点；外部 wrapper 与 Executor 附加列表见 §2.4。Context 唯一 control mutex 与 maintenance flag 序列化静止拓扑和 admission。无运行中 attach/detach、无动态 desired state。

创建事务：纯参数/traits 验证→control lock 检查 idle/no maintenance/parent live→置 maintenance，禁止新 Fast DDS operation，等待已接纳操作离开（不持锁等待）→在独占拓扑域内 reserve 所需本地 index/owner/wrapper 内存→查 type signature 与 Topic→register type（检查 Fast DDS return）→复用 Topic 或 create Fast DDS Topic→create writer/reader；Client/Server pair 两端全部成功后才提交 child 与 wrapper→退出 maintenance。允许 Context 内多 Node 同名，不允许同 Topic 名的不同 registered type 或 owner fingerprint、Topic-level QoS 冲突；endpoint writer/reader QoS 独立。TypeSupport 成功注册后保留到 participant 销毁；同一 Fast DDS SDK 成功注册不代表 remote schema 等价。

任何失败按实际获得资源反向删除；已创建但未公布的 child 从创建事务移交父对象的保留清理项，只有删除成功才撤销 Fast DDS pointer/count；绝不向用户返回半初始化 wrapper。cleanup error 保留 primary 与 secondary diagnostics，父对象进入不可创建的 cleanup-failed 状态，只允许显式关闭重试。最后 Topic endpoint count 归零才能 delete_topic；失败保留 entry 与 TypeSupport、不复用。构造失败若 Context 不能返回，见 §5.1–5.3 的最后 owner fallback。禁止用 delete_contained_entities 掩盖个别 Fast DDS return code。

Context XML 初始化规则（D-04）：

- `xml_path` 为空：不显式加载 XML。`participant_profile` 为空时使用 Fast DDS 默认 profile；非空时该 profile 必须已在 Fast DDS 内置或已加载 profile 中可查，否则 Context 创建失败（`InvalidArgument` / `FastDdsFailure`）。
- canonical 输入定义为“解析后的绝对路径（canonical path）+ 首次读取文件内容的 SHA-256”；`dclcpp` 在加载前完成文件快照并验证可读性，后续比较必须同时匹配已记录的 canonical path 与内容 hash。若同一路径文件在加载后被修改，新的 Context 必须拒绝，不热重载、不改写已经加载的进程级状态。
- 首个非空 `xml_path`：必须在任何 DCL Context 成功创建之前，由第一个 DCL Context 的 `Context::Options` 提供。DCL 进程内的首次加载必须在一个受控初始化路径中串行化；并发的第二个首次加载等待后只能按已加载 canonical path/content 接受或拒绝，不能并行加载不同配置。Fast DDS XML 加载成功后即为 process-global 不可回滚，即使后续 participant 创建失败也视为“已加载”；若 XML load 本身失败，则不记录已加载状态，允许调用方修正配置后重试。
- 加载成功后，后续 Context 的 `xml_path` 必须为空或与已记录 canonical path/content 一致（同路径同内容接受，不同路径或内容拒绝）。若已有 DCL Context 成功创建后才首次提供非空 `xml_path`，明确拒绝（`InvalidArgument` / `FastDdsFailure`），不回退、不重载；已创建的 Context 不受后来加载影响。V1 不提供卸载/重载 API，进程退出前 Fast DDS 全局 XML 状态持续存在。
- profile 覆盖白名单由配置冻结（G-IDL-01/DC-07）：允许提供 participant 级配置（如 participant name、domain、受控 transport/RTPS 端口/网络配置）以及不改变 DCL 合同字段的 endpoint 默认值；合同强制字段（尤其 `data_sharing().off()`、Server 的 RELIABLE/VOLATILE/KEEP_LAST 底线及 §3.6 校验约束）不可被 profile 静默覆盖。未列入白名单或与显式 options 冲突的字段必须拒绝并诊断，不得保留隐式行为；具体可接受字段清单由 R-01/R-12 资格固定，不能假设所有 Fast DDS QoS 组合都通过。
- 生效优先级：显式 `domain_id`（非 `nullopt`）与显式 endpoint QoS > profile 定义 > Fast DDS 默认；`domain_id == std::nullopt` 时取 profile 的 domain，否则取 Fast DDS 默认 0。`dclcpp` 记录实际生效的 domain/profile/QoS；应用不得在外部并发重载/覆盖已选 profile；不能保证与任意第三方 SDK 调用隔离。

LIFE-01..04 与 WIRE-01 的验收定义见附录 A.1；相关原型证据见附录 C。

## 4. 通信与执行运行时

本章定义 Topic 与 Server/Client 的通信协议、身份关联、pending/deadline/terminal 状态机、Server 执行边界，以及单线程 Executor 的拓扑、并发矩阵与调度算法。生命周期、错误和 Python GIL 边界见 §5；完整竞争/验收 oracle 集中在附录 A。

### 4.1 Topic 数据路径

Publish：进入 endpoint operation lease，验证 open；同步调用 Fast DDS writer->write；Fast DDS return 检查后离开 lease；成功只表示 DDS writer 接受。publish 返回 bool 表示 Fast DDS writer 是否接受本地提交；false 不承诺远端未收到，也不表示可通过重试保证送达；publish 不承诺远端 ack、收到次数或实时 deadline；不自动重发、不自行缓存。并发 publish 同一 writer 通过短期 writer operation lock 序列化（不能持 registry/Executor lock），用户不得并发修改同一输入对象；Python publish 在 GIL 下复制/快照，再释放 GIL 调用 Fast DDS。

Subscriber：仅 Executor 读取 Fast DDS reader；每次 take 使用独立 typed value；仅处理 SampleInfo.valid_data，不把 DISPOSE/UNREGISTER 伪装成数据 callback。C++ const reference 仅在 callback 调用期间有效；需要跨越 callback 必须 copy。Python callback 接收 owned typed value；引用保活见 §6.7。SDK history 按 QoS 允许覆盖/丢失，DCL 不提供 exactly-once、不默默添加队列；read/take failure 与用户 callback exception 独立处理。Fast DDS 在其线程完成发现/接收，用户 callback 不运行在 Fast DDS listener 中。

**Publisher 实现合同**

```txt
publish(value) -> bool
  snapshot/validate T (Python: GIL held)
  enter Context operation admission -> lease (or Closed/Busy -> throw Error)
  lock writer_operation
  Fast DDS write(value) [finite configured blocking] -> bool
  return write result; false is returned to caller (Fast DDS bool has no return code); unlock and leave lease
```

同一 writer lock 只保护 write 序列与 Fast DDS pointer；不持 Context/Node/Executor/pending lock。不同 publisher 可并行。close 已禁入但已接纳 write 可完成，close 等全部 lease；Fast DDS write 返回 false 时 publish 直接返回 false；closed/cleanup/参数错误仍抛 Error；不复写/吞掉。按目标 ROS 2 Humble 自带 Fast DDS 的公开 `write` 接口确认返回形态（历史探针在 2.6.9 观察到普通 `write(void*)` 与 `write(void*, WriteParams&)` 返回 bool；D-24 要求在目标环境重新验证）：内部真实 ReturnCode 已折叠，禁止伪造具体 Fast DDS code。带 InstanceHandle 的 RetCode 重载不替代 Server/Client 的 WriteParams 路径。C++ caller 保证 value 不并发修改且有效至 publish 返回；Python snapshot 在调用时复制，release GIL 前完成。validate 失败不调用 DDS。

**Subscriber 实现合同**

Executor 在稳定 topology 的 reader snapshot 内尝试 take_next_sample；spin owner 存在期间不能创建/关闭 entity，无需 reader generation 或独立 dispatch lease。RETCODE_NO_DATA → empty；其他非成功 → 映射对应基础错误码并停用该 reader；valid_data=false → skip，不执行 user callback。每次 dispatch 复用一个 sample buffer，callback 在创建后不可变，不在每样本上复制。owned typed sample 在 Fast DDS take 返回后独立；在不持任何 Fast DDS registry/control/pending lock 的情况下调用 C++ callback。Python 先建立 owned wrapper，再 acquire GIL 调用 callback；退出时释放 holder。callback 异常仅报告本地诊断，继续其他合法 ready work。每次尝试 take（包括 invalid sample）计入 batch budget；reader 仍有未读数据时必须继续被下一轮扫描处理（StatusCondition 之外结合 unread backlog 判断），spin_once 的有效推进包含有效用户回调或请求终态推进，并通过 callback/`RequestState` 观察；reader hot 不饿死其他人。

**Polling `Subscriber::subscribe` 合同**：`Node::create_subscriber<T>(topic_name, qos)` 创建无 callback 的 polling Subscriber；`subscribe(Message& out, Duration timeout = Duration::zero())` 默认 `timeout=0` 非阻塞读取一个有效样本，`timeout>0` 在调用者线程等待至超时后返回 false，负数抛 InvalidArgument。callback 模式调用 `subscribe` 抛 InvalidArgument；polling Subscriber 不进入 Executor 调度，Executor 不 take 其 reader。`subscribe` 使用 OperationLease 保护 reader，跳过 invalid/dispose/unregister 样本；仅在返回 true 时保证 `out` 有效。正时长 `subscribe` 在 DCL callback 中抛 WouldDeadlock；`timeout==0` 允许非阻塞调用。`out` 直接作为 take 目标，避免额外临时 sample 拷贝；关闭/清理失败/Context 关闭/Fast DDS take 失败映射到现有 Error。

close vs callback：spin 存在则同步 close 直接 Busy（当前 callback 为 WouldDeadlock），不改状态；request_stop 后 caller 等 spin 退出并在 idle close。成功 close 后不再存在可调度 reader。禁止用户保留 C++ const&，可以复制。Topic loss/overwrite 按 SDK history 不在 DCL 另设队列。

**QoS event callback 范围**：当前 V1 不提供 QoS event callback（包括 incompatible QoS、deadline、liveliness、message_lost）；匹配数量通过 `get_subscriber_count()` / `get_publisher_count()` 查询，后续若扩展完整 QoS 策略与事件模型再统一引入。

TOP-01..08 的验收定义见附录 A.2。

### 4.2 Server/Client Wire 模型与身份关联

采用基于 Fast DDS request/response DDS topic 的请求/响应协议（不是自建 RPC 协议）。每 Client 拥有 request writer 和 response reader，每 Server 拥有 request reader 和 response writer；二者通过显式 `request_topic`/`response_topic` 交互。ServiceT 是 Request/Response 静态 pair，业务 IDL 提供两种 Fast DDS 类型；请求对象/响应对象不增加私有 header 字段。

- Client write 使用 WriteParams；写入 request 时设置 related_sample_identity.writer_guid 为本 Client response reader GUID（已验证的 Humble 路径），成功后读取 SDK 分配的 sample_identity。
- Server 从 SampleInfo.sample_identity 取 request sequence 与 writer GUID；若 request related writer GUID 有效则以该 response reader GUID 替代 response related identity 的 GUID，否则以 request writer GUID；每次构造新的 WriteParams 后设置 related_sample_identity 写 response；禁止复用被 SDK write 修改的参数对象（已由 DC-05 duplicate 失败/重测证据证实）。
- Client 仅当 related identity 的 sequence 与其 pending request 一致且 GUID 对应本 writer/response reader 的允许身份之一，才可能完成；拒绝 unknown/foreign GUID、未知 sequence、已终态或不属于当前 immutable Client 控制块的 response。完整 GUID + sequence 为比较键，不能只用 sequence。**冻结规则（D-25）**：允许双身份的集合固定为 `{pending.request_writer_guid, pending.response_reader_guid}`（均为创建 Client 时捕获的本地 DataWriter/DataReader GUID，按 GUID 字节精确比较）；`related_sample_identity.writer_guid` 必须等于其中一个且 sequence_number 等于 pending 的 sequence_number；未知/unknown GUID、foreign GUID、未知 sequence、重复或已终态响应一律拒绝，不做通配/归一化，也不放宽为仅按 sequence 关联。该规则须由 SVC-12/WIRE-01 在目标 ROS 2 Humble 自带 Fast DDS 环境与多 Client 条件下验证（历史 2.6.9 结果仅为历史证据）。
- 一个 Client 不复用旧 writer/reader identity；关闭的控制块永不可 reopen，重新创建是新的父 owned 控制块和新 Fast DDS GUID。不从业务 payload 构造 request ID，不提供跨 provider correlation service。
- wait_for_service(timeout) 仅表示 compatible matched request reader 与 response writer 当前存在，是 advisory；可采用有界轮询 Fast DDS match（不争用 Executor 的 DATA_AVAILABLE status），必须使用有界等待/退避而非忙等，遵守 timeout，并在 close/stop/maintenance 变化时可中止；不凭 ROS Graph claim，不能保证两个匹配端点属于同一逻辑 server，也不保证下一次请求成功。**未 attach 语义（D-25 澄清）**：Node 尚未附着 Executor 不是错误，允许在未附着状态下执行有界 advisory 轮询并返回匹配结果（不抛 `NotAttached`）；若 Client/Node 已 Closed/CleanupFailed，或所附着 Executor 已 sticky stop，则按 §5.3 抛对应 `Closed`/`CleanupFailed`/`ExecutorStopped`。

### 4.3 Pending、deadline 与 terminal 合同

`Client<RequestType, ResponseType>::Options` 的 `pending`/`default_timeout` 直接默认分别为 `64` 与 `1s`，显式配置必须为正数；`async_send_request(value)` 无 timeout 重载使用 `default_timeout` 在调用入口计算 deadline；带 timeout 重载使用显式 timeout 覆盖默认值；两者 timeout/default_timeout 生效值必须为正有限数，负数/NaN/溢出抛 `InvalidArgument`。`wait_for_service(timeout)` 超时返回 false，实体关闭/Executor stop 抛出对应 `Error`。`ResponseFuture::wait_for(d)` 仅观测（超时返回 false，不改变请求状态/deadline）；`ResponseFuture::cancel()` 仅在本次调用将 Pending 仲裁为 Cancelled 时返回 true，其他终态/过期返回 false；终态到 `get()`/`status()` 的映射保持本节表格。Server 只接收合法 QoS，不维护 pending/worker queue。多个 server 可以同时执行；Client first valid response wins，不保证负载均衡/事务/exactly-once。请求本地取消不撤回已发送 DDS sample，不保证远端未执行。

| 状态 | 观察与结果 |
| --- | --- |
| Pending | 已被 Fast DDS write 接受且 actual identity 已登记 |
| Succeeded | 匹配合法 response 在 deadline 前赢得终态；get 返回独立 copy |
| TimedOut | 任一 terminal 仲裁时 steady_clock now >= deadline；get 抛 Timeout |
| Cancelled | 主动 cancel、Client/Node close、remove_node 或 Context shutdown 在 deadline 前取得单终态；get 抛 Cancelled，operation 表明原因 |
| Stopped | sticky stop sweep 或已接受 send 跨过 stop，在 deadline 前取得终态；get 抛 `NotEnabled` |
| Failed | 已接受请求之后无法建立/保持正确关联或 runtime fatal failure；get 抛 `Error`，说明远端可能执行 |

终态到异常映射：`TimedOut` → `ErrorCode::Timeout`，`Cancelled` → `ErrorCode::Cancelled`，`Stopped` → `ErrorCode::NotEnabled`，`Failed` → `ErrorCode::Error`；`Succeeded` 返回 owned response copy。所有终态仲裁遵守 deadline-first。

| 终态 | `get()` / Python `result()` | `wait_for(d)` | `cancel()` | `done()` / `status()` |
| --- | --- | --- | --- | --- |
| Succeeded | 返回独立 response copy，可重复读取 | 立即返回 true | false | true / Succeeded |
| TimedOut | 抛 Timeout | 立即返回 true | false | true / TimedOut |
| Cancelled | 抛 Cancelled | 立即返回 true | false（已有终态不可再取消） | true / Cancelled |
| Stopped | 抛 `NotEnabled` | 立即返回 true | false | true / Stopped |
| Failed | 抛 `Error` | 立即返回 true | false | true / Failed |
| Pending | 阻塞至终态；在 callback 中调用抛 `IllegalOperation` | 等待至多 min(d, deadline)；callback 中正时长抛 `IllegalOperation`，0 为非等待观察 | Pending→Cancelled 时 true；已过期则触发 deadline-first 后 false | false / Pending |

Reserved 是发送函数内部局部准备阶段，不对外增加状态。未写入的验证/容量/分配/未 attach/stop/超时拒绝为同步 Error，无 ResponseFuture；Fast DDS write false 为同步 Error，不能宣称远端必然没收到；不重试。Fast DDS write true 后必须返回一个可观察 ResponseFuture，包括已过 deadline 的 TimedOut 或 stop 的 Stopped。任何被接受后无法登记的内部异常，返回预分配的 Failed snapshot；不得无请求句柄且假称未发送。

同一 Client pending mutex 是终态唯一线性化点；先检查 still pending，若 now>=deadline 固定 TimedOut，否则首个 eligible response/cancel/remove/close/stop sweep/fatal error 赢。stop signal 立即禁止之后的新 send，但已经 pending 的 request 可以在 stop sweep 获得 mutex 之前完成合法 response/cancel（first terminal wins，非远端撤回）；之后不复活。cancel() 只有该调用将 Pending 真正变为 Cancelled 才 true，过期时可能触发 TimedOut 但返回 false。晚、重复、foreign response 丢弃且不新建 entry；有限摘要，禁止 per-message 日志。

request deadline = checked steady-clock absolute time，在 send 调用入口计算（含 validation/锁等待/Fast DDS write）； deadline 是成功资格截止，不是 API return 实时保证。wait_for(d) 等待至多 d 且不超过 request deadline（min(观测截止, request deadline)），超时只表示本次未 ready；不缩短 request deadline。get/result 与 status/done/cancel 入场可通过同一 terminal path 处理已经到期请求，即使未 pump，实际返回可被有限 Fast DDS write、锁争用、调度推迟。不用后台 timer；idle 下无人观察的过期 entry 在下一次 send/spin/close/sweep 删除，数量有界。blocking get/wait_for(正时长)/wait_for_service 在任何 DCL Executor callback 中拒绝 WouldDeadlock；status/done/cancel/wait_for(0) 是非等待观察但锁争用不保证实时。

**内部数据、线性化与实现算法**

Client 内部控制块拥有 immutable Fast DDS writer/response reader GUID、两个 Fast DDS endpoint、pending mutex、bounded ordered map。只在该 Client response reader 上消费；每次 Client 创建新的 Fast DDS endpoints，不 reopen 旧控制块。检查 related GUID 是本 writer 或实际 qualified response reader alias 后，将其 normalize 为本 Client writer GUID，再用 SDK 实际 sequence (high,low) 在该 Client map lookup。因为只在本 immutable Client 控制块内关联且实体不复活，不需要跨实体 generation/token/tombstone。持 ResponseFuture 共享控制块 本身作为取消身份（map entry 对比 shared state 实例），不是裸地址重用。

ResponseFuture 共享控制块预分配 absolute deadline、optional committed key、weak Client 内部控制块、短 result mutex/CV、owned response/terminal ErrorCode 和预备错误文本。ResponseFuture 共享控制块 仅由 pending map + 公共 ResponseFuture 持有；终态后脱离 Fast DDS 资源。result lock 不反向进入 pending；notify CV 在释放 pending mutex 后。把可能分配内存的 error 准备、map 节点和 control allocation 移到 wire 之前；C++17 map node handle insertion 比较器 noexcept。若 response copy/move 构造失败，在 mutex 内标记 Failed（使用预备错误），释放 sample 并通知；任何异常不能让 entry 永远 pending。实际无 throw 路径仍需验证。

```txt
send(req,timeout):
  compute checked absolute deadline; validate typed payload
  enter context operation (stable attached client + Fast DDS pointer); fail if Closed/Busy
  lock client.pending_mu; expire due entries
  recheck attached, !sticky_stop, now < deadline, capacity
  allocate ResponseFuture shared control block and preallocated map node using local map.extract
  fresh WriteParams with response reader GUID
  Fast DDS write while client lock held (finite SDK blocking)
  if false: release reservation, throw Error (no ResponseFuture)
  if true:
    read Fast DDS actual sample_identity; verify valid writer identity/sequence
    if identity invalid / duplicate:
      mark client failed; terminalize all its pending with deadline-first / Failed
      commit new preallocated control deadline-first / Failed, no pending entry
    else if now >= deadline: commit TimedOut, no pending entry
    else if sticky_stop: commit Stopped, no pending entry
    else: set node key, insert without allocation, Pending
  on all exits (incl. exception) unlock; notify expired/terminal requests
  trigger guard if deadline may change (on accepted write never discard ResponseFuture)
  return ResponseFuture; operation lease leaves after Fast DDS use
```

```txt
complete(response,info):
  Fast DDS take by active spin owner; validate valid_data & typed data
  reject foreign GUID; normalize GUID and sequence
  lock client.pending_mu; lookup exact key
  absent => ignore; now>=deadline => TimedOut
  otherwise store response (or Failed on conversion), remove entry once
  unlock; notify result CV
terminalize(cause):
  lock client.pending_mu; compare entry's ResponseFuture shared control block identity
  if absent/terminal => no effect
  apply deadline-first then cause; erase exactly once
  unlock; notify
```

已接受请求的 guard trigger failure 不能改写 send 为同步拒绝：保留可观察 ResponseFuture，记录有界诊断，Executor 下次轮询/100ms fallback 推进；sticky stop trigger failure 则由 request_stop 报告并保留 stop。send/terminal 的 CV 释放列表需预先准备或复用 erased map node 本身，禁止接受后因通知集合分配失败丢弃终态。ResponseFuture.get/result 的用户 value copy 若抛分配错误不改变已成功终态，可重试观察。invalid identity/duplicate 使整个 Client 停用、现有请求按 deadline-first/Failed 收敛，禁止继续发送，显式 close 清理。

在 stop 时 send 已取得 operation lease 但尚未获得 pending mutex 的情形，取得 pending mutex 后必重查 sticky stop；若已进入 Fast DDS write 则允许有限完成，再按上述 deadline/stop 检查。sweep 也取同一 pending mutex，不能越过正在 write 的 slot。reset_stop 在 idle/no maintenance 且 Fast DDS operation count = 0 时才生效，防止 stop 前等待 lock 的 send 穿越 reset 后重新接纳；otherwise Busy。remove_node/close 在独占静止拓扑下 drain，确保没有已接纳 write 后才 cancel remaining。ResponseFuture.cancel/observer 只触碰 ledger/result，不使用 Fast DDS pointer；弱 Client 内部控制块 expired 时所有终态已确定，否则为内部错误 invariant。

SVC-01..13 的精确竞争路径与验收 oracle 见附录 A.3。

### 4.4 Server 执行边界

Server handler 只由绑定 Node 的 Executor 串行调用。有效 request owned value 与关联 identity 同时取出；handler 接收 const Request&，产生 Response，使用新的 WriteParams 发送。handler exception 或 response 处理失败只产生本地诊断，Client 自己 deadline；无私有错误包。handler 内 request_stop 是 signal，handler 已经进入不被打断；可允许已接纳 handler 完成 response，在下一个安全点 sweep。不得从 handler 同步关闭、阻塞等待其它请求。多个 Client/Server 用同一 Executor 轮转，不引入服务工作线程。

### 4.5 Executor 模型与用户操作并发矩阵

唯一 R3 模型：一个 Context 唯一 Executor 共享调度控制块（Context 持有），Executor 构造必须绑定 Context；可 add/remove 同 Context 多个 Node。首次构造建立 scheduler state，已有 open state 时新 wrapper 仅作为同一 scheduler view，不是第二个独立 Executor；任一 view 显式 close 使该 state 失效，之后允许重新建立。共享 state 失效后所有旧 view 的 `is_closed()` 返回 true，后续 `spin/spin_once/add_node/remove_node/request_stop/reset_stop` 抛出 `Closed`；构造 `Executor(Context&)` 时若 Context 已关闭抛 `Closed`；任一 view 的 `close()` 幂等并关闭共享 state。`is_stopped()` 只读 sticky stop 的 atomic snapshot，不获取 maintenance、不抛 `Closed`；`request_stop()` 后为 true，`reset_stop()` 后清除，`close()` 后可独立查询但不替代 `is_closed()`。`add_node(nullptr)`、跨 Context 的 Node、已附着于同一/其它 Executor 的 Node 抛 `InvalidArgument`；`add_node` 已关闭 Node 抛 `Closed`；`remove_node` 未附着于本 Executor 的 Node 抛 `NotAttached`；上述拓扑操作在 running/maintenance 抛 `Busy`、callback 内抛 `WouldDeadlock`。多个 Context 可各自运行独立 Executor；不支持同 Executor 跨 Context 或同 Context 多 Executor 并行（不影响多个 Node/Client/Server、跨 domain 隔离）。Topology 操作（Context/Node/Endpoint create/close、Executor add/remove/close、Context shutdown）仅在绑定 Context 无 spin owner、无其它 maintenance 时成功；外部 running/maintenance 返回 Busy，无部分拓扑修改；在当前 callback 内执行这类操作返回 WouldDeadlock。关闭使用 request_stop → spin return / application join → close/remove/shutdown；无隐式用户线程 join。新 topology 每次同步构建，不使用 desired/ack queue、mutation epochs 或 attachment generation。

**Executor/Context 状态与幂等补充**：`request_stop()` 是幂等信号，重复调用不改变 stop 状态、不重复 report guard failure；已停止状态下再次调用不抛出正常错误。`is_stopped()` 是对 sticky stop 的无副作用 atomic 查询：`request_stop()` 后为 true，`reset_stop()` 成功清除后为 false，不获取 maintenance、不抛 `Closed`；调用者可用它配合 `spin_once(0)`/callback/`RequestState` 区分 idle timeout 与停止路径（D-18）。`reset_stop()` 要求无 spin owner、无 maintenance、无 active Fast DDS operation 且 stop sweep 已完成；满足时清除 sticky stop 并重置 guard；在未 stopped 的 idle 状态下再次 `reset_stop()` 为幂等成功；不满足前置条件时返回 `Busy`，在 callback 内返回 `WouldDeadlock`。`Context::shutdown()` 与 `Executor::close()` 竞争同一 maintenance 时只允许一个取得独占权，另一个返回 `Busy` 且不修改状态；成功关闭是幂等操作，关闭后 `is_closed()/is_shutdown()` 为 true。最后一次 Executor wrapper 释放不会隐式 detach 或关闭 state；Context 内部控制块仍持有 Executor 共享调度控制块与 attached Node，后续新 view 观察同一控制块，直到显式 `Executor::close()` 或 `Context::shutdown()` 在 idle 下关闭它。

Executor 不创建线程，spin/spin_once 由调用者驱动，单 owner thread；通过线程局部 callback marker 禁止任何 DCL callback 中阻塞依赖 Executor 的 API。所有合法回调串行，无 Fast DDS listener 执行 user code。一轮 spin snapshot 按 Node/Endpoint creation order，包含已 attach Node 的 callback Subscriber、Service request reader、Client response reader 与 client deadline hooks；polling Subscriber 不进入调度。Context topology 在 spin owner 存在时不可变，因此 snapshot 为稳定 Fast DDS 对象列表；Executor 缓存 reader/Client 快照与已 attach GuardCondition/各 reader StatusCondition(DATA_AVAILABLE) 的 WaitSet，连续 `spin_once()` 调用可复用。任何可能改变 topology 的静止维护入口（MaintenanceScope、add/remove node、Executor close、Context shutdown）先使缓存失效并 detach/destroy WaitSet，再删除 Fast DDS reader，禁止 stale condition。轮转 cursor 存在于 Executor 共享调度控制块，topology 改变/缓存失效时 reset；正常 spin_once 多次调用保留 cursor，不保留 pending ready entries（StatusCondition level + unread backlog + 主动 take/poll 提供正确性）。读者仍有未读样本时必须可被下一次扫描发现，即使 StatusCondition 在部分 take 后不再保持触发。没有 attached Node/reader 时 `spin()` 仍等待 `request_stop()`（可被 guard 唤醒），`spin_once(timeout)` 无进度时等待至 idle timeout 后正常返回（`void`，timeout=0 立即返回）。

**用户操作并发矩阵**

| 操作 | idle | running / external | 当前回调 |
| --- | --- | --- | --- |
| create/add/remove/close/shutdown | 独占 maintenance，必要时 drain Fast DDS op | Busy 无副作用 | WouldDeadlock |
| publish/get_subscriber_count/get_publisher_count/get_qos/get_topic_name/get_request_topic_name/get_response_topic_name/service_is_ready/send | Fast DDS operation lease；Client send 需 attached & !stop；查询在 Closed/CleanupFailed 时抛错 | 允许，按 writer/pending lock | 允许（非阻塞查询） |
| cancel/status/done | 独立 ledger/result | 允许 | 允许（不保证锁无竞争） |
| wait_for_service/get/wait_for(>0) | 合法，get 按 deadline 自行结束 | 外部线程允许 | WouldDeadlock |
| service_is_ready | 合法，非阻塞查询匹配状态 | 外部线程允许 | 允许（非阻塞） |
| subscribe(>0) / subscribe(0) | polling Subscriber 合法；OperationLease 保护 reader | polling 模式外部线程允许；callback 模式 InvalidArgument | >0 WouldDeadlock；0 非阻塞允许 |
| spin/spin_once | 获取唯一 owner | Busy | Busy/WouldDeadlock |
| is_stopped | 无副作用 atomic 读取 sticky stop | 允许，无副作用 | 允许，无副作用 |
| request_stop | 置 sticky 并同步 sweep（见下） | 置 sticky + guard，不等待 callback | 同 running |
| reset_stop | 必须 idle、sweep 完、Fast DDS op=0；未 stopped 时幂等成功 | Busy | WouldDeadlock |

wait_for_service 只做有界 advisory，使用有界等待/退避轮询 Fast DDS match；每次 poll 检查 attached/sticky/maintenance，关闭或停止时已接纳等待及时退出；未 attach Executor 时允许有界等待并返回匹配结果，不抛 `NotAttached`；已附着 Executor sticky stop 时抛 `ExecutorStopped`；不持 control lock 等待，不消费 Executor 的 DATA_AVAILABLE status。Publisher-only 不需要 Executor。ResponseFuture 允许在 Node attach 后第一次 spin 前提交；只靠 get 不推进 DDS，调用者须 pump。spin_once 正常返回保留 association 与 pending，不自动 stop。

### 4.6 调度、stop 与 spin_once 算法

Executor 共享调度控制块：由 Context 内部控制块唯一 strong 持有（不反向拥有 Context 内部控制块），attached Node IDs（内部不可复用的 owner identity、不对外发 token），persistent guard、round-robin cursor、sticky stop（atomic，经 control mutex 写）、spin owner 或 maintenance 标志。Context::control_mu 同时保护 topology/owner/active Fast DDS op 计数与 guard reset/trigger；不需要另一组 control mutex 或 mutation epoch。Context 持 Executor 共享调度控制块 strong，Executor wrapper 持 weak 共享调度控制块与 strong Context 内部控制块，控制块不反向强持 Context。drop Executor wrapper 不隐式 detach/sweep；Context.shutdown 在 idle 时关闭共享调度控制块。关闭 Executor 后可以基于仍 open Context 构造新 Executor（旧 attached clients 均终态，旧 Node/Endpoint 可重新 add）。

```txt
spin / spin_once(timeout):
  lock control_mu; reject maintenance/other spin/closed
  if sticky_stop: unlock; return
  take spin ownership; ensure cached schedule (reader/Client/event snapshot + WaitSet); unlock
  idle_deadline = spin_once ? now + timeout : none
  loop:
    under control_mu reset guard, check sticky stop; unlock
    sweep due deadlines using snapshot; recompute nearest deadline AFTER reset
    if spin_once and terminal progress: exit
    if spin_once and idle_deadline elapsed: exit
    WaitSet.wait(min(nearest deadline, idle remaining, 100ms fallback))
    if once and progress: exit
    if ready reader:
      visit next reader round-robin; batch <=16 take attempts (incl. invalid)
      after each attempt check stop and sweep due deadlines
      if spin_once and (valid user callback invoked or terminal progress): exit
      NO_DATA clears local ready; cursor advances; retain hot readiness if batch full
      if spin_once and idle_deadline elapsed: exit
      if local ready: continue
    else if spin_once and idle_deadline elapsed: exit
    repeat
  exit: while still owner, under control_mu check sticky
    if no stop: release owner atomically; return
    if stop: retain owner, sweep attached clients outside control_mu
    then under control_mu release owner, mark stop sweep complete; return
```

spin_once(0) always sweeps and polls Fast DDS wait(0); if there is no terminal progress yet, processes at most one ready reader batch (at most one user callback); no ready data returns immediately (`void`). Any spin_once returns as soon as this invocation executes a valid callback or terminalizes a request, unless sticky stop wins the final exit handoff. Progress means valid user callback invocation or terminal Request transition in this invocation (including response-only / deadline); return without such progress is the normal idle-timeout path, not Request timeout; callers observe progress through callback, `RequestState`, or controlled clock/barrier rather than a return value. Invalid traffic counts against budget but is not progress. For positive timeout use absolute idle deadline; allow one batch if data observed at wait return, then recheck; no hard return deadline including user callback/Fast DDS lock. Cursor advances at each visited reader/batch (even with invalid samples); when max batch reached reader may remain ready; no reliance on new edge. Fatal wait/take error detach/destroy, set terminal failure/stop for affected pending, report Error, don't silently continue failed reader forever. `spin()` and `spin_once` return normally after a sticky stop sweep (both `void`); `Executor::is_stopped()` 读取 sticky stop 供调用者区分停止与 idle timeout；进度/终态通过 callback、`RequestState`、clock/barrier 观察。`request_stop()` reports a guard trigger failure as an `Error` while retaining sticky stop; the spinning owner uses the 100ms fallback wakeup so it cannot block forever. Callbacks throw ordinary exceptions: bounded diagnostic; following work continues. KeyboardInterrupt requests stop, sweeps, and propagates unchanged.

Stop handoff: request_stop under control_mu sets sticky and triggers guard. If spin active it returns immediately (SDK trigger failure exposed but sticky retained; 100ms idle wait fallback). Spin owner handles sweep when exiting, including race between normal spin_once return & signal: same control lock checks sticky and releases owner atomically; therefore stop never waits for callback itself. If idle/no maintenance, caller sets same maintenance flag, sets sticky, sweeps attached pending outside control_mu, clears flag after sweep. A repeated sticky stop during its own sweep is idempotent; unrelated maintenance in progress gives Busy without changing stop. No stop epoch/reaper/temporary separate ownership system. reset_stop requires no owner/maintenance/active operations and prior sweep complete; verify attached state unchanged and reset guard under lock.

Guard wake-before-wait: producer committing send/stop releases pending lock before trigger; Client pending 计数/最近 deadline 在登记或终态时更新，成功提交 send 调用 Executor::wake；owner 在 control_mu 下 reset guard 并检查 sticky，再扫描 client deadlines 并用最近 deadline 限制 WaitSet 等待时间（仍保留 100ms fallback），随后 wait。A send already committed before reset is visible to subsequent scan; a commit after reset triggers guard。Do not reset after scan before wait。Fast DDS trigger/reset failure is diagnostic；request_stop 保留 sticky 并报告 trigger Error；bounded wait fallback，failure surfaced on operation/spin，no unbounded wait。

EXEC-01..07 的验收 oracle 见附录 A.4；相关原型证据见附录 C.1。

## 5. 生命周期、错误与 Python 运行边界

本章定义父拥有所有权下的删除责任、关闭/清理失败语义、锁序与交错约束、统一错误模型与诊断约定，以及 Python 绑定的 Slot/GIL/信号运行边界。创建事务算法见 §3.7，运行时状态机见 §4。

### 5.1 唯一删除责任与同步关闭

Context 内部控制块独占 Fast DDS participant/pub/sub、TypeSupport/Topic index 及唯一 Executor 共享调度控制块，并以弱索引登记 Nodes；public Node wrapper 拥有 Node 内部控制块，Node 内部控制块以弱索引登记 endpoints；public Publisher/Subscriber/Client/Server owning handle 拥有对应 Endpoint 内部控制块，Endpoint 内部控制块强持 Node。最后一个 endpoint handle 释放时在 idle maintenance 下自动关闭 Fast DDS entity、释放 Topic lease 并从 Node 注销；如在 callback/maintenance 中析构，进入 Context 有界 deferred cleanup，在安全维护点或 spin 退出后执行。`close()` 为可选显式提前关闭入口；`is_closed()` 从公共 endpoint/Node API 移除，关闭后的 handle 调用普通方法抛 `Closed`。Context wrapper 析构无条件 shutdown 并关闭仍存活 Node/Endpoint；Context 与绑定 Executor 是 Context 内部控制块的外部 strong owners，Context 不强持 Executor wrapper，Executor 共享调度控制块无反向 strong Context；active Fast DDS operation 临时 strong pin Context，spin owner pin Context/Executor 调用生命周期由调用者保证。ResponseFuture 独立共享控制块，终态在 parent 释放前完成。C++ 用户 callable 不应强捕获外部 `shared_ptr<Context>` 构成应用所有权环；如需捕获，使用弱引用或显式 shutdown 打破环。

Context control_mu 保护以下有限数据：live state flags、spin owner、maintenance flag、Fast DDS op count、attached Node 集合与 guard。Topology 由同一 maintenance 独占域串行管理；不另建 per-node/per-endpoint gate、generation/epoch、跨线程 mutation。Access entry：先 lock weak state + Context pin；control_mu 内 verify Context/target live、!maintenance（Closed 或 Busy），递增 Fast DDS op count；立即释放 lock。操作结束递减 count/CV notify，强 pin 在释放锁后销毁。Control lock 不跨 DDS write、用户 callback 或 GIL。

拓扑进入：在 control_mu 检查 target 已 closed 时幂等返回，running 或现有 maintenance 则 Busy、callback path WouldDeadlock；否则置 maintenance=true，拒绝后续 Fast DDS admission，等待 count=0（CV 释放 mutex）。已有 wait_for_service 等定期检查 maintenance 后离开；已 admitted Fast DDS write 允许有限完成。此时无 spin owner / active WaitSet，无 callback，不需要 detach ack。独占者不持 control_mu 执行 Fast DDS create/delete；其他访问只检查 maintenance，不访问图。关闭 target 前按如下顺序：

```txt
close endpoint / node / context:
  acquire idle maintenance; drain all admitted Fast DDS operations
  disable target admission; for closing client terminalize ledger
  delete reader/writer, record success individually
  decrement Topic entry count only for confirmed endpoint deletion
  last reference => delete Topic (or retain failed entry), TypeSupport kept until participant delete
  remove endpoint from parent only if confirmed; state closed
  for Node: detach from Executor idle list, close children, remove node
  for Context: cancel pending of attached clients, close/invalidate bound Executor, close all Nodes,
      delete remaining Topics, Subscriber, Publisher, Participant
      then clear TypeSupport index
  release callback objects outside DCL locks after Fast DDS cleanup
  leave maintenance (notify)
```

Executor.close idle：drain Fast DDS op，detach Node registrations（无需 Fast DDS WaitSet），cancel their pending，mark closed and remove Context-owned scheduler control block; 不关闭 Node/Context，后续允许新的 Executor 共享调度控制块 attach。remove_node idle 同样只 detach/cancel，不销毁 endpoint；Context.shutdown idle 主动使绑定 Executor closed；另一个 Context 不受影响。显式 close/shutdown 成功后没有 Fast DDS entity 或 callback 可引用目标；已有外部 endpoint/Node wrapper 上的操作抛 Closed（公共 is_closed 已移除），Executor 仍保留 is_closed；ResponseFuture 可读终态。重复 close 幂等；竞争另一 maintenance 允许 Busy，调用者重试。同步关闭不承诺任意时限，运行中的 close 不等待任意 callback；应用先 stop/join。

失败处理：只在 Fast DDS delete 返回 OK 后清除对应 pointer/计数。失败则报告 CleanupFailed 并完成一次性关闭状态转换，不保留 cleanup_failed 状态或后续自动重试。失败链 primary + cleanup errors 捕获记录；已删除子实体不再次调用。构造失败未公布但 Fast DDS cleanup 失败时挂于自身 Context 父 owned cleanup list（不是全局 quarantine）；不注册可用 handle。最后 Context 内部控制块 strong owner 析构须 idle（operation/spin/Executor strong pin 保证）、best-effort retry once，noexcept；若第三方仍拒绝删除且 SDK 可能访问相关资源，不强行释放 resource tree，用 shared_ptr custom deleter 仅在已完全关闭时 delete 内部控制块，否则输出一次有界 fatal diagnostic，并刻意保留失效 owned resource allocation 到进程退出（由进程退出由操作系统回收；不得对仍可能被 SDK 访问的对象调用 delete/free）。没有后台重试/全局可恢复注册表，不承诺 Fast DDS failure 下零资源残留；显式 close 是用户可观测的清理入口。清理失败只影响该 Context 的 own resources，不阻塞同进程其他独立 Context 的正常操作；已成功删除的步骤不重复。须真实失败 injection/ASan 验证该 fallback 后才冻结（EV-19 只覆盖正常逆序与 create 阶段失败、Fast DDS live-parent precondition，未证明最后 deleter）。

### 5.2 锁序与交错审查

| 锁/域 | Allowed | Forbidden |
| --- | --- | --- |
| Context control_mu | owner/maintenance/active ops, sticky/guard, attachment snapshot，CV wait releases lock | DDS write/create/delete（guard 小调用除外）、等待 pending、GIL、user code |
| Maintenance 独占拓扑域 | Fast DDS create/delete/type/topic index update，先 drain | 等正在运行回调，不存在 running owner |
| writer operation | finite Fast DDS write + status reads | control lock/GIL/callback |
| client pending_mu | reserve/write/commit/terminal，短 result mutex | control lock/GIL/user code、等待观察者 |
| ResponseFuture result | owned terminal snapshot、CV wait releases lock | while held acquire pending_mu |
| Python GIL | Python typed conversion、callable、weak holder refcount | 持 GIL 进入可能等待 DCL drain/Fast DDS mutex 的路径 |

完成 result 通知/任意 callable 析构都在 DCL 锁外；所有操作 lease leave 或 guard trigger 在释放 writer/pending lock 后进入 control_mu。Context shutdown 不需要 Fast DDS listener callback；不启用用户监听器。错误注入须逐条覆盖 no lock inversion、failure retained、关闭后拒绝、success drain 和回调边界。

### 5.3 错误体系与接口错误合同

DCL 公共错误模型精简为：

```cpp
enum class ErrorCode : std::uint32_t {
    Ok = 0, Error = 1, Unsupported = 2, BadParameter = 3,
    PreconditionNotMet = 4, OutOfResources = 5, NotEnabled = 6,
    ImmutablePolicy = 7, InconsistentPolicy = 8, AlreadyDeleted = 9,
    Timeout = 10, NoData = 11, IllegalOperation = 12,
    NotAllowedBySecurity = 13,
    Cancelled = 0x10000,
    CleanupFailed = 0x10001
};

class Error : public std::runtime_error {
public:
    Error(ErrorCode code, std::string message);
    ErrorCode code() const noexcept;
};
```

- 0..13 与 Fast DDS `ReturnCode_t` 基础码数值/语义对齐；DCL 私有语义使用高位扩展 `Cancelled`/`CleanupFailed`；公共头不 include、不声明 Fast DDS/Fast CDR 类型，也不暴露 Fast DDS 返回码数值；Fast DDS 返回码只在内部分别映射为对应 `ErrorCode`，未知码映射为 `Error`；
- `Error` 只提供 `code()` 与 `what()` 诊断文本；`what()` 使用简化消息文本，可尽量包含操作/资源信息但不保证统一前缀或稳定格式，不提供独立 `operation()`/`endpoint()`/`fastdds_code()` 公共字段；
- 程序必须按 `ErrorCode` 分支，不解析 `what()` 文本；默认诊断写 bounded stderr（不记录业务 payload），callback exception 只隔离当前 handler 并产生本地诊断；V1 不提供可配置日志 sink、分级 logger 或日志框架；
- 正常无 data/未 ready/未匹配返回 bool/status；预期请求终态通过 `RequestState` 观察。

**错误映射与行为**

| DCL 情况 | 公共 ErrorCode（Fast DDS 基础码或扩展） |
| --- | --- |
| 非法参数/name/QoS/type/callback | `BadParameter`；type/topic 前置条件冲突用 `PreconditionNotMet`，QoS 策略冲突用 `InconsistentPolicy` |
| 已关闭/已删除对象 | `AlreadyDeleted` |
| 当前状态不允许操作（Busy/未附着/状态前置条件） | `PreconditionNotMet` |
| Executor sticky stop | `NotEnabled` |
| 回调中阻塞/非法操作 | `IllegalOperation` |
| 容量/资源耗尽 | `OutOfResources` |
| 请求超时 | `Timeout` |
| 请求本地取消 | `Cancelled`（DCL 扩展） |
| 显式清理失败 | `CleanupFailed`（DCL 扩展） |
| Fast DDS create/write/take/wait/status 失败 | 已知返回码映射为对应基础码（如 `BadParameter`/`PreconditionNotMet`/`OutOfResources`/`Timeout`/`IllegalOperation`）；bool/null 或未知返回码映射为 `Error`；NO_DATA/正常 wait timeout 非异常 |
| 内部意外错误（分配/转换/状态不变量） | 不被静默吞掉：可恢复操作返回已有终态并诊断；不可恢复抛 `Error` 或相应已定义错误码；不新增未定义错误码 |
| public query/wait | `get_subscriber_count()`/`get_publisher_count()`/`get_qos()`/`get_topic_name()`/`get_request_topic_name()`/`get_response_topic_name()`/`service_is_ready()`/`wait_for_service()` 在已关闭/清理失败时抛对应 Error；`wait_for_service` 超时返回 false；`Executor::is_closed`/`Context::is_shutdown`/`Executor::is_stopped`/`ResponseFuture::done/state` 不抛关闭错误 |
| user callback / Python signal | 普通异常仅本地诊断、Server 不伪造 response；KeyboardInterrupt 保留主异常并 stop sweep |

### 5.4 Python Binding 运行模型

Python Context facade 是纯 Python 对象，持 DCL Context handle 和普通 Python callback slot dict。Python Slot 是 GC 可遍历的普通 Python 对象，持 callable 与对应 pybind SlotHandle；SlotHandle 内只持 py::weakref 指向 Python Slot，使用 std::shared_ptr holder。DCL binding callback adapter 仅捕获 std::weak_ptr<SlotHandle>（无强 Python 引用、无 Python Ref 全局表、无 deferred reaper）。Python Executor facade 强持该 Python Context owner；只有 Python Executor 的 spin/spin_once 在合法 Python interpreter 调用线程驱动其 reader callbacks，不允许把 Python Context 的 DCL handle 交给纯 C++ Executor、DDS thread 或解释器关闭后的工作线程。仍支持独立 C++ 进程与 Python 进程/实例通过 DDS 互通。

```mermaid
flowchart LR
  PX["Python Executor"] --> PC["Python Context (GC-visible)"]
  PC --> PS["Python Slot dictionary"]
  PS --> CB["Callable"]
  PS --> SH["pybind shared SlotHandle"]
  SH -. "Python weakref" .-> PS
  NA["DCL binding adapter"] -. "weak_ptr" .-> SH
```

Python Slot dictionary 在 create_subscriber/create_server 的 DCL 调用 Fast DDS create 前登记完整 Slot（token=Python object identity，非 SDK 地址）；DCL factory 失败、无公开 endpoint 时在 GIL 下移除。成功后绑定 Node/Endpoint wrapper token；close endpoint/node/Context 确认 Fast DDS 成功且无 callback 后移除相应 slot，cleanup failure 保留 owner 直到确认退出。drop wrapper 不释放 Slot。Python GC self-capture（slot→callable→Context/Node/slot）保持可遍历，C++ 不持 callable；Context facade 可被 GC 回收，DCL Context destructor 不用 GIL 做 callback，不依赖 **del** 阻塞 join。C++ 端采用 RAII owning endpoint handle（C++ 示例在作用域结束时自动清理）；Python binding 仍 deferred，后续绑定需按等价 RAII/GC Slot 语义定义；用户必须显式 stop/join，Python Executor 在 attached/running 时强保活 Context facade。

Callback trampoline 在合法 Python spin thread 内先获取 GIL，再 weak_ptr.lock SlotHandle、调用 weakref 取得强 Python Slot、snap callable；若 owner 过期，Subscriber 跳过并报 invariant diagnostic，Server 不伪造 response。持 GIL 建立 owned typed message，调用 callable、转换校验 owned response；所有临时 py::object、exception、shared SlotHandle snapshot 在仍持 GIL 时销毁（作用域顺序：gil_scoped_acquire 在外、snapshot 内）。DCL 返回路径只有 Fast DDS typed value 或无 Python 对象的错误诊断。释放 GIL 后才触碰 Fast DDS write/pending locks。Python 绑定没有自建 timer/通信 transport、Fast DDS 线程不会接触 Python。

| Path | GIL held | GIL released |
| --- | --- | --- |
| publish/send | 检查类型、Fast DDS owned snapshot | admission/write/pending/notify |
| factory | 构造 Slot/typed adapter，先登记 | Fast DDS topology create；回 GIL 后 commit 或 erase Slot |
| spin | entry + periodic signal check, user callback | WaitSet/Fast DDS take/terminalize |
| callback | GIL→weak snapshot→owned Python message→callable→response conversion→清理 snapshots | DCL response write |
| result/wait/close | 获取稳定 Fast DDS wrapper；完成错误映射、close success 后 slot erase | Fast DDS lock/wait/drain/delete |
| destructor | pybind SlotHandle 所有 strong owners 都由 Python 或合法 GIL callback scope 持有 | DCL binding adapter 析构仅销毁 weak_ptr，不 decref PyObject |

普通 Python exception 与 C++ callback 异常一致隔离并有限报告，不将 py::error_already_set 抛入无 GIL DCL 执行域；KeyboardInterrupt 采用安全退出路径：Python binding 在 caller thread 有界检查 PyErr_CheckSignals，持 GIL 保留 signal exception；释放 GIL 请求 stop、完成 sweep、退栈返回 Python 后原样抛出。非 main Python thread 不保证立即 signal handler；应用使用 request_stop/join。Python callback/handler 的普通异常只产生本地有界 stderr 诊断，不向 `spin()`/`spin_once()` 调用者传播，也不自动转换为 Server 错误 response；需要业务错误反馈时应用应在 callback 内自行记录或通过业务 response 表达。用户应在主线程 spin 外发起 `request_stop()`，或在 `KeyboardInterrupt`/context manager 退出路径执行 stop/join/close；具体示例见 §3.4 与 §5.5。禁止在 GIL 下 wait on Fast DDS operation 可能导致 GIL reacquire；no DCL lock while acquiring GIL。显式 Context manager/close/正常解释器退出前结束所有 Python worker spin；不承诺任意 active daemon thread / fork / subinterpreter / free-threaded finalization。禁止以 Py_IsInitialized 探测替代合法执行域。

Python Binding 相关的原型证据与未闭合项见附录 C.1；完整资格状态见 §8.4。

### 5.5 Python 用户工作流

C++ 由 Context 创建 Node，再从 Node 创建 endpoint；endpoint 返回 owning handle，保持 handle 存活即保持订阅/服务；Context 或 Executor strong owner 保证上下文存活。Publisher-only 不需 spin；client Node 先 attach，再提交并由 Executor pump。endpoint owning handle 释放通常自动在 idle maintenance 下关闭；显式 close endpoint/node、Executor close、Context shutdown 也在 idle；运行中 request_stop，然后 caller join（同线程 spin 退出后直接释放/close），随后可以 reset_stop/reconfigure/restart。正式示例需实际安装/编译/通信，覆盖 DDS Topic、Server/Client、跨语言及 Humble wire；明确所有错误和清理顺序。

### 5.6 本层设计退出条件

DC-03 需审查 API 入口、错误、线性化点、所有权和数据/控制路径。Q-SVC/Q-EXEC/Q-LIFE/Q-PY 四组证据由 §8.4 与附录 C 统一登记；测试失败修订具体合同或局部实现策略，不降低需求。不得因代码量目标省略并发、关闭、超时、Python Server/Client 或错误可观测性。本层合同正式冻结须 DC-05 + DC-07 通过。

## 6. 类型接入与 ROS 2 转换

### 6.1 范围与边界

V1 不实现 `dcl-idl` 生成器、`dclcpp_generate_types` CMake helper、clean public value class emitter、字段转换 adapter、manifest/原子发布或自动 Python 类型生成。这些方向标记为 deferred/out of V1 scope；DCL 与 Fast DDS-Gen/ROS 2 工具链之间的边界如下：

- `.msg` / `.srv` → OMG IDL：使用环境提供的官方 ROS 2 `rosidl translate` 或 `rosidl_adapter`；
- OMG IDL → C++：使用环境提供的官方 Fast DDS-Gen，参数必须包含 `-typeros2`；
- 官方生成结果是 stock C++ 数据类 + `*PubSubType`（完整 `TopicDataType` 实现 + 嵌套 `using type = DataClass;`）；
- 应用直接把生成头作为构建输入，不需要任何 DCL 胶水头/源文件；DCL 公共 C++ 模板以生成的 `*PubSubType` 类作为模板参数；
- DCL 运行时从实际创建的生成的 `TopicDataType` 读取 DDS wire type name，并自动计算本地类型标识；不需要 `TypeTraits<T>`、公共 `MessageTypeDescriptor` 特化或用户提供的 `type_identifier`；
- `include/dclcpp/` DCL 公共头保持零 Fast DDS/Fast CDR include/类型；生成的 stock C++ 头属于应用生成代码，可以包含 Fast DDS/Fast CDR 头，由应用编译和链接目标系统 Fast DDS/Fast CDR。

### 6.2 官方工具步骤

**步骤一：`.msg` / `.srv` → OMG IDL**

```bash
source /opt/ros/humble/setup.bash

rosidl translate my_pkg \
  src:my_pkg/msg/Sample.msg \
  --to idl --from msg -I src -o build/generated/idl

rosidl translate my_pkg \
  src:my_pkg/srv/Sample.srv \
  --to idl --from srv -I src -o build/generated/idl
```

`rosidl_adapter` 的 Python API（`convert_msg_to_idl` / `convert_srv_to_idl`）可等价使用。`.srv` 输出 `Sample_Request` / `Sample_Response` 两个 struct；不支持 `.action`。跨 package 依赖的 `.msg`/`.srv` 需要提供对应源文件或已安装/预生成的 IDL include root。

**步骤二：IDL → C++**

```bash
java -jar /path/to/fastddsgen.jar \
  -replace \
  -typeros2 \
  -d build/generated/cpp/my_pkg/msg \
  -I build/generated/idl \
  build/generated/idl/my_pkg/msg/Sample.idl
```

必须使用 `-typeros2`，使生成的 `TopicDataType` 注册名为：

```text
my_pkg::msg::dds_::Sample_
my_pkg::srv::dds_::Sample_Request_
my_pkg::srv::dds_::Sample_Response_
```

生成文件包括 `Sample.h/.cxx`（数据类）和 `SamplePubSubTypes.h/.cxx`（`TopicDataType` + Fast CDR 序列化/反序列化）。`fastddsgen` 生成器本身只需要 Java 与 jar，不加载 Fast DDS 库；但生成的 C++ 编译时需要目标系统 Fast DDS/Fast CDR 头文件与库。

**步骤三：直接在应用中使用**

```cpp
#include <dclcpp/dclcpp.hpp>
#include <my_pkg/msg/Sample.h>
#include <my_pkg/msg/SamplePubSubTypes.h>

auto pub = node->create_publisher<my_pkg::msg::SamplePubSubType>(
    "rt/sample", dclcpp::QoS::reliable(10));
auto sub = node->create_subscriber<my_pkg::msg::SamplePubSubType>(
    "rt/sample", dclcpp::QoS::reliable(10),
    [](const my_pkg::msg::Sample& msg) { /* ... */ });
```

DCL 模板访问生成的 `PubSubType::type` 作为回调/发布数据类，并直接实例化生成的 `PubSubType` 作为 `TopicDataType`。因为数据类与序列化类型完全一致，不需要额外字段转换或副本。`.srv` 使用生成的两个 PubSubType：

```cpp
auto server = node->create_server<my_pkg::srv::Sample_RequestPubSubType,
                                  my_pkg::srv::Sample_ResponsePubSubType>(
    "rq/sampleRequest", "rr/sampleReply", handler);
auto client = node->create_client<my_pkg::srv::Sample_RequestPubSubType,
                                  my_pkg::srv::Sample_ResponsePubSubType>(
    "rq/sampleRequest", "rr/sampleReply");
```

### 6.3 极简封装脚本

`tools/ros2/convert_ros.py` 只做外部官方工具的命令行封装（Python 标准库，不打包 Java/Python/ROS，不解析 IDL，不生成 DCL 胶水）：

```bash
python3 tools/ros2/convert_ros.py \
  --include-dir /path/to/ros2_ws/src \
  --msg my_pkg/msg/Sample.msg \
  --srv my_pkg/srv/Sample.srv \
  --idl-out build/generated/idl \
  --cpp-out build/generated/cpp \
  --fastddsgen-jar /path/to/fastddsgen.jar
```

- 按输入 package/kind 调用 `rosidl translate` 生成 IDL；
- 对每个生成的 IDL 调用 `fastddsgen -replace -typeros2`，并把生成文件放到 `<cpp-out>/<pkg>/<kind>/`，避免同名 msg/srv 覆盖；
- 工具路径可通过 `--rosidl`/`DCL_ROSIDL`、`--fastddsgen-jar`/`DCL_FASTDDSGEN_JAR`、`--java`/`JAVA_HOME` 指定；
- 缺失外部工具、输入不合法或任一官方命令失败时非零退出并打印诊断；
- `--dry-run` 打印将执行的命令；打印 fastddsgen jar SHA-256。

跨包/嵌套消息需把所有被引用 `.msg`/`.srv` 也传给脚本（或提供已生成的 IDL/C++ include root），因为脚本只保留显式输入对应的生成文件。完整用户步骤、CMake 集成与限制见 `docs/ros2-msg-srv.md`。

### 6.4 运行时类型身份与冲突规则

- `Context::register_type` 通过应用传入的 `MessageTypeDescriptor` 工厂创建实际的生成 `TopicDataType`；
- DDS type name 取实际 `TypeSupport::get_type_name()`（即 `-typeros2` 注册名）；
- 本地 `type_identifier` 自动由 DDS type name 与运行时 `typeid(*data_type).name()` 派生为 64 位小写十六进制，用于同进程内同名不同类型的冲突拒绝；不进入 wire，不作为远端 schema 证明；
- Topic 一致性检查比较 DDS type name + 本地标识；同一 DDS type name 不同本地类型身份会被拒绝；
- 不要求用户提供 `dds_name`、`type_identifier` 或 `validate`；普通业务字段约束由应用自行检查或由生成类型序列化器处理。

### 6.5 类型生成边界与 deferred 项目

以下内容不属于当前 V1 实现范围，保留为后续演进方向：

- 完整 `dcl-idl generate` / `dclcpp_generate_types` 生成器和 CMake helper；
- 从 IDL AST 生成 clean public value class、`TypeTraits<T>`、私有转换 adapter、ServiceTraits；
- manifest/版本目录/原子发布/owner-input fingerprint；
- 自动生成 Python 类型包、`_types.<abi>.so` 绑定和 stub；
- 把官方 ROS 2 Python 工具、Fast DDS-Gen jar 或 JRE 打入 DCL 包内。

## 7. 构建、安装与工程质量

本章定义工程目录与文件职责、构建/依赖/安装/发布边界以及所有手写代码必须遵守的工程规范。公共头零 Fast DDS/Fast CDR 扫描是构建与发布 Gate 的固定项（§8.1）；类型转换使用外部官方 ROS 2/Fast DDS-Gen 工具，V1 不打包完整生成器工具链。

### 7.1 工程结构与文件职责

```txt
dcl/                       # repository root (project/design name: DCL)
  CMakeLists.txt
  include/dclcpp/          # public C++17 headers (zero Fast DDS/Fast CDR)
    dclcpp.hpp message.hpp dds.hpp visibility.hpp error.hpp qos.hpp request_state.hpp
    context.hpp node.hpp publisher.hpp subscriber.hpp client.hpp server.hpp executor.hpp
  src/                     # private implementation, flat; no test hooks
    dds/                   # thin definitions for dds.hpp groups (one cpp per group)
      context.cpp node.cpp executor.cpp publisher.cpp subscriber.cpp client.cpp server.cpp response_future.cpp
    context.hpp context.cpp node.hpp node.cpp type.hpp type.cpp topic.hpp topic.cpp
    publisher.hpp publisher.cpp subscriber.hpp subscriber.cpp
    client.hpp client.cpp server.hpp server.cpp request.hpp request.cpp response.hpp response.cpp
    executor.hpp executor.cpp callback_scope.hpp
    logger.hpp logger.cpp qos_profile.hpp qos_profile.cpp
  tools/ros2/              # thin wrapper over official rosidl translate + fastddsgen
    convert_ros.py
  tests/                   # support / unit / integration / interop / quality checks
  cmake/                   # dependency discovery, install/export helpers, package config templates
  docs/                    # dcl.md, ros2-msg-srv.md, development-plan.md, README.md, ...
```

不要按四层框架拆分 target；当前目标为 `dclcpp::dclcpp`（DCL 运行时库）与核心 `dclpy` pybind11 扩展/`python/dclpy` facade；自动生成类型和完整 `dcl-idl` 生成器仍为 deferred/out of V1 scope；`tools/ros2/convert_ros.py` 只是调用外部官方工具的薄封装，不随运行时安装。**DCL 公开头文件禁止出现 Fast DDS/Fast CDR 头或类型**，typed 模板经不透明 `dclcpp::MessageTypeDescriptor` 工厂（`new/delete MessageType`）与导出的非模板桥接访问内部 Fast DDS 类型；生成 C++ 头属于应用构建输入，允许包含 Fast DDS/Fast CDR。

**文件职责与公开边界**

| 文件/目录（候选，正式实现可保持相同职责而少拆文件） | 职责 |
| --- | --- |
| include/dclcpp/context.hpp、node.hpp | 公共用户 handle 与接受生成 `PubSubType` 的 typed factory，显式 options |
| include/dclcpp/publisher.hpp、subscriber.hpp、client.hpp、server.hpp | typed Publisher/Subscriber、Client/Server、ResponseFuture；必要模板与 Traits |
| include/dclcpp/executor.hpp、qos.hpp、error.hpp、message.hpp、request_state.hpp、visibility.hpp | public Executor（含 `is_stopped()`）、共享值类型（含 `RequestState`）与 visibility 宏定义 |
| include/dclcpp/dclcpp.hpp | convenience umbrella，不包含 Python |
| include/dclcpp/dds.hpp | 非模板桥接声明（全局 `dds` 命名空间），include 公共值类型/描述符/visibility 头；不暴露 Fast DDS 类型 |
| include/dclcpp/error.hpp、qos.hpp、message.hpp、request_state.hpp、visibility.hpp | 公共 `Error`/`QoS`/`MessageTypeDescriptor`/`RequestState`/visibility 宏定义，src 内部实现可直接使用 |
| src/context.cpp、node.cpp、topic.cpp、publisher.cpp、subscriber.cpp、client.cpp、server.cpp、executor.cpp | Fast DDS ownership/index/gate、类型注册与运行时分派（含 Fast DDS，仅私有实现） |
| src/dds/*.cpp、src/topic.cpp、src/response.cpp、src/qos_profile.cpp、src/logger.cpp | dds.hpp 薄绑定、Topic/Type 注册、ResponseFuture/QoS/日志内部辅助 |
| tests/support/fake_fastdds | 内部 Fast DDS 操作/故障注入测试缝（仅测试构建可见，不进入公共头/ABI；见 §7.5） |
| python/bindings/dclpy.cpp、context.cpp、node.cpp、executor.cpp、publisher.cpp、subscriber.cpp、client.cpp、server.cpp、response_future.cpp、qos.cpp | `dclpy._dclpy` pybind11 模块按领域绑定各公共概念；`python/bindings/type_support.hpp`/`callback_bridge.hpp`/`translation.hpp` 提供类型适配、回调桥接与转换辅助 |
| python/dclpy/ | Python facade、枚举/QoS/错误类型、context manager 与类型 factory 解析；不实现核心算法 |
| tools/ros2/、cmake/ | 外部官方 rosidl/fastddsgen 薄封装与 CMake 依赖发现/安装导出/打包配置；不包含自研 IDL parser、生成器或测试逻辑 |
| tests/、tests/support、tests/unit、tests/integration | 质量检查脚本、测试消息 PubSubType、运行时测试、跨语言互通与实际 DDS 测试 |
| docs/ros2-msg-srv.md、examples/（后续） | 官方工具转换步骤、直接消费生成 `PubSubType` 示例与 Humble wire 说明 |

当前打包范围为 DCL C++ SDK/development headers（`dclcpp`，含 `dclcpp/thirdparty` 下的 Fast DDS/Fast CDR 头文件与共享库副本）及核心 `dclpy` Python 包；C++ 类型由应用使用官方工具生成的 stock C++ 文件提供，不随 DCL 安装。自动 Python 类型生成与包级生成工具链仍为 deferred/out of V1 scope。安装不覆盖系统 SDK；一个进程只加载一个批准 SDK 指纹。仓库为 `https://github.com/SiYueY/dcl.git`，V1 正式集成分支为 `mini`（D-25 用户确认）；正式发布 scope 见 §7.2/§8.5 与冻结记录，D-26 调整生成器与类型接入范围。

### 7.2 构建、依赖、安装与发布

| 产物 | 依赖边界 |
| --- | --- |
| dclcpp::dclcpp | Public：C++17 标准库/公共头（dclcpp 公共头零 Fast DDS/FastCDR include/类型）；Private：目标 ROS 2 Humble 自带 Fast DDS + Fast CDR + foonathan_memory（不固定版本，D-24；记录实际包版本/库路径/SHA256/ABI）与系统依赖；安装包同时携带 Fast DDS/Fast CDR 头文件与共享库副本（及 tinyxml2 运行库）到 `include/dclcpp/thirdparty/`、`lib/dclcpp/thirdparty/`，并通过 `dclcpp::dclcpp` CMake target 导出给生成类型的消费端；不链接 Python/Java/ROS runtime |
| 类型生成（外部工具） | 不随 DCL 打包；生成阶段使用环境提供的官方 ROS 2 `rosidl translate`/`rosidl_adapter`（`.msg`/`.srv`→IDL）与官方 Fast DDS-Gen jar（`fastddsgen -typeros2`，IDL→stock C++）；需要环境 Python 3.10/ROS 2 生成工具与 OpenJDK 11+；记录实际工具版本/jar SHA256；运行时/预生成类型消费不需要 Java/Python/ROS |
| generated stock C++ types | 官方 `fastddsgen -typeros2` 生成的数据类与 `*PubSubType` 属于应用构建产物，直接编译并链接 Fast DDS/Fast CDR；不是 DCL 安装头；应用用生成的 `PubSubType` 作为 DCL 模板参数 |
| `dclpy` 扩展 | pybind11 核心绑定与 Python facade；运行时扩展链接共享 `dclcpp`，不得静态嵌入重复 runtime；自动 Python 类型生成仍 deferred |
| business Python extension（deferred） | 自动 Python 类型生成/安装不在当前 V1 范围；后续如启用须重新评估 ABI/import/SBOM |

build 与 install 可复现：DCL 不捆绑生成工具 jar/JRE/Python 工具；外部官方工具由生成环境提供并记录实际版本/jar SHA256；目标系统 Fast DDS/Fast CDR 实际版本/库 hash 记录在环境证据中。安装包携带构建所用 Fast DDS/Fast CDR 头文件与共享库副本及 tinyxml2 运行库到 `dclcpp/thirdparty`，`libdclcpp` 使用 `$ORIGIN/dclcpp/thirdparty` 搜索路径；系统 OpenSSL、libstdc++ 与 glibc 仍由目标系统提供。**安装模式为 Install tree + 自带 Fast DDS/Fast CDR 依赖副本**：`dclcpp` 安装在 DCL prefix，并将构建所用 Fast DDS/Fast CDR 头文件、共享库及 tinyxml2 运行库副本安装到 `dclcpp/thirdparty`，通过 `dclcpp::dclcpp` target 自动导出；应用生成类型可直接以该安装包完成编译与链接，无需额外查找 ROS 2 SDK；不捆绑 Java、ROS runtime 或生成工具链。公共头/安装头扫描确认无 Fast DDS/FastCDR include 与 SDK 类型声明；生成 stock C++ 头属于应用构建目录，不进入 DCL 安装头扫描范围但应用需链接 SDK。发布证据覆盖导出符号/SONAME/CMake package version、GCC 11.4/libstdc++/SDK 同 ABI 前提、`SOURCE_DATE_EPOCH`/路径规范化、SBOM（CycloneDX 1.5 JSON，D-25）与 clean consumer 安装/卸载验证；发布包使用 CPack 生成 `.tar.gz`/`.zip` 并提供 SHA256SUMS，支持 `find_package(dclcpp)` 与 `add_subdirectory`/`FetchContent`；Python 扩展按 CPython 3.10 与 3.12 分别构建打包（分别对应 Ubuntu 22.04/24.04 默认 Python），不提供跨 Python minor 的单扩展二进制；版本号 0.1.0、SONAME `libdclcpp.so.0`；发布 scope 固定为 Ubuntu 22.04 amd64/GCC 11.4/CMake 3.22/C++17 + 目标 ROS 2 Humble 自带 DDS 系统库、Install tree + 外部 SDK、无 wheel/无 ROS runtime/无 ARM64/Jazzy/Security；D-26 将完整生成器/Python 自动类型生成移出 V1。

### 7.3 高质量工程规范与 MUST 基线

采用通用 C++17、RAII、并发、异常、可读性与代码 review 工程原则；DCL 具体 API/error/owner 以 §3–§6 为准。当前实现聚焦手写 C++ runtime、`dclpy` 核心绑定/facade 与 `tools/ros2/convert_ros.py` 极简封装；Python/Java 自动类型 emitter 不在当前范围。

MUST：

- 生产手写代码零项目自有 compiler warning（-Wall -Wextra -Wpedantic，CI 按 toolchain 将项目警告提升为 error；第三方/生成代码分离独立审计）；clang-format、clang-tidy 风险规则及人工读码。
- 公共 API 说明输入、返回/错误、线程安全、ownership、timeout、旁路及 failure；DCL 公共头只依赖 C++17 标准库、禁止 Fast DDS/FastCDR include/类型；header standalone compile、include what you use；不无谓暴露内部锁或 Fast DDS 指针。类型由外部官方 `rosidl_adapter` + `fastddsgen -typeros2` 生成 stock C++，不实现完整生成器/自动 Python 类型生成。
- RAII、rollback、single terminal、close 真正完成、Fast DDS 返回码检查，不空 catch；callback 无持锁用户代码、多锁顺序审查、测试并发时不靠固定 sleep 掩盖竞态。
- 每项功能至少正向、负向、边界、故障路径测试；状态转换覆盖；数据 correctness oracle（不只 exit code）；生成代码与第三方源单独分类，不追求虚假 coverage；关键 lifecycle/request correlation 测试覆盖所有终态/竞态。
- CI 在目标 Ubuntu22/amd64 ROS 2 Humble 环境运行并记录实际 Fast DDS/Fast CDR/foonathan 包版本、库 hash 与 ABI（不预先固定具体 Fast DDS 相关版本，D-24）；类型生成可用外部官方工具并记录实际版本/jar SHA256；DCL 构建/安装、公共头零 SDK 扫描与 `convert_ros.py` 薄封装 smoke 必跑；change scoped test + merge integration，发行全矩阵；ASan/UBSan/TSan 独立 build 与风险评审，现有 SDK 预编译库不代表已 instrumented；测试资源清理。
- 依赖最少、许可证/版本/hash/包路径可追溯，无 upstream source patch、无遗留兼容 shim、无未授权生成代码手改。官方 BUG 登记可复现外部风险、采用明确 Fast DDS 配置规避或限定不支持环境，不自行修复 SDK；受影响 Gate 保持 FAIL/BLOCKED。
- 代码量统计分 production hand-written C++/Python/Java、CMake、generated、test/examples、third-party、docs，统计工具规则明确。初估 2,350–4,300 行仅 ROM，投入实现后核实；超过需解释复杂度与必要性，不以删除安全检查达到指标。

### 7.4 公共 ABI、版本与发布契约

- **支持工具链/ABI 前提**：V1 的 `dclcpp` 与使用生成 stock C++ 类型的应用必须在 GCC 11.4 / libstdc++ ABI、Ubuntu 22.04 amd64 与目标 ROS 2 Humble 环境自带 Fast DDS/Fast CDR/foonathan 版本上构建和消费（D-24；记录实际包版本/库 hash/ABI）；构建与运行须解析到同一组系统库；不同编译器或标准库 ABI 的组合不在承诺内，不得混用多个 Fast DDS 版本、不得引入未声明跨版本 shim 或重复 `dclcpp` 运行时。
- **版本策略**：`dclcpp` 以语义化版本记录；同一 major 内保持公共 C++ ABI/API 兼容（只允许新增符号或向后兼容声明），minor/patch 不得改变既有布局、枚举值或错误语义。V1 冻结版本号为 `0.1.0`，`dclcpp` SONAME 为 `libdclcpp.so.0`（D-25；写入发行/G-REL 证据）；同 major 内不提供兼容别名，跨 major 必须重新决策。D-26 移除 DCL `dcl-idl`/自动生成业务包契约。
- **符号与包导出**：只导出标注的公共 API/桥接符号（使用明确的 export/visibility 宏）；内部控制块、Fast DDS/Fast CDR 符号不出现在公共头且不进入 public link interface。CMake package 必须导出 `dclcppConfig.cmake`、版本与 include 根；`find_package(dclcpp CONFIG REQUIRED)` 在干净消费端可重复。生成类型由应用自行使用官方工具生成和链接。
- **Python ABI 与安装**：核心 `dclpy` 绑定已按目标 Python 3.10 + pybind11 构建并安装；自动生成业务 Python 扩展仍为 deferred/out of V1 scope（D-26），后续启用须重新评估 Python ABI tag、版本兼容、import 顺序、Install tree + 外部 SDK 与 SBOM 合同。
- **可复现构建与供应链**：记录目标环境工具链、外部 `rosidl_adapter`/Fast DDS-Gen 实际版本与 jar SHA256（生成端）、`SOURCE_DATE_EPOCH`、相对路径重写、构建命令、产物 SHA-256、许可证清单与 SBOM（CycloneDX 1.5 JSON，D-25 冻结；IM-10/G-REL 固化）；生成类型文件由应用生成并追溯输入。G-REL 失败时不得发布。

### 7.5 可测试性设计与内部测试缝

- **测试隔离**：生产 `src/` 不包含任何测试 hook、test override、故障注入宏或测试符号；生产时钟只提供 `steady_clock::now()` 包装；测试辅助只在 `tests/support/` 并由测试目标编译，集成测试使用真实本地 Fast DDS 验证。
- **XML 全局状态隔离**：process-global XML loader 不能假设可重置；涉及不同 XML/profile 的测试使用独立子进程，或仅在测试构建中使用明确的 loader 隔离 seam。测试失败不得依赖修改生产全局状态或跳过清理。
- **Gate 执行映射**：§8.1 的每个 Gate 必须绑定可执行脚本/命令、输入 fixture、输出日志/哈希路径与失败判据；第三方 SDK 未 instrument 的 sanitizer 边界须在日志/报告中声明，不能以 exit code 或未 instrument 第三方库的结果冒充完整证据。

测试缝实现、确定性 clock/barrier/fault-injection fixture harness 与证据日志入口由 **IM-01-04** 负责，作为 IM-02-02、IM-05-02/IM-05-05、IM-06-03、IM-07-02、IM-09-03 的前置；未完成前这些任务的故障/时间竞态证据不得标 PASS。

## 8. 验证、实施与治理

本章给出测试 Gate、性能/资源计划、实施任务与需求追踪的入口、当前资格与风险台账、用户确认决策及 DC-07 审查流程。测试用例逐项定义、完整任务表与需求矩阵、历史证据分别见附录 A、B、C。

### 8.1 测试层次与强制 Gate

| Gate | 核心证据 / 准入 |
| --- | --- |
| G-BUILD | 在目标 ROS 2 Humble 环境（记录实际 Fast DDS/Fast CDR/foonathan 包版本、库 hash/ABI）clean Release/Debug build、strict C++17、`find_package(dclcpp)` clean consumer、公共头零 Fast DDS/FastCDR include/类型扫描、版本/hash/linkage、`tools/ros2/convert_ros.py` 外部官方工具 smoke（记录实际 rosidl/fastddsgen jar 版本/SHA256）；无未说明 warning；D-24 不预先固定 Fast DDS 相关库/Gen 版本；D-26 不要求 `dcl-idl`/自动 Python 类型生成 |
| G-API | C++ public sample 使用官方生成的 `PubSubType` 作为模板参数并可直接编译运行；无 TypeTraits/胶水文件；QoS 限制字段零值默认/`Executor::is_stopped()`/`ResponseFuture`/直接查询一致；正负例、异常类型、owner/close、timeout 参数边界，文档可直接复现；Python 生成类型路径 deferred |
| G-TOPIC | C++↔C++、C++↔Python 双方向、Python↔Python；显式 DDS 名称、multiple topics/domain isolation、valid/invalid data、zero unintended callbacks；QoS reliable/BE/history/durability matched/mismatch；`TOP-08` 的 TransientLocal 条件资格 |
| G-SVC | 四种语言组合及 Python/ROS 双方向；payload oracle、multiple client/pending、duplicate/late/foreign、capacity、timeout/cancel/close |
| G-LIFE | 多线程 publish/send/close、callback stop、attach/detach、构造失败/rollback、Fast DDS cleanup failure、repeat start/stop、GIL teardown；ASan/UBSan 与针对 writable code 的 TSan（上游 false positive 明确隔离，不全局 suppress） |
| G-WIRE | 目标 ROS 2 Humble 自带 Fast DDS 与 rmw_fastrtps_cpp（记录实际包版本/库 hash），受控容器和实际跨物理机 UDP 测试，DDS profile/route/domain/name/type/QoS 核对；覆盖手写 IDL 与官方 `rosidl_adapter` + `fastddsgen -typeros2` 生成 stock C++ 的 type-name/CDR/service identity；Graph/CLI 不作 Gate |
| G-PERF | 相同 IDL/QoS/payload/domain/network/machine 对 stock baseline 与 DCL；可重复 resource/latency 证据；记录 public↔stock 值转换开销；DC-05 确定具体预算再审查生产 |
| G-REL | clean 安装运行、目标 ROS 2 Humble SDK 实际包版本/库指纹、许可证、ABI/平台范围、DCL runtime 无 ROS runtime（rclcpp/rmw/rosidl/rcl）/Java/额外 Python 运行时依赖、独立 review；生成阶段外部官方工具版本/jar SHA256 记录、不捆绑 Java/Python/ROS；ABI/version/SBOM/可复现构建证据；明确非资格化 ARM64/Security/Jazzy |

**Gate 可执行映射（证据最低要求）**

| Gate | 可执行入口（实现阶段固化） | 输入 / 输出与证据 |
| --- | --- | --- |
| G-BUILD | `cmake` configure/build + 独立 header compile + 公共头扫描脚本 + clean consumer 脚本 | Release/Debug 日志、编译命令/工具链/依赖 fingerprint、header-scan 报告、安装/消费日志 |
| G-API | 编译/运行 C++/Python 公共样例与负向参数用例（含 §3.4 quickstart） | 样例源码/二进制、stdout/stderr、错误码/字段 oracle、文档示例对照 |
| G-TOPIC | 运行 `TOP-01..08` 逐 case fixture（生成类型 + 真实/受控 peer） | case ID、输入/QoS/环境、payload/序列 oracle、as expected match/incompatible 状态、log/hash |
| G-SVC | 运行 `SVC-01..13` fixture（真实 request/response、受控 clock/barrier） | terminal ledger、GUID/sequence、pending=0、payload oracle、失败复现日志 |
| G-LIFE | 并发/故障注入/sanitizer fixture（使用 §7.5 内部测试缝） | barrier/clock 轨迹、cleanup/retry ledger、ASan/UBSan/TSan 报告与未 instrument 边界说明 |
| G-WIRE | 容器与授权双机 `WIRE-01`/`SVC-12` 驱动脚本；官方工具转换 fixture（`rosidl_adapter` + `fastddsgen -typeros2` + `convert_ros.py`） | 网络/route/domain/profile、实际 payload/identity、匹配/不匹配结果、生成 type-name/service pair、物理网络证据 |
| G-PERF | stock baseline 与 DCL harness（相同 IDL/payload/QoS/环境） | 原始 JSON/CSV、脚本、CPU/RSS/latency/stop、public↔stock 转换开销、warm-up/重复轮次与环境记录；阈值未批准前只报告不判 SLA |
| G-REL | clean install/uninstall + `ldd`/符号/许可证/SBOM/可复现构建校验 | 安装树产物 hash、SDK/ABI fingerprint、依赖闭合、DCL runtime 无 ROS/Java 依赖、外部生成工具版本/jar SHA256、许可证/SBOM、独立 review 记录 |

上表是证据组织的最低要求；具体命令、目录和日志路径在实现任务启动前按 §8.3 的四项映射补齐并冻结，Gate 不能用单一 exit code 替代实际 oracle。

### 8.2 可执行测试、性能与资源计划

测试 case 的独立可执行 fixture 要求、分组表与验收记录模板统一见附录 A.7；每个 case 必须落成独立 fixture 并在实现任务中引用实际 case ID、原始日志与证据路径。性能与资源计划如下：

以用户真实场景 1.5ms (~666.67 Hz) 周期的 LowState/LowCmd IDL 为代表。先以目标 ROS 2 Humble 环境自带 Fast DDS 同配置作 baseline（记录实际包版本/库 hash/ABI，D-24）；C++ 与 Python 独立运行，记录序列号、发送/收到/覆盖/重复/错误、monotonic time、CPU/线程数/RSS、pending 高水位、停止时延、p50/p95/p99/max latency。跨物理机单向时延需时钟同步证据；否则用 RTT/seq，不混淆。

候选工作负载：warm-up 60s、单轮持续至少 30min（理论约 1,200,000 条/stream）、3 次重复；正常及压力组（多个订阅、Server 同时调用、短暂停顿、队列饱和）；可靠模式下受控速率/资源条件检查预期完整样本，BE 实测损失不宣称零丢包。记录实际发送次数而非用理论量当通过依据；关闭后 pending=0、无 callback-after-close、资源恢复到合理稳态（分配器缓存/Fast DDS SDK 固定内存单独分析）。所有统计包含环境、CPU 负载、版本、profile、样本大小与脚本。

不自行定硬实时 SLA。PC-05 已由用户确认以下**相对候选预算**（D-21，用于 Q-08/IM-09-04 与 G-PERF 候选阈值；正式测量后经 DC-07 冻结，若不可满足须回到用户决策而非擅自放宽）：

- C++ DCL p99 latency ≤ 2× 同配置同 run 的 stock Fast DDS p99；
- Python DCL p99 latency ≤ 2× 同 run 的 C++ DCL p99；
- reliable 模式在受控速率/资源条件下无序列 gap、无 duplicate，预期样本完整；
- 30min × 3 轮无持续 RSS/内存增长趋势（区分分配器缓存、SDK 固定内存与泄露候选），无 pending 持续增长、无 callback-after-close；
- 受控 benchmark 条件下 close 完成与 stop 完成 ≤ 1s，stop 信号不阻塞正在执行的 callback；close/stop 后 pending = 0；
- throughput、CPU、RSS 绝对值与压力组观测如实记录供评审；未新增硬阈值不得宣称为 G-PERF 通过。

未完成 Q-08/IM-09-04 实测前不得宣称满足 666 Hz 或提前批准性能。实现阶段用同一 harness 重测，不能用 prototype/EV-25 数字覆盖正式产物；若需修改阈值或增加吞吐硬门槛，由用户确认并更新 D-21。安全关键控制场景须由实际系统单独验证。

PC-08 已完成 R-11 的**设计级原型校准**（C.11，非正式 G-PERF）：真实 LowState 1.5ms 流 45s（warm 10k + measure 20k）stock C++ p99=180us vs DCL-like C++（clean public↔stock 值转换）p99=190us（1.06×，值转换约 641/512ns），均零 gap/dup；现有 stock Python binding 30s p99=230us（1.21× C++ DCL p99，无独立 warm-up 且非正式 public dclpy）。这些数字只用于验证统一 harness/指标与候选预算可行性，不得替代 30min×3、pressure/Server、安装后 `dclcpp`/`dclpy`、RSS 分解与 D-21 冻结；正式 G-PERF 仍由 IM-09-04 执行。

**基准与资源验收约定**：性能 harness（建议位于 `tests/qualification/bench/`，最终路径由 IM-09-04 固化）必须保存可重放脚本、完整环境/工具链/SDK/IDL/profile/QoS 指纹、原始 JSON/CSV 结果、每轮 warm-up 与测量起止时间、实际发送/接收计数、pending 高水位、CPU/RSS/延迟直方图和关闭后资源快照；stock baseline 与 DCL 必须使用相同 IDL、payload、domain、网络、机器与隔离条件。RSS 结论需区分分配器缓存、SDK 固定内存与泄露候选，不能以单次增长率宣称“无泄漏”或“稳定”；未完成法定测量轮次或存在非独占干扰（如并行探针）时标记 PARTIAL，不得标 PASS。性能结果与正确性 Gate 分开记录，性能通过不能替代功能/生命周期通过。

### 8.3 实施计划与需求追踪摘要

实施计划采用 52 个 IM task ID 与 10 个工作包结构（IM-01～IM-10）。所有状态为 PLANNED / NOT AUTHORIZED，不能以文档完成或 prototype PASS 计为开发完成；必须在前置任务验收通过后实施，不允许引入未批准功能或版本 shim。完整任务表见附录 B.2，工作包交付与里程碑见附录 B.3，26 条需求的追踪矩阵见附录 B.1。DC-07 前另设 PC-01..PC-09 收口工作包（§8.4/B.2 前附表），不混入 52 个 IM 任务但属于正式前置依赖。

实施按垂直切片提供早期可验证反馈：C++ 最小 Topic（生成类型→Context/Node/Publisher/Subscriber→真实 Fast DDS peer）→ C++ Server/Client（关联/终态/停止）→ Python 绑定/类型生成 → ROS 2 convert-ros/Humble wire → 性能/发布；各切片仍必须满足本表任务依赖和 Gate，不得越过 DC-07 或跳过测试缝/公共头扫描。

每个 IM task 启动前必须复核四项映射：影响源码/头文件/生成器与测试文件、CMake target/安装产物、可重复执行的构建/测试命令（含环境与 SDK/Gen 指纹）、证据日志/哈希保存路径；PC-05 已按 D-22 在 B.2 与 C.8 定稿 owner 角色/估算/1 FTE 排期/关键路径输入（工程估算，非实测承诺）。任务表不替代设计规格，范围歧义必须回到本设计文档对应章节修订。

### 8.4 资格状态、风险台账与治理决策

**状态与证据纪律**

2026-12-26（R3 文档修订 + PC-06..PC-09 收口）：在 R2 基础上补充 ROS 2 `.msg`/`.srv` build-time 转换工具（D-15）、QoS 限制字段零值未配置语义（D-16）、公共 clean value class/私有 stock Gen 适配器与 `MessageType`/`TypeTraits` 冻结方向（D-17）、`Executor::is_stopped()`（D-18）；新增 MD-F07.2、GEN-11..14、G-IDL-07、R-13、IM-01-04、IM-03-08/09 与 PC-01..PC-05。R2 的运行合同/证据与附录 C 历史标签保留原文。PC-01..PC-03 预检记录见 C.6；PC-04 授权物理双机互操作见 C.7；PC-05 依赖/预算/1 FTE 排期见 C.8（D-19..D-22）。**D-24 依赖策略调整**：不再固定 Fast DDS/Fast CDR/foonathan 版本，改用目标 ROS 2 Humble 自带系统库；Fast DDS-Gen 版本也不固定（环境可用官方 Gen 并验证兼容性）；PC-05..PC-09 中基于历史 pinned SDK 2.6.9 + Fast CDR 1.0.28 + Gen 2.1.3 的证据仅保留为历史/环境限定输入，目标 Humble 环境重验归 D-23/D-24 实现阶段门禁。**PC-06..PC-09 收口**：PC-06 生成器/桥接/转换器证据见 C.9（AST/owner/depfile/原子发布、61 类真实 corpus CDR、clean public↔stock ABI 夹具、跨包安装、convert-ros/GEN-11..14/G-IDL-07 预检与本地 Humble Topic/Service）；PC-07 运行时证据见 C.10（真实 Fast DDS ownership/lifecycle、两 Client×100、write-failure、终态/stop/reset、Python GIL/GC、Executor/WaitSet/invalid/RR/1000 lifecycle、ASan/UBSan 与 TSan 边界）；PC-08 SDK/ABI/性能证据见 C.11（pinned SDK clean ldd/retcode/license、fresh rebuild 哈希差异、LowState benchmark 原型校准）；PC-09 预检清单/缺口报告见 C.12。用户已批准 **D-23**：R-01～09、R-11～13 完成设计级收口，残余实现/安装/正式资格验证明确映射到实现阶段 Gate/IM 任务；R-10 保持限定物理环境/原型对象 PASS。DC-05 设计级收口完成，DC-07 独立审查仍 NOT STARTED，不能由文档宣称 DC-07 PASS。EV-21 的历史编译/哈希仍只代表旧声明，EV-27 不是 QoS 限制字段 API 验证。§8.4 是现行唯一风险台账；无生产源码改动、无 Git 开发提交、无平行设计文档。

状态定义：CANDIDATE（已提出具体设计，待审查）；PARTIAL（已有部分真实验收，仍有未覆盖项）；OPEN（尚无充分证据/尚未执行）；PASS（对应全部验收在限定环境与对象上成立）；FAIL（验证不满足合同）；BLOCKED（依赖/语料/环境缺失，不能验证）；NOT STARTED（未实施）。禁止把文档创建、旧版本通过、prototype 测试通过或代码编译成功直接转换为设计闭合/工程 PASS。

**Pre-DC-07 资格收口工作包（PC-01..PC-09）**

| ID | 工作与责任角色 | 最小交付 / 退出证据 | 当前状态 |
| --- | --- | --- | --- |
| PC-01 | 证据复核（设计/资格负责人）：以当前 §3.2/§3.3 重跑声明编译与 `.pyi` 解析；更新 EV-21 实际文件/哈希；修正 EV-27 与 R-12 描述；记录公共头扫描基线 | 新旧声明差异、完整日志、当前 SHA256、无假 PASS 的 R-12 记录（C.6） | PASS（当前声明/`.pyi`/公共头扫描；历史 EV-21 保留） |
| PC-02 | 公共类型桥接 PoC（实现/设计负责人）：clean value class 与私有 stock Gen class/PubSubType 转换适配器、`MessageType`/`TypeTraits`/`bridge` ABI、导出/DSO 生命周期 | 一个真实生成类型的 C++/Python CDR/公共头零 SDK/跨 DSO 最小闭环；§6.8 冻结输入（C.6） | PASS（单类型 PoC；正式生成器仍待 IM-03-05） |
| PC-03 | ROS 2 转换映射探针（生成器/资格负责人）：`.msg`/`.srv` 示例、作用域/type-name/CDR/Service pair 与 Humble fixture 对照；验证输出经 `dcl-idl` 生成 | GEN-11..14/G-IDL-07 的预检 fixture、类型名/字段/CDR oracle、无 ROS runtime 记录（C.6） | PASS（预检原型；正式工具/GEN-11..14 仍待 IM-03-08/09） |
| PC-04 | 物理互操作资格（用户/资格负责人）：获取授权双机/隔离网络，domain75，C++/Python/Humble Topic/Service 全矩阵；覆盖 Python Topic↔Humble | 实际物理网络、profile/route、payload/identity 日志；容器结果不能替代（C.7） | PASS（限定物理环境/原型对象：直连双机 192.168.50.1/24↔192.168.50.2/24、domain75、20 正例 + 3 负向；R-10 限定 PASS） |
| PC-05 | 依赖/预算/计划收口（项目/用户/工程负责人）：R-01..R-13 收口台账、依赖/许可证/安装方式、Q-08 性能预算与 SLA 决策、52 个 IM 任务的 owner/估算/排期/关键路径 | 用户批准记录、依赖 manifest、预算/验收阈值、更新后的资源计划（C.8） | PASS（D-19..D-22 历史快照、依赖/许可证清单、安装模式、相对候选预算、52 任务 1 FTE 估算/排期；D-24 已取代 D-19 的版本 pin 部分，目标 Humble 环境重验归实现门禁） |
| PC-06 | 生成器/桥接/转换器收口（生成器/设计/资格负责人）：AST/owner/depfile/原子发布、真实 corpus CDR、clean public↔stock ABI、跨包安装、convert-ros/GEN-11..14/G-IDL-07 预检 | 生成器/转换器/桥接日志、token/type-name/CDR/service pair、公共头零 SDK、无 ROS runtime、本地/物理 Humble 证据（C.9） | PASS（设计级/资格原型；残余实现门禁 G-IDL/G-API/G-WIRE；正式实现待 IM-03/07/08/09） |
| PC-07 | 运行时/生命周期/Server/Executor/Python 收口（运行时/Python/资格负责人）：真实 Fast DDS fault/rollback、两 Client×100、write failure、终态/stop/reset、GIL/GC、WaitSet/Executor、invalid/RR/1000 lifecycle 与 sanitizer | 真实 DDS 探针日志、ASan/UBSan、TSan 边界、pending=0、无回调后/阻塞/泄漏证据（C.10） | PASS（设计级/限定探针；残余实现门禁 G-LIFE/G-SVC/G-API；正式实现待 IM-02/05/06/07/09） |
| PC-08 | SDK/ABI/性能证据收口（构建/资格负责人）：历史 pinned SDK clean ldd/ABI/retcode/licenses；fresh rebuild 差异；统一 benchmark 原型校准 | 历史 pinned 指纹/license/ldd/retcode smoke、重建差异记录、LowState stock/DCL-like/Python 原型 JSON/摘要（C.11） | PASS（历史 pinned 环境设计级/原型校准；D-24 后须在目标 ROS 2 Humble 自带库/环境 Gen 上重验，正式 clean install/SBOM/可复现构建归 IM-01/IM-10，正式 G-PERF 归 IM-09-04） |
| PC-09 | DC-07 预检证据清单与缺口报告（资格/设计负责人）：R-01..R-13 证据→设计状态→实现门禁映射、§8.5 七步预检、残余缺口台账 | `dc07-evidence-checklist.md`、`dc07-gap-report.md`、`evidence_manifest.json`（C.12）；无设计阶段 blocker、独立审查待签署 | PASS（预检证据包完成；DC-07 独立审查仍 NOT STARTED，不宣称 DC-07 PASS） |

PC 任务证据完成后才可提交独立 R3 DC-07 预检/正式审查；PC 状态不得用文档编辑替换为正式规范 PASS，D-23 仅将残余验证映射为实现阶段门禁。

**DC-01～DC-07 整体计划**

| 工作包 | 工作与交付 | 依赖 | 独立验收 / 当前状态 |
| --- | --- | --- | --- |
| DC-01 | §1：范围、MD-F/MD-Q、非目标、SDK 决策 | 用户产品决定 | R3 CANDIDATE；ROS 2 Humble 自带 Fast DDS/Fast CDR/foonathan（不固定版本，D-24；Gen 版本不固定），静止拓扑边界明确；发行环境/安装/预算已确认（D-19..D-22、D-24）；PC-08 的 pinned/fresh 构建哈希差异为历史环境证据及 G-REL 门禁（C.11） |
| DC-02 | §2：单一 `dclcpp` 实现、唯一 ownership、依赖图与不变量 | DC-01 | R3 CANDIDATE；PC-07 实际 ownership/rollback/探针级 delete retention/并发 close 探针与 PC-06 跨包/桥接证据设计级收口，残余实现门禁见 D-23 |
| DC-03 | §3–§5：C++/Python API 与详细运行合同 | DC-01/02 | R3 CANDIDATE；PC-01 当前声明编译/`.pyi`、PC-06 clean bridge ABI、PC-07 Server/Executor/Python 探针设计级收口；正式实现 parity/集成归 IM 阶段门禁 |
| DC-04 | §6：官方 Gen/Parser + static generation、Python typed factory、ROS 2 转换工具 | DC-01/02/03 | R3 CANDIDATE；真实 corpus 37 IDL/61 struct；PC-02/PC-03 与 PC-06 AST/owner/depfile/原子发布/ABI/convert-ros 预检设计级收口；正式生成器/转换器实现归 IM-03/07/09 |
| DC-05 | 剩余 UC 定向验证（§8.4、附录 C.5–C.12） | DC-03/04 | PASS（设计级收口；限定探针/原型；D-23 实现阶段门禁仍待 IM）；PC-01..PC-09 证据记录完成；R-01～13 设计级收口（R-10 限定物理环境/原型对象 PASS）；DC-07 独立预检/正式审查待执行 |
| DC-06 | 52 项实施任务、质量基线、验收/发布矩阵（附录 B、§7.3、§8.1–8.2） | DC-01..05 | R3 候选；PC-05 已补齐依赖/预算/52 任务 owner/估算/排期；PC-09 预检清单/缺口报告将残余映射 D-23 实现门禁；最终准入待 DC-07 独立审查冻结 |
| DC-07 | Final Design Baseline Review（§8.5） | DC-01..06 + PC-01..PC-09 | 正式 NOT STARTED；R2 预检 REJECTED 为历史记录；R3 预检证据包见 C.12，独立 reviewer 尚未签署，不得由文档宣称 PASS |

执行顺序：DC-01/02 确认→DC-03/04 候选→PC-01..PC-09/R-01..R-13 设计级收口→局部修订对应设计章节→DC-06 终审→独立 R3 DC-07。不是新的长期宏观研究阶段；只研究阻碍 DCL 合同的风险。不可用文档进度替代实际资格；D-23 只定义设计收口后残余验证的实现门禁归属，不改变正式实现/发行未获批准的结论。

**当前风险台账（R-01..13）**

以下记录 R-01..R-13 的设计级收口与残余实现门禁。设计级结果基于 PC-01..PC-09 的真实日志/hash（C.6–C.12）；用户批准 **D-23** 后，残余验证按风险映射到实现阶段 Gate/IM 任务，但不得将正式实现、安装、性能或发行资格标 PASS。任何实现阶段未通过门禁的项必须保持 FAIL/BLOCKED 并回退到对应实现任务；设计探针不进入生产仓库。

| Risk | Q / 设计 Authority | 设计级结果、证据与残余问题 | 实现阶段门禁 / 说明 |
| --- | --- | --- | --- |
| R-01 | Q-01/09 / §1.7、§2.2 | PASS（设计级/限定，历史 pinned 环境）：PC-05 版本/commit/SHA256/许可证/安装模式；PC-08 `sdk-perf/run/` verified 历史 pinned SDK clean ldd/ABI/retcode smoke、license/manifest hash；fresh host rebuild 因 GCC 22.04.3 vs 22.04.5 与嵌入路径不同而 SHA256 不同但行为 smoke 通过（C.11/C.8）；D-24 后这些不证明目标 Humble 自带库，须在目标环境重验 | G-BUILD/G-REL + IM-01-01/02/03、IM-09-02、IM-10-01：正式 `dclcpp`/`dclpy` clean install、SBOM、ABI/version、目标 Humble 库/环境 Gen 重验与可复现构建待实现 |
| R-02 | Q-02 / §6.2–6.5 | PASS（设计级/限定）：PC-06 官方 `-ppPath` capture/markers/depfile/source-map、两根规范化 Gen 输出一致、include 变更重建、malformed/missing/reopen/wstring 拒绝、原子版本发布与失败旧树保留；发现官方 Gen JVM identity-hash 注释需规范化（C.9） | G-IDL/G-BUILD + IM-03-01..07：生产 emitter 集成 capture/depfile/规范化/诊断与完整 corpus |
| R-03 | Q-02 / §6.6、§6.7 | PASS（设计级/限定）：PC-06 真实 37 IDL/61 struct 非默认字段 CDR roundtrip/属性相等/负向边界；多类型 clean public↔stock fixture enum/string/array/bounded sequence CDR 字节一致与 validate/非法输入拒绝（C.9） | G-IDL/G-API + IM-03-04/05、IM-07-03/04、IM-09-01：全 61 类型 clean public class/adapter 生成与正式 GEN-02/03 |
| R-04 | Q-02/09 / §6.5、§6.7 | PASS（设计级/限定）：PC-06 跨包前缀安装、C++ clean CMake consumer、Python scoped 包两种 import 顺序/共享类身份、owner/schema 冲突拒绝、原子发布与旧版本保留（C.9） | G-IDL/G-BUILD + IM-03-06/07、IM-07-04、IM-09-01：正式版本化依赖包、卸载与冲突诊断 |
| R-05 | Q-03 / §2.4、§3.7、§5.1–5.3 | PASS（设计级/限定）：PC-07 真实 Fast DDS 阶段 rollback、live-topic 删除拒绝、同名不同 type 冲突、domain75/76 隔离、**探针级故障标志保留/重试（非 SDK 真实 delete failure）**、锁保护并发 create/close、30 lifecycle ASan/UBSan 与 R-05 TSan probe data-race=0（warning block 含探针调用帧，锁环位于未 instrument SDK；C.10） | G-LIFE/G-API + IM-02-01..06、IM-05-05、IM-09-03：全 API/失败树/并发 sanitizer 回归、**真实 Fast DDS delete-failure 并发/retry** |
| R-06 | Q-04 / §4.3 | PASS（设计级/限定）：PC-07 实际 Fast DDS 两 Client×100 GUID/seq/payload/foreign 过滤、实际 serialize-failure write、preallocated capacity/full/alloc/deadline/late/dup/foreign ledger（C.10） | G-SVC + IM-06-02/03/05、IM-09-03：实际 response-copy/full capacity/error/CV 与 Client 生产集成 |
| R-07 | Q-04/06 / §4.2–4.4、§4.5–4.6、§5.1–5.3 | PASS（设计级/限定）：PC-07 实际 DDS response/identity；500 terminal races + CV wake + 100 stop/write barriers + 100 reset handoffs、pending=0（C.10） | G-SVC/G-LIFE + IM-06-03/04/05、IM-07-06、IM-09-03：真实 Server handler exception/多 Server/first valid/wait_for_service 与完整 stop/close/reset |
| R-08 | Q-05 / §5.4–5.5 | PASS（设计级/限定）：PC-07 真实 typed DDS callback + 100 cyclic weak-slot GC、blocking stop/join、Busy close、close 后外部 write-only 投递不回调（无活跃 reader/ack oracle）、异常隔离、SIGINT、子进程退出（C.10） | G-LIFE/G-API + IM-07-01/02/07、IM-09-03：生产 dclpy facade/异常翻译/GC-close race/解释器终止 |
| R-09 | Q-06 / §4.5–4.6、§5.1–5.3 | PASS（设计级/限定）：PC-07 实际 WaitSet/Guard 1000 pre-trigger、ready>16 RR、invalid sample skip、dual spin/topology/close Busy、probe-model callback reentry WouldDeadlock、idle 80ms/sticky stop 0ms、running stop nonblocking、1000 lifecycle；ASan/UBSan；TSan probe data-race=0、warning block 含探针调用帧但锁环位于未 instrument SDK，已记录边界（C.10） | G-LIFE + IM-05-01..05、IM-09-03：生产 Executor/持续调度/完整 TSan（含 probe↔SDK 锁序）与 sanitizer 回归 |
| R-10 | Q-07 / §3.5–3.7、§4.2–4.4 | PASS（限定物理环境/原型对象）：PC-04 授权直连双物理机、domain75、20/20 正例 + 3 物理负向、RX 计数器；QoS 负向沿用 EV-27；远端无 ROS（C.7） | G-WIRE + IM-09-01/02：正式 installed `dclcpp`/`dclpy` 复验；新环境/机器人需重新授权 |
| R-11 | Q-08 / §1.5 MD-Q05 / §8.1–8.2、附录 A.7 | PASS（设计级原型校准，历史 pinned 环境）：PC-08 统一 LowState 1.5ms harness；stock p99 180us vs DCL-like C++ 190us（1.06×，转换 641/512ns），Python stock binding 230us（1.21×，非正式 dclpy），零 gap/dup；短时/单进程/无 30min×3（C.11）；D-24 后须在目标 Humble 自带库重验 | G-PERF + IM-09-04：正式 installed DCL C++/Python 在目标 Humble 环境 30min×3、pressure/Server、RSS 分解、pending/stop 与 D-21 冻结 |
| R-12 | Q-09 / §2、§3、§6 | PASS（设计级/限定，历史 pinned SDK/Gen 2.1.3 环境）：PC-01 当前声明/`.pyi`/公共头扫描；PC-02/PC-06 clean public↔stock bridge、导出/可见性/DSO ABI、类型名/CDR/Python validate 与头零 SDK 扫描（C.6/C.9）；D-24 后须在目标 Humble 库/环境 Gen 重验 | G-API/G-REL + IM-03-05/07、IM-07-03/04、IM-10-02：全部 API/默认值/构造/异常/线程 parity、目标环境重验与 release ABI 审查 |
| R-13 | Q-07/09 / §6.9、§3.5、§1.4 MD-F07.2 | PASS（设计级/资格原型，历史 pinned SDK/Gen 2.1.3 环境）：PC-06 CLI/msg/srv/嵌套/边界/负向/确定性/无 ROS；type-name/CDR/service pair；冻结转换器输出重建并本地 C++/Python↔Humble Topic/Service GEN-14 8/8（`DRIVER_PASS`）；PC-04 物理转换 IDL 互通（C.9/C.7）；D-24 后须在目标 Humble 库/环境 Gen 重验 | G-IDL-07/G-WIRE + IM-03-08/09、IM-08-03、IM-09-01/02：正式 `dcl-idl convert-ros` 安装/CMake/示例/完整语法、目标环境 Gen 兼容与 GEN-11..14 |

风险关闭与残余门禁：R-01..13 的设计阶段收口已完成，无设计阶段 P0/P1 blocker；R-10 保持限定物理环境/原型对象 PASS，其余设计级结果均为限定探针/原型并明确按 D-23 映射到实现阶段 Gate/IM 任务。局部 probe 不进入正式生产仓库；实现阶段未满足对应 Gate 时必须保持 FAIL/BLOCKED，不得以设计级收口替代正式实现、安装、性能或发行资格。不得为降低风险条数扩展产品范围或改变用户已确定的单一 `dclcpp` 实现。

**D-24 依赖基线调整对风险台账的影响**：R-01..R-13 现有 PC-04..PC-09 探针/证据均在历史独立 pinned SDK（Fast DDS 2.6.9 + Fast CDR 1.0.28 + foonathan_memory 0.7.1）与历史 Gen 2.1.3 上采集（PC-04 中 DCL 侧为历史 pinned 2.6.9+1.0.28，对端为当时宿主 Humble 2.6.10+1.0.24），**不证明目标 ROS 2 Humble 自带库或环境 Gen 版本**；D-24 后须在目标 Humble 环境记录实际包版本/库 hash/ABI 与 Gen 版本/指纹并重验。该重验按 D-23 映射到 G-BUILD/G-IDL/G-API/G-LIFE/G-SVC/G-WIRE/G-PERF/G-REL 与 IM-01/03/05/06/07/08/09/10；未通过前对应 Gate 保持 FAIL/BLOCKED。各风险的历史证据路径与设计级结论保留用于设计与合同审查，不升级为目标环境资格 PASS。

**用户确认的设计决策（2026-12-26）**

| ID | 决策 | 应用范围 | 状态 |
| --- | --- | --- | --- |
| D-01 | 项目/设计名保持 DCL；代码标识统一为 C++ `dclcpp`（namespace、`include/dclcpp/`、CMake package/target `dclcpp`/`dclcpp::dclcpp`、`dclcpp::TypeTraits`、`dclcpp::Error`）与 Python `dclpy`（import 包、`DclpyError`、`dclpy._dclpy`）；生成 CMake 函数 `dclcpp_generate_types`、CLI `dcl-idl`、factory token `_dclpy_factory`。 | §1–§7、`docs/README.md` 与本文件；历史 EV 证据文件名保留原样，不改写历史记录（见附录 C.1 EV-21 标注） | APPLIED（文档） |
| D-02 | 公共 C++ 头文件（`include/dclcpp/` 与生成业务公共头）不得 include 或声明 Fast DDS/Fast CDR 类型；`dclcpp::dclcpp` 仅 PRIVATE 链接 SDK；`TypeTraits<T>` 仅暴露 `dds_name`/`type_identifier`/`validate`/`message_type()`，`message_type()` 返回公共不透明 `dclcpp::MessageTypeDescriptor`，官方 Gen `PubSubType`/序列化只在私有生成单元；公共头扫描列为 Gate。 | §1.5 MD-Q01/Q04、§2.3、§2.8、§3.1、§3.5、§6.1–6.5、§6.7、§7.1–7.2、附录 A.6、§8.1 G-BUILD/G-API、附录 B.2 任务 | APPLIED（文档） |
| D-03 | IDL 生成支持并默认同时产出 C++ 与 Python；CMake `LANGUAGES` 默认 `CXX;PYTHON`，CLI `--language` 默认两者；显式 `CXX`-only 仅作为无 Python 环境的裁剪优化，默认/主资格路径必须覆盖两者。 | §1.4 MD-F02.1/F02.2/F08.1、§6.2–6.5、§6.7、§7.2、附录 A.6、§8.1 Gate、附录 B.2 的 IM-01/03/07/10 | APPLIED（文档） |
| D-04 | `Context::Options.domain_id` 使用 `std::optional<uint32_t>`：未设置时采用 profile 的 domain，否则采用 SDK 默认 0；显式整数覆盖 profile；Python 对应 `Optional[int] = None`；显式值/生效值校验与 profile 解析失败按 §3.6–§3.7 返回错误。 | §3.2、§3.3、§3.6、§3.7、§7.4、附录 B.1/B.2 | APPLIED（文档）；验证仍需 R-12/Q-01 资格 |
| D-05 | `Durability::TransientLocal` 为显式 opt-in 的条件支持：V1 基线为 `Volatile`，Server endpoint 固定 `VOLATILE`；补全 history/resource、匹配与 late-join 合同，新增 `TOP-08` 资格；在资格未通过前不得标 PASS。 | §1.4 MD-F06.2、§3.6–§3.7、附录 A.2/TOP-08、§8.1 G-TOPIC/G-WIRE、附录 B.1；不改变既有 R 风险状态 | APPLIED（文档）；资格 OPEN/PARTIAL |
| D-06 | 生成产物采用 scoped + umbrella + scoped Python：C++ 提供 `<package>/<package>.hpp` umbrella 与按 IDL module scope 的 scoped 公共头；Python 仅按 `<package>.<module>.<Type>` 导入，不生成包顶层类型 alias；同步修正所有示例与生成合同。 | §3.4、§6.2–§6.3、§6.7、§7.1、§7.4、附录 B.2 的 IM-03/07/08 任务 | APPLIED（文档）；exact header 路径由 G-IDL-01 冻结 |
| D-07 | 项目/仓库整体名为 DCL（DDS Client Library）；C++ 组件 `dclcpp`（CMake package `dclcpp`，导出 target `dclcpp::dclcpp`），Python 组件 `dclpy`。不设额外内部子库或中间层；旧工作名不再作为当前名称。 | §1–§7、`docs/README.md`、根 `README.md`；历史审查记录仅加名称说明 | APPLIED（文档） |
| D-08 | 纯 Fast DDS 名称模型与端点命名：Topic 直接使用显式 DDS topic 名称；Client/Server 显式接收 request/response DDS topic 名称；不提供额外名称模式/ROS 2 名称解析，Node 只保留逻辑名称；端点类为 `Publisher`/`Subscriber`、`Client`/`Server`，异步句柄为 `ResponseFuture<R>`；保留 Request/Response 消息 payload 对称。 | §3.1–§3.5、§4.1–§4.4、§5、§6.2、§7.1、附录 A/B 受影响名称 | APPLIED（文档） |
| D-09 | 术语按归属统一：Fast DDS 侧统一写 Fast DDS，DCL 侧统一写 DCL/`dclcpp`/`dclpy`；历史错误模型为 `FastDdsFailure`/`fastdds_code`，已由 D-29 的 Fast DDS 基础码 + DCL 扩展模型取代；历史证据路径中的旧文件名保留并加说明。 | §1–§8、示例、错误合同、任务/用例与附录 C 历史文件名说明 | APPLIED（文档，D-29 更新） |
| D-10 | 内部实现概念精简：公共 API 仅暴露实体与必要的请求状态 `RequestState`；内部仅用内部控制块/共享控制块概念描述所有权、锁与生命周期，不规定逐实体状态类名，不改变行为合同。 | §2.3–§2.5、§3.2、§3.7、§4.5–4.6、§5.1–5.3、§7.5、任务表 | APPLIED（文档）；实现内部类名自由 |
| D-11 | 异步请求句柄最终保持 `ResponseFuture<R>`（C++/Python 同名），与 Service 消息 payload 类型 `Request`/`Response` 及端点 `Client`/`Server` 区分；不引入 `ServiceFuture` 或兼容别名。 | §3.1–§3.3、§4.3、§8.4 与 README 摘要 | APPLIED（文档） |
| D-12 | 公共接口不构造聚合结果/状态结构体：删除 `SpinResult`，`Executor::spin_once(timeout)` 返回 `void`；保留 `RequestState` 观察异步请求终态，保留 `ErrorCode::Timeout` 与请求终态 `TimedOut`/`Stopped`。原直接查询 incompatible QoS 的接口已移除；匹配计数接口由 D-27 改为 ROS2 风格 `get_subscriber_count()`/`get_publisher_count()`。 | §3.1–§3.3、§3.6、§4.1、§4.5–§4.6、§5.3、附录 A/B/C 受影响 oracle 与任务 | APPLIED（文档，D-27 更新） |
| D-27 | 参考 ROS2 rclcpp 对齐 DCL 公共接口：保留 `Publisher`/`Subscriber`/`Client`/`Server` 类名与 `create_subscriber`/`create_server` 工厂名、保留 `subscribe` 主动读取名与 DCL 显式 `close()`/`is_closed()` 生命周期；`Node::name()` 改为 `get_name()`；匹配计数改为 `get_subscriber_count()`/`get_publisher_count()`；新增 `get_qos()`/`get_topic_name()`/`Client::service_is_ready()`/Client/Server request-response topic getters；当前不提供 QoS event callback（后续 QoS 策略与事件完整后再统一引入）；不引入 ROS graph/多线程/CallbackGroup。 | §3.1–§3.2、§3.6、§4.1、§4.5–§4.6、§5.3、README、docs/ros2-msg-srv.md、附录 A/B 任务 | APPLIED（文档/代码） |
| D-28 | RAII ownership + 可选 `close()`：public Publisher/Subscriber/Client/Server owning `shared_ptr` 持有 Endpoint 内部控制块并强持 Node；Node 以弱索引登记 endpoints；Context 以弱索引登记 Nodes 并在析构时无条件 shutdown；最后一个 endpoint handle 释放自动关闭 Fast DDS entity、释放 Topic lease 并注销；callback/maintenance 中析构的资源进入 Context deferred cleanup 安全排空。公共 endpoint/Node `is_closed()` 移除；`close()` 保留为可选提前关闭/错误报告入口；公共 Executor 仍保留线程协调接口。同步更新示例/Docs/测试，Node 工厂与 ROS2 风格接口保持不变。 | §2.3–§2.4、§3.1–§3.2、§5.1–§5.4、README、docs/ros2-msg-srv.md、示例与测试 | APPLIED（文档/代码） |
| D-29 | 错误模型收敛为 Fast DDS 基础错误码 + DCL 扩展：`ErrorCode` 0..13 与 Fast DDS `ReturnCode_t` 数值/语义对齐，仅保留 `Cancelled`/`CleanupFailed` 两个 DCL 扩展；公共 `Error` 仅保留 `code()` + `what()`，移除 `operation()`/`endpoint()`/`fastdds_code()` 及原始 Fast DDS 返回码暴露；Fast DDS 返回码仅在内部映射，未知/bool-null 失败映射 `Error`；原 `InvalidArgument`/`TypeConflict`/`QosConflict`/`Closed`/`Busy`/`ExecutorStopped`/`NotAttached`/`CapacityExceeded`/`WouldDeadlock`/`FastDdsFailure` 分别复用基础码或 `Error`（见 §5.3）。 | §3.1–§3.2、§4.1、§4.3、§5.3、附录 A/B、Python stub、README | APPLIED（文档/代码） |
| D-13 | 公共限制不使用 `Limit<T>` 包装：`QoS` 使用直接字段 `max_samples`、`max_instances`、`max_samples_per_instance`、`max_blocking_time`；`Client::Options` 使用直接字段 `pending`、`default_timeout`；映射 Fast DDS 时使用解析后的字段值。 | §1.1、§3.1–§3.6、§4.3、§5.3、§7.1、附录 A/B/C 相关默认/任务/实验 | APPLIED（代码/文档） |
| D-14 | 内部按功能命名：typed header 桥接声明与 namespace 使用全局 `dds` / `include/dclcpp/dds.hpp`；运行时实现用 `src/`；Fast DDS 边界用 `src/fastdds/`；禁止 `detail`/`core` 作为目录、namespace 或内部概念名。 | §2.3–§2.4、§3.2、§6.8、§7.1、§7.5 与任务/测试缝说明 | APPLIED（文档） |
| D-15 | ROS 2 产品主目标为 compatible-IDL wire-first；build-time `dcl-idl convert-ros` 支持 `.msg`/`.srv`→OMG IDL（无 ROS runtime、`.action` 不支持）；`dclcpp`/`dclpy` 只接收 OMG IDL，不直接支持 ROS 2 文件；topic/service 名称仍由应用显式传入。 | §1.2–§1.6、§2.7、§3.4–§3.5、§6.2/§6.9、§7、附录 A/B/C、README 摘要 | APPLIED（文档）；GEN-11..14/G-IDL-07/R-13 尚待资格 |
| D-16 | `QoS` 限制字段默认 0 表示未配置并使用 §3.6 工程默认，显式正数覆盖默认，非法负数/溢出/一致性违规拒绝；`Client::Options` 的 `pending` 默认 64、`default_timeout` 默认 1s，必须为正；创建/快照时解析。`Limit<T>` 已移除。 | §3.2–§3.3、§3.6、§4.3、§5.3、附录 A/B 任务与测试、README | APPLIED（代码/文档） |
| D-17 | 公共业务消息采用 clean value class；私有生成单元原样编译 stock Gen class/PubSubType，生成适配器在 DCL bridge 边界做 public↔stock 值转换；`MessageType`/`TypeTraits`/`dds` ABI 在 §6.8 冻结；不重写 CDR，公共头零 SDK 类型。 | §3.2、§6.1/§6.7/§6.8、IM-03-05、PC-02、G-IDL/GEN 验收 | APPLIED（文档）；PC-02 单类型 PoC PASS（C.6），正式实现待 IM-03-05 |
| D-18 | 新增轻量 `Executor::is_stopped()`（C++/Python，noexcept/atomic snapshot，不抛关闭错误）用于观察 sticky stop；`spin_once` 仍返回 `void`，不引入结果结构体。 | §3.1–§3.3、§4.5–§4.6、§5.3、EXEC-05/06、IM-05-03/IM-07-01/IM-08-04 | APPLIED（文档） |
| D-19 | **历史记录（Fast DDS 相关库/Gen 版本 pin 部分已被 D-24 取代）**：依赖最初 pin 为 Fast DDS 2.6.9 + Fast CDR 1.0.28（Fast DDS v2.6.9 上游 `fastrtps.repos`/submodule 配套，无补丁）、foonathan_memory 0.7.1、Fast DDS-Gen 2.1.3（源码构建 jar SHA256 `71916341...`）、pybind11 2.9.1-2、OpenJDK 11.0.33.1、Ubuntu 22.04 系列/GCC 11.4.0/CMake 3.22.1/Python 3.10.12；pinned SDK 产物 `.comment` 为 GCC 11.4.0-1ubuntu1~22.04.3，当前主机为 22.04.5，PC-08 fresh rebuild 行为 smoke 通过但 SHA256 不同（C.11）；Humble 历史存在 `ros-humble-fastrtps 2.6.9-1`（2024-11-20），Humble Fast CDR 标签为 1.0.24/1.0.29（无 1.0.28），PC-04 已验证与 Humble 2.6.10+1.0.24 peer wire 互通。完整 commit/SHA256/许可证见 C.8/C.11 | §1.7、§7.2、§7.4、PC-05/PC-08、C.8/C.11、R-01/R-12；正式发行 SBOM/ABI/clean-install/可复现构建归 IM-01/IM-10 | APPLIED（历史用户确认；PC-05 候选依赖基线已由 D-24 取代，仅保留证据溯源；PC-08 记录构建可复现性缺口） |
| D-20 | 发行/安装模式采用 **Install tree + 外部 SDK**：V1 交付 `dclcpp`/`dclpy`/`dcl-idl` 及生成业务包安装树，Fast DDS/Fast CDR/foonathan SDK 由目标 ROS 2 Humble 系统库提供（D-24 修订：不固定版本、记录实际版本/哈希）并通过 CMake package/prefix 解析；不在 wheel/安装树内捆绑 DDS SDK；如后续考虑 wheel/捆绑须重新决策并补齐许可证/ABI/clean install 证据 | §7.2、§7.4、§1.7、PC-05、C.8、R-01 | APPLIED（用户确认；正式 clean install 归 IM-10） |
| D-21 | 性能采用相对候选预算：C++ DCL p99 ≤ 2×同 run/同配置 stock Fast DDS p99；Python DCL p99 ≤ 2×同 run C++ DCL p99；reliable 受控速率无 gap/dup；30min×3 无持续 RSS/内存增长趋势；受控条件下 close/stop ≤ 1s、stop 不阻塞 callback；close/stop 后 pending=0。由 Q-08/IM-09-04 正式实测、DC-07 冻结；不预设硬实时 SLA，不将 prototype 数字当产品结果 | §1.5 MD-Q05、§8.2、PC-05/PC-08、C.8/C.11、R-11、IM-09-04 | APPLIED（用户确认候选预算；PC-08 原型校准仅参考；正式性能资格仍待 Q-08/IM-09-04） |
| D-22 | 排期/团队假设为 1 名全职实现工程师（1 FTE，5 工作日/周）；52 个 IM 任务在 B.2/C.8 给出 owner 角色、工程估算（基础 191 pd ≈ 38.2 周，另计 20% 管理储备为 230 pd ≈ 46 周）、依赖关键路径 112 pd 与串行排期；RE/GE/QE/DOC 为同一工程师角色帽，REV 独立审查不计入 1 FTE；估算非交付承诺，T0=DC-07 PASS/IM-01 授权 | §8.3、附录 B.2/B.3、PC-05、C.8、IM 任务执行 | APPLIED（用户确认 1 FTE 假设；估算/排期为计划输入） |
| D-23 | 用户批准将已完成设计级收口后的残余验证转为**实现阶段门禁**：R-01～09、R-11～13 的设计级结果按条件记 PASS（限定探针/原型），同时必须逐项映射具体 Gate/IM 任务/测试 case（R-01→G-BUILD/G-REL + IM-01-01/02/03、IM-09-02、IM-10-01；R-02→G-IDL/G-BUILD + IM-03-01..07；R-03→G-IDL/G-API + IM-03-04/05、IM-07-03/04、IM-09-01；R-04→G-IDL/G-BUILD + IM-03-06/07、IM-07-04、IM-09-01；R-05→G-LIFE/G-API + IM-02-01..06、IM-05-05、IM-09-03；R-06→G-SVC/G-LIFE + IM-06-02/03/05、IM-09-03；R-07→G-SVC/G-LIFE + IM-06-03/04/05、IM-07-06、IM-09-03；R-08→G-LIFE/G-API + IM-07-01/02/07、IM-09-03；R-09→G-LIFE + IM-05-01..05、IM-09-03；R-10→G-WIRE + IM-09-01/02；R-11→G-PERF + IM-09-04；R-12→G-API/G-REL + IM-03-05/07、IM-07-03/04、IM-10-02；R-13→G-IDL-07/G-WIRE + IM-03-08/09、IM-08-03、IM-09-01/02）。该映射不降低正式实现、clean install、SBOM/ABI、G-PERF 或独立 DC-07 要求；未满足门禁仍为 FAIL/BLOCKED | §8.4 风险台账、PC-06..PC-09、C.9–C.12、B.2/B.3、§8.5 | APPLIED（用户批准；残余实现门禁待 IM 阶段） |
| D-24 | **依赖策略调整（用户确认）**：不再固定 Fast DDS 相关库版本，改用目标 **ROS 2 Humble 自带 Fast DDS/Fast CDR/foonathan 系统库**（当前主机实测 2.6.10/1.0.24/1.2.0 vendor 仅作环境记录）；Fast DDS-Gen 版本也不固定，使用环境可用的官方 jar，构建/配置时记录版本/SHA256 并验证 parser/AST/生成兼容性，不兼容或缺席 fail closed；D-20 Install tree + 外部 SDK 保留，外部 SDK 指目标 Humble 系统库且不捆绑；DCL 仅使用其 DDS 库/头文件，不链接 `rclcpp`/`rmw`/`rosidl`/`rcl`；PC-04..PC-09 基于历史 pinned SDK 2.6.9 + Fast CDR 1.0.28 + Gen 2.1.3 的证据仅作历史/环境限定，目标 Humble 库/环境 Gen 的重验归 D-23 实现阶段门禁；正式 DC-07 仍 NOT STARTED | §1.4 MD-Q06、§1.7、§2/§3/§5 DDS 表述、§6、§7.2–7.4、§8.1–8.5、附录 C.8–C.12、R-01..R-13、IM-01/03/05/06/07/08/09/10 | APPLIED（文档）；目标环境重验 OPEN，归 IM 门禁 |
| D-25 | **V1 冻结基线（用户确认）**：正式 repo 为 `https://github.com/SiYueY/dcl.git`、集成分支 `mini`；版本 `dclcpp`/`dclpy`/`dcl-idl`/生成业务包为 `0.1.0`，SONAME 为 `libdclcpp.so.0`/`lib<package>.so.0`；SBOM 采用 CycloneDX 1.5 JSON；当前主机未安装 fastddsgen，Gen jar 由目标环境提供并作为 IM-01/IM-03 前置（IM-01-01 记录实际版本/SHA256/来源与兼容性验证后才允许 IM-03 通过生成门禁）；§6.8 八项生成合同冻结值与 §6.9 CLI 契约为 V1 基线；发布 scope 为 Ubuntu 22.04 amd64/GCC 11.4/CMake 3.22/Python 3.10/C++17 + 目标 ROS 2 Humble 自带 DDS 系统库、Install tree + 外部 SDK、无 wheel/无 ROS runtime/无 ARM64/Jazzy/Security | §6.2–§6.9、§7.1–§7.4、§8.5、IM-01-01/IM-03/IM-10、冻结记录 `dc07-preflight/dc07-freeze-record.md` | APPLIED（用户确认；独立复审后写入正式冻结记录） |
| D-26 | **V1 类型接入简化（用户确认）**：DCL 不实现完整 `dcl-idl`/`dclcpp_generate_types`/clean public value class/adapter/AST emitter/manifest/自动 Python 类型生成；改为提供 `docs/ros2-msg-srv.md` 官方工具步骤与 `tools/ros2/convert_ros.py` 极简封装（调用外部 `rosidl translate`/`rosidl_adapter` 与 `fastddsgen -typeros2`）。DCL 公共 C++ 模板直接以生成的 `*PubSubType` 为模板参数，使用 `PubSubType::type` 作为消息数据类；运行时从实际 `TopicDataType` 获取 wire type name 并自动生成本地 `type_identifier`；移除 `TypeTraits<T>`、用户 `MessageTypeDescriptor` 工厂、`type_identifier`/`validate` 公共契约；DCL 公共头仍零 Fast DDS/Fast CDR，生成 stock C++ 头属于应用构建输入并自行链接 Fast DDS/Fast CDR；不打包 Java/Python/ROS 工具。完整生成器/Python 类型绑定及 `GEN-01..13`/`G-IDL-01..07` 标 deferred/out of V1 scope | §1.2–§1.4、§3.2–§3.5、§6、§7.1–§7.4、§8.1、附录 A.5/A.6/B.1/B.2；`docs/ros2-msg-srv.md`、`tools/ros2/convert_ros.py` | APPLIED（用户确认；设计/开发计划同步调整） |

**待用户决策与外部条件**

1. **性能阈值与 SLA（MD-Q05）**：用户已在 PC-05 确认相对候选预算（D-21、C.8），PC-08 完成设计级原型校准（C.11，非正式 G-PERF）；正式 Q-08/IM-09-04 的 30min×3、pressure/Server、安装后 `dclcpp`/`dclpy` 与 D-21 冻结仍未完成，不预设硬实时 SLA；若实测不可满足或需增加吞吐硬门槛，须回到用户确认，不得擅自放宽。
2. **物理双机互操作（MD-F07.1 / R-10）**：PC-04 已在授权直连双物理机、domain75、原型探针对象上完成 20 正例 + 3 负向（C.7），R-10 限定 PASS；正式 installed `dclcpp`/`dclpy` 产物复验与任何新平台/网络/机器人环境须另行授权（IM-09-02），不配置真实机器人环境、不发送真实控制指令。
3. **依赖/安装与发布（R-01/R-12/R-13）**：用户已确认 D-24 依赖策略调整：不再固定 Fast DDS/Fast CDR/foonathan 版本，使用目标 ROS 2 Humble 自带系统库；Fast DDS-Gen 版本也不固定（环境官方 Gen + 兼容性验证）；D-20 安装模式保留（外部 SDK = 目标 Humble 系统库，不捆绑、不链接 ROS runtime）。D-19 的版本 pin 仅保留为历史记录及 PC-05/PC-08 证据溯源；PC-08 的记录（pinned SDK 为 GCC 22.04.3 构建而当前主机为 22.04.5、fresh rebuild 哈希不同但行为 smoke 通过，C.11）为历史环境观察，不再作为当前版本约束。正式可复现构建、目标 Humble SDK 包版本/库 hash 与 ABI、SBOM/许可证打包、clean install/uninstall 归 IM-01/IM-10；`convert-ros` 正式工具安装/集成、环境 Gen 兼容性与 GEN-11..14/G-IDL-07 归 IM-03-08/09（PC-03/PC-06/PC-04 仅有历史预检/原型证据）。
4. **已确认项**：`Durability::TransientLocal` 按 D-05 为显式 opt-in 条件支持；ROS 2 目标按 D-15 为 compatible-IDL wire-first + build-time msg/srv 转换；QoS 限制字段按 D-16 采用零值未配置语义；D-19..D-22 的安装/性能候选预算/1 FTE 排期历史决策、D-23 的实现阶段门禁映射、D-24 的 ROS 2 Humble 自带库/环境 Gen 不固定版本策略、D-25 的 repo/branch/版本/SONAME/SBOM/§6.8 生成合同/发布 scope 冻结基线均已确认。上述均不改变剩余资格由对应测试/Gate 管理，未获得目标环境证据前不得标 PASS 或放宽合同。
5. **DC-07 准入与独立审查**：PC-01..PC-09 证据包（C.6–C.12）与 D-25 冻结基线已形成，设计阶段无 P0/P1 blocker；最终 R3 DC-07 结论必须由独立 reviewer 签署；repo/branch、版本命名、SBOM 格式、§6.8 生成合同与发布 scope 已由 D-25 冻结（Gen jar 为 IM-01/03 前置，见冻结记录）；当前 DC-07 仍 NOT STARTED，生产开发未获批准。

### 8.5 DC-07 独立设计基线审查与退出流程

R2 准入预检（2026-12-26）保留为历史记录：当时 §1–§6 已收敛并完成部分声明/隔离探针，R-01～09、R-11～12 为 PARTIAL，R-10 物理环节 BLOCKED，故预检 REJECTED，不开始正式 DC-07、不冻结、不启动 IM-01。R3 文档完成 D-15..D-23、MD-F07.2、GEN-11..14、G-IDL-07、R-13、IM-01-04、IM-03-08/09 与 PC-01..PC-09；PC-01..PC-03 预检 PoC 见 C.6、PC-04 授权物理双机互操作见 C.7、PC-05 依赖/预算/1 FTE 排期见 C.8、PC-06..PC-08 设计级收口见 C.9–C.11、PC-09 预检证据清单/缺口报告见 C.12。按用户批准 D-23，R-01～09、R-11～13 已完成设计级收口并映射实现阶段门禁，R-10 保持限定物理环境/原型对象 PASS；设计阶段无 P0/P1 blocker。**但正式 DC-07 结论仍不能由本文件宣称 PASS**：独立 reviewer 尚未按下列步骤核验并签署，DC-07 正式状态仍 NOT STARTED，正式实现/发行未获批准。

R3 预检/正式审查需在独立 reviewer 完成以下步骤后另行记录结论；PC 收口证据齐备但当前正式状态仍 NOT STARTED：

1. 需求 review：每细分 MD-F/Q（含 MD-F07.2）的存在、范围、唯一权威、可执行 acceptance。
2. 架构 review：禁止反向/循环依赖、single dclcpp implementation、Fast DDS ownership、build/runtime/scope，以及 DCL 公共头零 SDK 与直接消费生成 `*PubSubType` 的边界（D-26）。
3. 合同 review：逐 API 对照 C++/Python 声明/default/error、状态转换/lock-order/linearization/failure rollback、wire identity，含 QoS 限制字段零值解析与 `is_stopped()`。
4. Generator review：AST/owner、scope/key/bounds、determinism、Fast DDS signatures、installed cross-package consumer、`convert-ros` 作用域/type-name/CDR/service pair、无 ROS runtime。
5. 原始 evidence review：R-01..13 逐条核对 logs/hash/actual results，不能用原型正例覆盖未验风险；明确历史 pinned 证据与 D-24 目标 ROS 2 Humble 自带库/环境 Gen 的边界，记录目标环境实际包版本/库 hash/ABI 与 Gen 版本/指纹；EV-21 必须按当前 §3.2/§3.3 重验。
6. Implementation readiness：52 个 IM 任务依赖无环、每需求有 case 和 owner、PC-01..PC-09 证据记录完成、D-23/D-24 实现阶段门禁映射明确（含目标 ROS 2 Humble 自带库/环境 Gen 重验）、repo/branch、资源/质量目标、各 Gate 可执行；对每项 defect 定级和责任人/复审要求。
7. 独立结论记录：PASS / REJECTED；P0/P1 必须闭合，P2 可明确限制或接受；如需修改，回到唯一 Authority 并重新审查受影响路径，不新增平行文档。用户确认冻结时记录 R3 or subsequent qualified baseline fingerprint、批准人、日期及风险边界；D-24 下还须记录目标环境的 ROS 2 Humble Fast DDS/Fast CDR/foonathan 实际包版本、库路径/SHA256/ABI 与所用 Fast DDS-Gen 版本/jar 指纹。D-25 已冻结 repo `https://github.com/SiYueY/dcl.git` + `mini` 分支、版本 `0.1.0`/SONAME `.so.0`、CycloneDX 1.5 JSON SBOM、§6.8 生成合同与发布 scope；当前资格主机 Humble 库版本/库 hash/SONAME 记录与 Gen 前置（当前主机未安装 fastddsgen，IM-01-01 记录目标环境 Gen 版本/SHA256/来源与兼容性验证后才进入 IM-03）见 `dc07-preflight/dc07-freeze-record.md`。冻结记录文件须与最终 rev5 指纹一致并在独立复审 PASS 后由用户签署批准人/日期。

必须逐项检查，不将本 checklist 或预检当作任何项已通过。

- [ ] DC-01：产品范围、真实语料、平台与依赖最终一致；未明示的新目标无权限纳入；D-15..D-25 产品决策一致。
- [ ] DC-02：单一 `dclcpp` 实现、生命周期、不变量、dependency graph 唯一且无外部项目合同耦合。
- [ ] DC-03：API、wire、pending/timeout、executor、GIL、close、error 关键剩余风险已闭合，具体语义不留给开发者猜。
- [ ] DC-04：G-IDL 关键方案已验证，实际 IDL 支持矩阵、preprocess/emit/factory/安装可执行；§6.8 生成合同冻结值（D-25：umbrella/scoped header、manifest v1、Python ABI tag、MessageType 桥接、值转换适配器、保留名/退出码/success.stamp）已逐项冻结并由 IM-03/07 按实际产物验证；ROS 2 转换映射与 type-name/CDR 已验证。
- [ ] DC-05：所有影响内部设计的 Q 验证原始日志可复核；PC-01..PC-09 预检证据与 C.9–C.12 已形成，设计级收口结果及 D-23/D-24 实现门禁映射已列（D-24 目标 Humble 自带库/环境 Gen 重验边界已登记）；R-10 物理限定证据见 C.7，正式 installed 产物复验与 R-13 正式转换资格不得以原型/文档替代；非必需 ARM64/Jazzy 不冒充通过；D-05 的 TOP-08 资格通过前保持未支持结论。
- [ ] DC-06：MD-F/Q 追踪、PC-01..PC-09 证据记录与 D-23/D-24 实现门禁（含目标 ROS 2 Humble 自带库与环境 Gen 重验边界）、52 个 IM 任务依赖/owner/退出、性能与质量预算、发行 scope、repo/branch 确定（D-25：`mini` 分支、版本 0.1.0/SONAME `.so.0`、CycloneDX 1.5 JSON、发布 scope），无不可执行空任务；D-04..D-25 的已确认决策在各文档条款一致落地（含 D-24 不固定 Fast DDS 相关库/Gen 版本、使用目标 ROS 2 Humble 系统库与 D-20 外部 SDK 口径、D-25 §6.8 生成合同冻结）；公共 ABI/版本/可复现构建与 Gate 可执行映射已冻结。
- [ ] 独立 reviewer 逐项检查合同冲突、状态转换、并发交错、错误/rollback、生成边界、转换工具、测试缝（clock/fault injection/XML 隔离）、实测证据；所有发现 P0/P1（会造成错误通信、生命周期安全问题、缺失必需能力、不可执行设计）闭合，P2 必须有明确处理/接受依据。
- [ ] 冻结记录：版本、日期、本设计文档内容/版本指纹、依赖 fingerprint（D-24 目标 Humble 环境实际包版本/库哈希/ABI 与所用 Gen 版本/指纹；D-25 冻结 repo/branch/版本/SONAME/SBOM/§6.8 合同/发布 scope 与 Gen 前置）、原型证据路径、剩余限制、批准人。通过后标记 Contract Ready 并允许 IM-01，非 Implementation Closed/Release Ready。冻结记录文件 `dc07-preflight/dc07-freeze-record.md` 必须与最终 rev5 指纹一致。

设计修订必须回到拥有该机制的对应章节；§8 与附录 B/C 仅更新任务状态、问题、证据。不得通过“已写代码如此”反向降低架构质量，不提前批准开发或发行。

## 附录 A：测试用例与验收目录

本附录集中定义全部 V1 测试 case 的 fixture、场景、oracle 与失败判据（正文只按 ID 引用）。所有 case 必须落成独立可执行 fixture，执行时记录 §A.7 模板字段与实际日志；未执行或未满足外部条件的 case 不得标 PASS。

### A.1 LIFE-01..04 与 WIRE-01 生命周期/互操作 case

| Case | 场景 / 注入 | Oracle |
| --- | --- | --- |
| LIFE-01 | Context 创建链（participant/publisher/subscriber/type/topic/endpoint）各阶段失败注入；非法 domain 与 XML/profile 拒绝 | 已获得资源按实际获得顺序反向删除、无半初始化 handle、返回错误保留 primary/cleanup 上下文；不残留可操作实体 |
| LIFE-02 | 同名 Topic 复用与引用计数；同 Context 同名不同 registered type/fingerprint/QoS 冲突；多 Context/domain；显式 close/shutdown 幂等 | type/owner/QoS 冲突拒绝；只有最后一个 Fast DDS endpoint 删除成功后才删除 Topic；一个 Context 关闭不影响另一个；重复关闭幂等 |
| LIFE-03 | 多 Node/多 Context ownership；drop 公共 owning handle；旧 wrapper 调用；callback 内 topology/blocking 调用 | 最后一个 endpoint handle 释放自动关闭并注销；Node/Context 仍存活时旧 handle 抛 Closed；callback 内析构走 deferred cleanup；无 parent-before-child 删除 |
| LIFE-04 | Fast DDS delete failure 注入与重试；cleanup-failed 父节点；最后 Context strong owner 析构 fallback | 失败保留具体 owner/依赖、已成功步骤不重复删除；cleanup-failed 只允许显式关闭重试；正常路径零残留，fallback 可诊断且不非法释放 |
| WIRE-01 | 目标 ROS 2 Humble 自带 Fast DDS ↔ rmw_fastrtps_cpp（记录实际包版本/库 hash，D-24）：隔离容器与授权跨物理机 UDP；Topic 与 Server/Client 双向；相同/不兼容 QoS、错误 name/type/domain；覆盖手写与 `convert-ros` 生成 IDL | 真实 payload 与 identity 一致；匹配与不匹配结果符合约定；转换 type-name/CDR/service pair 一致；不依赖 ROS graph；容器结果不冒充物理网络证据 |

### A.2 TOP-01..08 Topic 数据路径 case

| Case | 场景 | Oracle / 失败判据 |
| --- | --- | --- |
| TOP-01 | DDS name/type matrix；publish/subscribe 正常与负向 | 字段、类型、序列与匹配结果符合契约；无错误类型/名称匹配 |
| TOP-02 | C++/Python 四语言组合 payload | field equality、sequence、callback count 正确 |
| TOP-03 | invalid samples（DISPOSE/UNREGISTER/无效数据） | invalid sample 不回调、不伪造数据 |
| TOP-04 | outbound validation failure / already-closed object / publish-close race | 拒绝非法/关闭对象，无假成功，无 hidden retry |
| TOP-05 | slow handler 与 history/depth | 按 QoS history 行为，不额外排队/无界增长 |
| TOP-06 | callback throw | 本地诊断、其他合法 callback 继续 |
| TOP-07 | QoS offered/requested matrix、QoS 限制字段零值未配置解析（0 默认）、非法组合与 incompatible 诊断 | QoS 限制字段默认解析得到 §3.6 工程值、显式正数覆盖、非法负值/SDK consistency 拒绝；`get_subscriber_count()`/`get_publisher_count()` 与 `get_qos()` 结果符合预期，无伪匹配 |
| TOP-08 | TransientLocal 显式 opt-in、history/resource 限制字段、兼容/不兼容 durability matched/mismatch、late-join/重连历史、非法 depth/限制字段拒绝（D-05 条件资格） | 按 §3.6：兼容端点按 Fast DDS history 接收历史样本，不兼容无 match；不产生 DCL 额外队列/无界增长；非法配置在创建时拒绝并诊断；未通过本 case 前不得标记 TransientLocal 已支持 |
| SVC-06 | pending=`Client<RequestType, ResponseType>::Options::pending`（默认 64）/ expire+reserve | 不超容量，满时无 write，expire 释放 slot |

### A.3 SVC-01..13 Server/Client 竞争矩阵与验收 oracle

| Case | 精确路径 | 退出条件 |
| --- | --- | --- |
| SVC-01 | 实际 reply before Fast DDS sequence commit | mutex 保护 commit；payload 正确，pending=0（EV-16） |
| SVC-02 | 两 Client sequence 重叠、每 Client 100 个请求 | GUID/sequence 精确关联、全部 payload、无 cross client |
| SVC-03 | now==deadline / Fast DDS accepted crossing | deadline wins；无无效成功；失败前置不返回 ResponseFuture |
| SVC-04 | response/cancel/timeout/stop 竞争 | exactly one terminal；取消返回值准确；CV 无丢通知 |
| SVC-05 | 预分配/Fast DDS false/invalid identity/响应复制失败 | 不泄漏容量；accept 后 Failed snapshot；诊断保留、不重试 |
| SVC-06 | pending=`Client<RequestType, ResponseType>::Options::pending` / expire+reserve | 不超容量，满时无 write，expire 释放 slot |
| SVC-07 | late/duplicate/foreign/unknown | 不复活、不误关联、不增加 map |
| SVC-08 | stop during admitted write / idle sweep / reset | 不带旧 admission 穿越 reset；所有 pending 终态；running signal 不等 callback |
| SVC-09 | user handler exception / wrong response type | 不发送伪造 response；本地诊断；其他 callback 继续 |
| SVC-10 | close/remove after spin / concurrent Fast DDS write | running Busy 无副作用；idle drain+cancel；关闭后旧 handle Closed |
| SVC-11 | two servers / duplicate valid replies | first eligible response wins；后续响应忽略；不声称远端 exactly-once |
| SVC-12 | Fast DDS/C++/Python/Humble roles and generated IDL | 真实请求与响应 payload、实际 wire identity 全部一致；不依赖 ROS graph |
| SVC-13 | wait_for_service 未匹配/超时/已匹配/closed/Executor stop | 有界 advisory：匹配返回 true，超时返回 false 且不承诺下一请求成功；closed/stop 返回对应 Error；不消费 Executor 的 DATA_AVAILABLE 状态 |

### A.4 EXEC-01..07 Executor 调度验收 oracle

| Case | 场景 / 注入与 barrier 控制 | Oracle / 失败判据 |
| --- | --- | --- |
| EXEC-01 | 1000 次 Fast DDS guard wake-before-wait；注入 reset/commit/stop handoff barrier，测试可控 clock | 无丢失 sticky/deadline；每次 handoff 只释放 owner 一次；失败重复唤醒/卡死 |
| EXEC-02 | 真实 hot reader（backlog >16）+ Server/deadline 同时就绪；可控 clock 与 callback barrier | round-robin cursor 推进、无饥饿（在协作式 callback 时间内）；callback 顺序/计数符合 snapshot |
| EXEC-03 | running 中注入 create/add/remove/close；跨 Context/重复 attach；idle close 检查 stale WaitSet；callback 内调用 topology/blocking API | 在变更前拒绝并返回 Busy/WouldDeadlock；同 Context 限制生效；idle close 后无 stale Fast DDS WaitSet；无状态副作用 |
| EXEC-04 | 第二个/重入 spin、running stop/idle sweep/normal exit/reset vs active send 的 barrier 竞争 | 单 spin owner；stop 不等待 callback；reset 前完成 sweep 且无旧 admission 穿越；终态/异常准确 |
| EXEC-05 | `wait(0)` poll；progress-only、invalid sample、无数据；正常 spin_once 后保留 pending/association | 最多一个用户 callback；有效 callback/请求终态推进后按 §4.6 提前返回，无进展则等待至 idle timeout 后返回（`void`）；用 callback/`RequestState`/`is_stopped()`/可控 clock 观测，不检查返回枚举；invalid 不回调；不自动 stop |
| EXEC-06 | 无 pump timeout、failed wait/detach 注入、协同式 stop 延迟、maintenance drain barrier | idle timeout 与可控 clock 一致且有界返回（`void`）；sticky stop 由 `is_stopped()`/请求终态可观测；wait/detach failure 映射错误且不继续 dead reader；stop/drain 有界可观测 |
| EXEC-07 | 1000 次 topology/close race，配合 ASan/UBSan/TSan（明确第三方 SDK 未 instrument 边界） | 无 UAF/数据竞争/泄漏（限定可 instrument 范围）；race 计数与终态 ledger 可复核；不将未覆盖 SDK 部分冒充 full PASS |

### A.5 GEN-01..14 IDL 生成与包消费验收矩阵（deferred/out of V1 scope）

> D-26 调整：以下完整 `dcl-idl` 生成器/clean public value class/Python 业务包验收矩阵为 deferred，不属于当前 V1 交付；当前 V1 只需覆盖 `docs/ros2-msg-srv.md` 与 `tools/ros2/convert_ros.py` 的外部官方工具转换 smoke、生成 `*PubSubType` 直接作为 DCL 模板参数的编译/运行、以及与 Humble peer 的 wire/type-name/service 对照。

| Case | 状态 / 说明 |
| --- | --- |
| GEN-01..GEN-10 | deferred：原完整生成器/clean emitter/manifest/Python 产物验收不再对应当前 V1 |
| GEN-11..GEN-13 | deferred：ROS 2 `.msg`/`.srv` 解析与 DCL 自研转换器验收由官方 `rosidl_adapter`/`rosidl translate` 输入校验与 `tools/ros2/convert_ros.py` 薄封装 smoke 替代 |
| GEN-14 | 保留最小 C++ wire smoke：官方工具转换 → `fastddsgen -typeros2` → 生成 `*PubSubType` 直接用于 DCL → 与 Humble peer type-name/CDR/payload/service identity 核对 |

### A.6 G-IDL-01..07 Generator/Binding 资格要求（deferred/out of V1 scope）

> D-26 调整：完整 `G-IDL` 生成器/Python binding 资格为 deferred；当前 V1 公共头零 SDK 扫描、官方生成 MIME/type name/wire 校验与 C++ 直接消费生成 `PubSubType` 作为替代证据。

| ID | 状态 / 说明 |
| --- | --- |
| G-IDL-01..G-IDL-07 | deferred；不再要求 DCL 提供 IDL AST emitter、clean public value class、自动 Python 类型包或 `dcl-idl convert-ros` 自研 parser |

### A.7 可执行测试规格与验收记录模板

测试 case ID 由附录 A 的 LIFE/TOP/SVC/EXEC/WIRE 与 GEN-01..14 唯一命名；不复制行为合同，执行计划如下。

附录 A 的每个 case ID 必须落成独立可执行 fixture（唯一 case 名、固定输入/环境/seed/clock/barrier、预期 oracle、失败判据、日志路径、负责 IM task）；本表 group 行只概括测试层次，不替代逐 ID 定义。每个 case 执行前记录本节模板字段；实现完成后的证据必须引用实际 case ID 和原始日志，不得用 group 行或仅 exit code 代替。每个 case 的独立规格必须写明：输入/预置状态、注入点/负向输入、seed/可控 clock/barrier、预期成功 oracle、预期失败/错误码、证据路径与负责 IM task；缺失任一项的 case 视为规格未完成，不得进入实现验收。

| Case group | Fixture / 环境 | Oracle 与失败判据 | 负责任务 |
| --- | --- | --- | --- |
| LIFE-01..04 | deterministic Fast DDS boundary fault shim + stock actual DDS；每个创建/删除步骤、2 Context/共享 Topic、barrier close | acquired/deleted entity ledger、refcounts/retcode/state、reverse order；Fast DDS failures 不得假装成功；normal zero live children | IM-02、IM-05-05 |
| TOP-01..08 | actual generated LowState/LowCmd 与 small typed fixture；四语言组合；invalid sample, QoS/type/name/durability mismatch, slow handler | field equality + sequence + callback count、expected match/incompatible status、publish outcome、无 stale callback；TOP-08 额外验证 TransientLocal history/resource | IM-04、IM-07-05 |
| SVC-01..13 | actual request/response DDS + controlled clock/barriers + 2x100 distinct payload；Fast DDS/Python/Humble peers | full identity GUID/seq/generation、send count/terminal exactly once/pending zero、capacity/no fake response、error code；不只 timeout/exit | IM-06、IM-07-06 |
| EXEC-01..07 | actual Guard/WaitSet + deterministic mutation barriers；hot reader >16 & Server；stop/signal/idle | bounded progression、callback count/ordering、no lost wake/no starvation、state/owner/stale generation、sanitizer | IM-05-01..05 |
| GEN-01..14 | fixed Gen jar + real corpus + unsupported/scope/bound/cross-package fixture + ROS 2 msg/srv fixtures，clean build & install | byte equality where intended, manifest+output completeness, Fast DDS CDR field oracle/invalid set leaves old, import owner & linkage, ROS type-name/CDR pair oracle | IM-03、IM-07-03/04、IM-08-04 |
| WIRE-01 / G-WIRE | dedicated isolated Docker and independently two physical hosts; domain75 or controlled temporary domain, actual Humble rmw_fastrtps_cpp | actual payload, matched/mismatch expected, no unauthorized robot topics, packet transport/profile logs, time sync for one-way latency | IM-08-03、IM-09-01/02 |
| G-BUILD/G-REL | new clean Ubuntu22.04 amd64 environment sans ROS/Python dev for C++ consumer; default generator produces C+++Python; separate generator/Python install | exact SDK link/hash, package install/uninstall, public-header zero Fast DDS/FastCDR scan, licenses, smoke, no absolute workspace rpath, no duplicate dclcpp runtime | IM-01-02/03、IM-10-01/03 |

每次 run 记录 case_id、contract revision、source/artifact commit/SHA、SDK/profile/domain/peer、machine/toolchain/Python/IDL fingerprints、setup、actual command、start/end、expected/actual、payload oracle、exit code、原始 log 路径、PASS/FAIL/BLOCKED、defect ID。结果单独保存；失败原因、修正、重测三者都保留。Concurrency validation 用 barrier/clock，不用延时掩盖竞态；sanitizer 对自研代码 instrument，第三方 SDK 未 instrument 必须说明。对外部依赖未满足的 MUST 不打 PASS。资格用最小 sandbox，正式测试用 installed artifact。

## 附录 B：需求追踪矩阵与实施任务表

本附录是需求、设计、测试、风险与实施任务的追踪表；所有 ID 与正文 §1.4/§1.5、附录 A 一一对应。任务状态仍以 §8.4 与 DC-07 为准。

### B.1 需求追踪矩阵（26 条 MD-F/MD-Q）

| Requirement | Design Authority | Technical risk / test | Implementation task |
| --- | --- | --- | --- |
| MD-F01.1 | §2.4、§3.6、§3.7 | R-01/05; LIFE-01, WIRE-01 | IM-02-01..03 |
| MD-F01.2 | §2.4、§5.1–5.3 | R-05/09; LIFE-02..04 | IM-02-04..06, IM-05-05 |
| MD-F02.1 | §6.1–6.4 | 官方生成 PubSubType 直接消费 smoke | IM-03-01（简化任务） |
| MD-F02.2 | §6.1–6.4 | 跨包/同 basename 输出与直接编译 smoke | IM-03-01（简化任务） |
| MD-F02.3 | §6.4 | 官方 stock 类型序列化/值语义 smoke | IM-03-01（简化任务） |
| MD-F03.1 | §3.5–3.7、§4.1 | R-05/10; TOP-01/02/04/07 | IM-04-01/02/04, IM-07-05 |
| MD-F03.2 | §4.1、§4.5–4.6、§5.1–5.3 | R-05/09; TOP-02/03/04/05/06 | IM-04-03/04, IM-05-03/04, IM-07-05 |
| MD-F04.1 | §4.2 | R-06/10; SVC-02/12 | IM-06-01/05, IM-07-06 |
| MD-F04.2 | §4.3–4.4 | R-06/07; SVC-01..08/10 | IM-06-02/03/05, IM-07-06 |
| MD-F04.3 | §4.2、§4.4、§5.3 | R-06/08; SVC-09/11/13 | IM-06-04/05, IM-07-06 |
| MD-F05.1 | §4.5–4.6 | R-09; EXEC-01..07 | IM-05-01..05 |
| MD-F05.2 | §4.5、§5.1–5.3、§5.4–5.5 | R-05/07/08/09; EXEC-03/04/06, LIFE-01..04, G-LIFE | IM-02-03/06, IM-05-04/05, IM-06-03, IM-07-02 |
| MD-F06.1 | §2.7、§3.5–3.7 | R-01/05/10; WIRE-01, TOP-01, G-WIRE | IM-02-01/02, IM-04-01, IM-09-02 |
| MD-F06.2 | §3.6–§3.7 | R-01/11/12; TOP-07/TOP-08, G-TOPIC | IM-02-01, IM-04-01/04, IM-09-04 |
| MD-F07.1 | §2.7、§3.5–3.7、§4.2–4.4 | R-10; SVC-12/G-WIRE | IM-06-05, IM-07-05/06, IM-08-03, IM-09-01/02 |
| MD-F07.2 | §1.2–§1.6、§3.4–§3.5、§6、§7.2 | 官方工具 + convert_ros.py smoke；GEN-14 | IM-03-01, IM-08-03, IM-09-01 |
| MD-F08.1 | §2.3、§7.1、§7.2 | clean C++ consumer；deferred Python/生成器 | IM-01-01/02, IM-10-01 |
| MD-F08.2 | §5.5、§6、§7.1 | 官方工具转换/直接使用文档与示例 | IM-08-01..04（文档/示例裁剪） |
| MD-Q01 | §2.3 | R-01/12; G-BUILD/REL | IM-01-01/02, IM-10-01/02 |
| MD-Q02 | §2.4、§5.1–5.3、§5.4–5.5 | R-05/07/08/09; G-LIFE | IM-02-03/06, IM-05-05, IM-07-01/02, IM-09-03 |
| MD-Q03 | §3.5–3.7、§4.2–4.4、§4.5–4.6、§5.3 | R-06/07/11; TOP-05, SVC-06, G-PERF | IM-04-01, IM-05-03, IM-06-02/03, IM-09-04 |
| MD-Q04 | §3.1、§7.1、§7.3、§7.4 | R-12; G-API/G-REL | IM-01-03/04, IM-03-08/09, IM-08-04, IM-10-02 |
| MD-Q05 | §3.5–3.7、§4.5–4.6、§8.2 | R-11; G-PERF | IM-09-04 |
| MD-Q06 | §1.7、§7.2 | R-01; G-BUILD/G-REL | IM-01-01/02, IM-10-01 |
| MD-Q07 | §5.1–5.3、§5.4–5.5 | R-05/08/12; G-LIFE/G-API | IM-02-01/06, IM-07-02, IM-08-04 |
| MD-Q08 | §8.1–8.2、§8.4–8.5、附录 A.7 | R-01..13；§8.5 独立审查 | IM-01-04, IM-09-05, IM-10-02/03 |

覆盖范围：从原父级 MD-F 展开到 18 个细项与 8 项 MD-Q，共 26 条独立需求。矩阵是设计追踪，尚不是实现或测试 PASS。任何新增缺陷都关联具体任务/合同/测试，不另建一套状态集。R3 文档静态检查（实现前必须复核）：52 条任务、52 个唯一 ID、全部内部 prerequisite 指向存在任务（DC-07 为外部启动门）；DAG 无循环；§1.4/§1.5 的 26 条需求 ID 均有对应行；PC-01..PC-09 为 DC-07 前置收口任务，不计入 52 个 IM 任务；矩阵中的 R-01..13、TOP/SVC/EXEC/GEN/LIFE/WIRE case 与 Gate 均有定义（LIFE-01..04、WIRE-01 在附录 A.1，SVC-13 在附录 A.3，GEN-01..14 在附录 A.5）；所有章节引用均命中本文件现有标题。该检查不验证任务运行期验收，不能替代独立 reviewer。

### B.2 实施任务表（52 个 IM task）

任务状态为 PLANNED/NOT AUTHORIZED，须 DC-07 PASS 后按下表前置关系实施。**Pre-DC-07 收口任务（PC-01..PC-09，不计入 52 个 IM task）** 详见 §8.4；其证据是 DC-07 准入条件，不能用文档编辑代替。

| PC | 责任角色 / 退出证据摘要 | 状态 |
| --- | --- | --- |
| PC-01 | 设计/资格：当前声明/`.pyi` 重验、EV-21 历史注记、EV-27/R-12 修正、公共头扫描基线；C.6 | PASS |
| PC-02 | 实现/设计：clean public class↔stock Gen 适配器 PoC、`MessageType`/`TypeTraits`/bridge ABI 冻结输入；C.6 | PASS（PoC） |
| PC-03 | 生成器/资格：ROS 2 msg/srv→IDL 映射、type-name/CDR/service pairing 探针；C.6 | PASS（预检原型） |
| PC-04 | 用户/资格：授权双机隔离 UDP、domain75、C++/Python/Humble 全 Topic/Service 矩阵 | PASS（限定物理环境/原型对象；C.7；R-10 限定 PASS） |
| PC-05 | 项目/工程：R-01..R-13 收口台账、依赖/许可证/安装方式、Q-08 预算、52 IM owner/估算/排期 | PASS（D-19..D-22 历史快照；D-24 修改版本策略；C.8） |
| PC-06 | 生成器/桥接/转换器：AST/owner/depfile/原子发布、corpus CDR、clean bridge ABI、跨包安装、convert-ros/GEN-11..14/G-IDL-07 预检；C.9 | PASS（设计级/资格原型；D-23 实现门禁） |
| PC-07 | 运行时/生命周期/Server/Executor/Python：真实 Fast DDS 探针、终态/stop/reset、GIL/GC、WaitSet/lifecycle/sanitizer；C.10 | PASS（设计级/限定探针；D-23 实现门禁） |
| PC-08 | SDK/ABI/性能证据：历史 pinned SDK clean ldd/ABI/retcode/licenses、fresh rebuild 差异、LowState benchmark 原型校准；C.11 | PASS（历史 pinned 环境设计级/原型校准；D-23/D-24 实现门禁，目标 Humble 库/环境 Gen 重验待 IM） |
| PC-09 | DC-07 预检证据清单与缺口报告：`dc07-evidence-checklist.md`/`dc07-gap-report.md`/`evidence_manifest.json`；C.12 | PASS（预检证据包完成；独立审查仍 NOT STARTED） |

| 任务 | Owner | 估算 pd | 工作内容 / 范围 | 前置 | 设计与需求 / case | 退出证据 (必须可复核) |
| --- | --- | --- | --- | --- | --- | --- |
| IM-01-01 | QE | 2 | 目标 ROS 2 Humble 自带 DDS 系统库（不固定版本）解析、实际包版本/库路径/ABI/SHA256 与 Fast DDS-Gen 版本/指纹记录 manifest 及 CMake configure-time 兼容性校验（D-24） | DC-07 | §1.5 MD-Q06；§1.7；D-24；R-01 | missing/incompatible SDK or Gen fail closed; clean config + target-environment dependency fingerprint (package versions/lib hashes/Gen version) |
| IM-01-02 | QE | 5 | 构建 `dclcpp::dclcpp` target / public header/export 安装骨架（D-26：Python/dcl-idl 生成器安装骨架 deferred） | IM-01-01 | §2.3、§7.1、§7.4；MD-F08.1 | C++17 standalone header、public header zero Fast DDS/FastCDR scan、export/visibility macro、no Python/ROS link、clean CMake consumer |
| IM-01-03 | QE | 3 | 构建/测试 preset + 编译告警、sanitizer、CI 分层与依赖许可证；公共头零 SDK 扫描与双语言产物检查入口 | IM-01-02 | MD-Q04/MD-Q08 | Debug/Release、ASan/UBSan/TSan build smoke、public-header scan、license manifest |
| IM-01-04 | QE | 4 | `tests/support/fake_fastdds` 与 deterministic clock/barrier/fault-injection fixture harness；统一测试缝与证据日志入口 | IM-01-02 | §7.1、§7.5、§8.1；MD-Q08 | controllable monotonic clock、barrier/fault-injection adapter、clean build、fixture smoke；不进入公共头/生产故障注入 |
| IM-02-01 | RE | 4 | ErrorCode/Error、Context::Options/QoS 默认字段解析与校验/映射（0 默认、Fast DDS 映射） | IM-01-02 | §3.1、§3.5–3.7、§5.1–5.3、§7.5；MD-F01.1/MD-F06.2 | invalid options/zero-default limits, optional domain/empty callback, finite duration, Fast DDS error oracle |
| IM-02-02 | RE | 4 | Context 内部控制块 participant/pub/sub 创建事务、domain/profile 优先级、process-global XML 路径一次加载与白名单 | IM-02-01,IM-01-04 | §3.7、§7.5；LIFE-01 | each create fault rollback, invalid/optional domain, second differing XML/content rejected, effective Fast DDS profile/domain |
| IM-02-03 | RE | 4 | 单 Context control mutex、maintenance 与 Fast DDS operation count；独占静止拓扑、cleanup retry | IM-02-01 | §5.1–5.3；MD-Q02 | deterministic admission/drain/close, running Busy before mutation, no per-endpoint gate |
| IM-02-04 | RE | 4 | Context-local TypeEntry/TopicEntry/TopicLease、owner-input fingerprint 与 QoS 冲突 | IM-02-02,IM-02-03 | §2.4、§3.7；LIFE-02 | same name refcount, incompatible owner/type/QoS rejected, Fast DDS deletion order |
| IM-02-05 | RE | 4 | RAII owning endpoint handles + weak Node/Context indices；typed factory common transaction | IM-02-03,IM-02-04 | MD-F01.2；LIFE-03 | multi node/context, drop handle auto-close, create-close barrier, no half handle |
| IM-02-06 | RE | 3 | Context/Node idle shutdown、reverse rollback、失败树保留与 final-owner fallback | IM-02-05 | §5.1–5.3；LIFE-04 | delete failure retry, unrelated Context alive, zero retained on normal close, callback WouldDeadlock |
| IM-03-01 | DOC | 3 | D-26 V1 简化类型接入：新增 `docs/ros2-msg-srv.md` 与 `tools/ros2/convert_ros.py` 极简封装（外部 `rosidl translate`/`rosidl_adapter` + `fastddsgen -typeros2`）；公共 API 改为直接接受生成的 `*PubSubType`，运行时从实际 `TopicDataType` 获取 name/自动本地 fingerprint | IM-01-02 | §6、§1.4 MD-F07.2、D-26；MD-F02.1/MD-F07.2/MD-F08.2 | 官方工具转换 smoke、生成 `*PubSubType` 直接用于 DCL 编译/运行、无胶水/TypeTraits、文档步骤可复现 |
| IM-03-02 | RE | 3 | 公共 API/测试适配：移除 `TypeTraits`/`message.hpp`、`type_identifier` 参数，更新 `tests/support/test_message` 为 PubSubType 风格与 runtime tests | IM-03-01 | §3.2、§6.4、D-26 | 构建、`ctest`、public-header zero SDK scan、直接使用生成类型测试通过 |
| IM-03-03 | DOC | 2 | deferred/out of V1：完整 `dcl-idl`/`dclcpp_generate_types`、clean value class/adapter emitter、Python 类型生成、GEN-01..13/G-IDL-01..07 | — | D-26 | 记录范围决策，不作为 V1 交付门禁；若后续恢复须重新设计评审 |

| IM-04-01 | RE | 3 | Name mapping、QoS explicit endpoint config、direct match diagnostics | IM-02-05,IM-03-07 | §3.5–3.7；TOP-01/07/08 | DDS name negative, QoS mismatch Fast DDS status, direct matched/incompatible query, TransientLocal/depth-limit validation |
| IM-04-02 | RE | 3 | Typed Publisher & write/validation/operation lock | IM-04-01 | §4.1；TOP-04 | payload, write fail, concurrent close, no hidden retry |
| IM-04-03 | RE | 4 | Typed Subscriber state、Waitable/execute/take invalid/sample copy | IM-04-01 | §4.1；TOP-03/05 | Fast DDS take oracle, invalid sample skip, bounded lifetime |
| IM-04-04 | RE | 3 | Fast DDS Topic integration & QoS/domain fixture | IM-04-02,IM-04-03 | §4.1、§3.6；TOP-01/02/07/08 | typed DDS peer DDS reliable/BE/history/TransientLocal/mismatch, domain isolation |
| IM-05-01 | RE | 3 | Context 唯一 Executor 共享调度控制块、wrapper view、single spin owner、静态拓扑 snapshot | IM-04-03 | §4.5–4.6；EXEC-03/04 | dual spin Busy, add/remove same Context only, old view closed, running topology Busy/WouldDeadlock |
| IM-05-02 | RE | 3 | 每次 spin 局部 WaitSet、persistent guard、短 control mutex 下 reset/trigger | IM-05-01,IM-01-04 | §4.6；EXEC-01/03 | barrier pretrigger/reset, local detach before releasing owner, no mutation queue/epoch |
| IM-05-03 | RE | 4 | RR scan/batch、spin_once 有效推进/idle timeout/sticky stop 返回路径、`is_stopped()` 查询、deadline sweep | IM-05-02 | §4.6；EXEC-02/05/06 | ready>16, invalid flood, response-only progress observable via RequestState/`is_stopped()`, hot reader+Server fairness |
| IM-05-04 | RE | 4 | Sticky stop/reset、idle/running sweep、close/drain、无跨 Context 拓扑 | IM-05-03,IM-02-06 | EXEC-04/06；MD-Q02 | stop signal nonblocking wrt callback, reset idle+drained, no prior-admission crossing; no automatic join |
| IM-05-05 | RE | 4 | Lifecycle concurrency fault suite/sanitizer regression | IM-05-04,IM-04-04,IM-01-04 | §4.5–4.6、§5.1–5.3；EXEC-07/LIFE-01..04 | 1000 races + ASan/UBSan/TSan evidence, upper bounds |
| IM-06-01 | RE | 3 | Server/Client pair creation/ServiceTraits wire name and sample identity | IM-04-01,IM-03-07,IM-05-03 | §4.2；SVC-12 | pair rollback, Fast DDS write/read identity and fresh WriteParams |
| IM-06-02 | RE | 4 | Client bounded pending、预分配 state/map node、Fast DDS write/commit、actual identity | IM-06-01 | §4.3；SVC-01/02/05/06 | 2×100 actual, fast reply barrier, no write on full/preallocation failure, no pending leak |
| IM-06-03 | RE | 5 | deadline-first terminal arbitration、cancel、CV wait/result、stop/close/reset | IM-06-02,IM-05-04,IM-01-04 | §4.3、§7.5；SVC-03/04/07/08/10 | fake clock+Fast DDS barriers, all terminals/CV, pending=0, admission handoff, no deadlock |
| IM-06-04 | RE | 3 | Server handler and response send/error/invalid output; advisory wait | IM-06-01,IM-05-04 | §4.2–4.4；SVC-09/11/13 | handler throw, no fake response, match advisory, first valid response |
| IM-06-05 | RE | 4 | C++ Server/Client full integration + Fast DDS Humble two roles | IM-06-03,IM-06-04 | §4.2–4.4；SVC-01..13 | all oracle/negative actual pairs; repeat Q-04 relevant |
| IM-07-01 | GE | 5 | Common `dclpy` module / `dclpy._dclpy`、C++ options/error/Context/Node/Executor wrappers（含 QoS 限制字段默认 0 与 `is_stopped()`） | IM-01-02,IM-05-04,IM-06-03 | §3.3、§5.4–5.5；MD-F08.1/MD-Q02 | same DCL/linkage, mapped errors/options/QoS defaults/is_stopped, context manager |
| IM-07-02 | GE | 5 | Python GC-visible Context Slot、DCL binding weak SlotHandle、GIL acquire/release、signal/explicit shutdown | IM-07-01,IM-06-04,IM-01-04 | §5.4；Q-05 | cyclic capture GC, callback/close/stop/join, actual typed DDS lifetime, subprocess exit, no reaper |
| IM-07-03 | GE | 5 | **deferred/out of V1（D-26）**：AST Python class/enum/container setters/stubs emitter | — | D-26 | 后续若恢复须重新评审；当前不作为 V1 门禁 |
| IM-07-04 | GE | 5 | **deferred/out of V1（D-26）**：generated Python shared target/class 与 typed factory | — | D-26 | 后续若恢复须重新评审 |
| IM-07-05 | GE | 3 | Python typed Topic callback/send integration | IM-07-04,IM-04-04 | §4.1、§5.4；TOP-02/04/06 | C++↔Python/Python↔Python, snapshot, GIL errors/close |
| IM-07-06 | GE | 3 | Python typed Server/ResponseFuture integration | IM-07-04,IM-06-05 | §4.2–4.4、§5.4；SVC-02/03/09/12 | all language pairs, multi-client, deadlines, handler errors |
| IM-07-07 | GE | 3 | Python runtime regression and installed package consumption | IM-07-05,IM-07-06 | §6.7、§7.2；GEN-08/10；Q-05 | clean scoped import, subprocess teardown + no duplicate SDK/dclcpp |
| IM-08-01 | DOC | 2 | C++ install/generate/DDS Topic/Server examples | IM-03-07,IM-06-05 | MD-F08.2 | copy commands clean no-ROS C++ consumer builds/runs |
| IM-08-02 | DOC | 2 | **deferred/out of V1（D-26）**：Python generated package 示例 | — | D-26 | 后续路径 |
| IM-08-03 | DOC | 3 | Humble wire-only interoperability examples and network/profile guide；含官方 `rosidl_adapter` + `fastddsgen -typeros2` / `convert_ros.py` msg/srv 路径 | IM-06-05,IM-03-01 | MD-F07.1/MD-F07.2 | explicit compatible IDL（手写或官方转换）、generated PubSubType 直接使用、no graph assumption、explicit topic names |
| IM-08-04 | DOC | 3 | 与 §3–§6 对齐的 API reference, user/error/ownership/dependency guide；`docs/ros2-msg-srv.md` quickstart/示例 | IM-08-01,IM-08-03 | §3.4、§6；MD-Q04/MD-Q07/MD-F07.2 | quickstart/examples compiled and run, signature/default/error/is_stopped/QoS limit parity review, official conversion command docs |
| IM-09-01 | QE | 3 | Full installed Topic/Server-Client pair matrix incl Humble and official-tool-generated ROS 2 msg/srv stock C++ fixtures（Python 自动类型生成 deferred） | IM-08-04 | §8.1、§6；G-TOPIC/G-SVC/G-WIRE | C++/ROS actual payload + identity; positive/negative incl TOP-08 and generated type-name/service pair |
| IM-09-02 | QE | 3 | Physical UDP two-host isolated qualification/domain/QoS | IM-09-01 | MD-F07.1/MD-F07.2；Q-07/R-10/R-13 | two authorized hosts actual transport/log; converter IDL & Python Topic↔Humble; no robot commands |
| IM-09-03 | QE | 4 | Fault injection/lifetime/GIL/sanitizer independent regression | IM-07-07,IM-05-05,IM-01-04 | §5.1–5.3、§7.5；G-LIFE | targeted race, cleanup, request terminal, ASan/UBSan/TSan |
| IM-09-04 | QE | 5 | Stock vs installed DCL C++/Python 666Hz baseline/load/stress | IM-09-01,IM-09-03 | §8.2；G-PERF；Q-08 budgets | warmup, 30min x3, dual flow+Server+pressure, CPU/RSS/latency/stop |
| IM-09-05 | QE | 3 | Requirements coverage & defect close independent test report | IM-09-02,IM-09-04 | MD-Q08 | all required cases PASS or unresolved release block, raw evidence |
| IM-10-01 | QE | 5 | Release candidate `dclcpp` packaging/clean install（不含 `dcl-idl`/Python 自动生成包；外部官方生成工具不打包） | IM-09-05 | §7.2、§7.4、D-26；G-BUILD/G-REL | fresh install/uninstall, ABI/version/SBOM, symbol/dependency/license/hash, public-header zero Fast DDS/FastCDR scan |
| IM-10-02 | REV | 3 | Independent code/design review plus release qualification | IM-10-01 | MD-Q04/MD-Q08 | all P0/P1 closed, regression actual artifact, no legacy/shims |
| IM-10-03 | QE | 2 | Release manifest/user guide/version, reproducible build archival | IM-10-02 | §7.4、§8.1；G-REL | exact artifacts/versions/checksum, reproducible build archive, scope/known limits, approved signoff |

### B.3 工作包交付与里程碑

| 工作包 | 主要交付 | Exit |
| --- | --- | --- |
| PC-01..PC-09 | Pre-DC-07 资格收口（证据重验、类型桥接、转换映射、物理网络、依赖/预算/排期、生成器/桥接/转换器、运行时、SDK/ABI/性能、DC-07 预检清单/缺口报告） | 全部 PC 证据记录见 C.6–C.12；设计阶段无 P0/P1 blocker；D-23 实现门禁映射明确；正式 DC-07 PASS 须独立 reviewer 另行审查，不得伪造 PASS |
| IM-01 | reproducible CMake、目标环境依赖记录与兼容性校验（D-24）、CI/安装架构、测试缝 | SDK compile/export/link + quality CI + deterministic seam |
| IM-02 | ownership/error/qos/Fast DDS entity state | fault injection、reverse rollback、multi-context |
| IM-03 | standalone generation tool + real corpus types + convert-ros | GEN-01..14、G-IDL-01..07，C++ clean consumer，converter/Humble fixture |
| IM-04 | typed Fast DDS Topic | TOP Fast DDS actual payload/QoS |
| IM-05 | caller-driven Executor + lifecycle | EXEC/LIFE deterministic and sanitizer；`is_stopped()` |
| IM-06 | Fast DDS Client/Server | SVC-01..13 Fast DDS actual; no pending leak |
| IM-07 | thin Python runtime and generated adapters | all Python Topic/Server-Client and GIL lifecycle |
| IM-08 | installation/docs/examples | independent user execution (no ROS required) + converter guide |
| IM-09 | installed system qualification | all required correctness, physical UDP and agreed performance threshold |
| IM-10 | release candidate and independent review | release scope/manifest/artifact, no P0/P1, explicit approval |

**1 FTE 估算与排期摘要（D-22/PC-05，详见 C.8）**：52 个 IM task 的实现工作量 188 pd（QE/RE/GE/DOC 角色帽由 1 名全职工程师承担）+ 独立审查 3 pd（REV，不计 1 FTE）= 基础 191 pd ≈ 38.2 周；计 20% 管理储备 39 pd，计划约 230 pd ≈ 46.0 周（T0 = DC-07 PASS 且获准启动 IM-01，不含外部等待/请假/储备外返工）。依赖最长关键路径 112 pd；1 FTE 串行执行时全任务为资源关键路径。工作包基础估算：IM-01 14、IM-02 23、IM-03 37、IM-04 13、IM-05 18、IM-06 19、IM-07 29、IM-08 10、IM-09 18、IM-10 10 pd。完整 owner/估算/起止工作日/周见 C.8 的 `schedule.md`/`schedule.json`，B.2 每行已列 Owner 与估算 pd；估算为工程计划输入，不是交付承诺。

垂直切片里程碑：C++ 最小 Topic（IM-01/02/03/04）→ C++ Server/Client（IM-05/06）→ Python（IM-07）→ convert-ros/Humble（IM-03-08/09、IM-08-03、IM-09-01/02）→ 性能/发布（IM-09/10）；切片内仍需满足依赖/Gate，不能跳过 PC 或资格证据。

依赖图允许 IM-02/03 等并行，但 D-22 的 1 FTE 排期按任务依赖合法的串行顺序执行；如增加人员须重算资源排期且不得改变依赖/Gate。各任务依赖表唯一。禁止使用未冻结 SDK/接口或把生产代码写入 qualification sandbox。每任务 commit 前执行局部 test/lint，集成前 target matrix；提交独立、可 review、有具体 testcase 初始失败/通过证据。每任务登记变更文件、源码 commit、命令/退出码、log path、SDK/生成/ABI 指纹、正负/边界/故障覆盖、偏差和未闭合缺陷。无法验收则标 BLOCKED/FAIL，不向后继任务宣称完成。正式 repo/branch 与版本命名在 DC-07 批准前由用户确认。

## 附录 C：历史资格证据与 R1 审查记录

> **性质说明**：以下均为历史/受控原型证据记录，保留原始路径、hash、环境与限制说明；它们不是当前设计规范，不改变 §8.4 风险台账（R-01..13）或 DC-07 状态，也不把任何历史结果转换为当前 PASS。历史证据文件名/路径中出现的 `native` 仅指当年 Fast DDS-only baseline 的文件标识，不是当前 API 或设计术语。R3 修订后的当前声明/转换工具/桥接方案由 PC-01..PC-09 重验/收口（C.6–C.12）；EV-21/EV-27 原文仅代表当时实验。

### C.1 已有真实验证证据（受控原型）

证据主机 linux，根目录 /home/siyuey/workspace/dcl-mini-qualification/20261226/。此前已重新读取 `TARGET_269.md`、实际 `results.txt`、源码 commit/工作树状态，并补充 source-built parser 一致性验证。

> **D-24 历史说明**：C.1–C.5 中出现的 Fast DDS 2.6.9 / Fast CDR 1.0.28 / foonathan_memory 0.7.1 / Fast DDS-Gen 2.1.3 版本、commit、SHA256 与测试结果均为当时历史/受控原型证据，保留原文用于溯源；D-24 后不再是当前版本约束或目标 ROS 2 Humble 自带库/环境 Gen 的资格证明，目标环境重验归实现阶段门禁。

| 环境 | 明确版本与限定 |
| --- | --- |
| E-269-SDK | /opt/sw/3rdparty/fastdds 以 /sdk:ro 使用；Fast DDS 2.6.9，Fast CDR 1.0.28，Gen 2.1.3，Ubuntu 22.04 amd64 / Python 3.10 / pybind11 2.9.1；现场包来源未独立认证 |
| E-269-STOCK | 官方 v2.6.9 commit 61f8b6406626a9b91ccbd98c1286d96f4fedab92，source build 未修改，SECURITY=OFF、pinned Asio submodule；Fast CDR 1.0.29（Humble 环境） |
| E-GEN213 | 官方 Gen v2.1.3 commit 3681a3b47db44f53dd25fc47d39675b6469f9e7a；现场 jar 与 source-built jar 哈希不同，实际 AST Emitter output 对 Probe.idl 字节一致 |
| ROS peer | Humble rmw_fastrtps_cpp 使用其自己的 SDK；测试均为受控容器内，非 ARM64/跨物理机/生产程序资格 |

JAR SHA256（本轮读验，构建候选，非最终发布 pin）：

- source-built 719163414c53ef84377979e96ad9b99ca05500587745d85055439da01808dc56
- 现场 a9d7185d9db1a174a0b0ddf08e456cbf071217f19a3ac916a7dfa01f2148342e

| 最小测试 | 现场 2.6.9 | stock 2.6.9 |
| --- | --- | --- |
| guard wake | PASS | PASS |
| Fast DDS topic | PASS | PASS |
| Fast DDS service | PASS | PASS |
| mini-to-ros-topic | PASS | PASS |
| ros-to-mini-topic | PASS | PASS |
| mini-to-ros-service | PASS | PASS |
| ros-to-mini-service | PASS | PASS |
| cpp-to-python | PASS | PASS |
| python-to-cpp | PASS | PASS |
| python-to-python | PASS | PASS |

现场原先 10 项 Python 使用 Gen3 sidecar；之后 Gen 2.1.3-only 对 Python→Python 单独通过；stock 10 项的 Python 使用 Gen 2.1.3-only。不要合并为两个环境均完成所有单 jar 跨语言产品测试。既有 2.6.12/2.14.7 与跨容器结果仅历史研究；Jazzy 不作门槛。Fast DDS/Python probe ldd 指向相应 SDK，未显示 rcl/rmw 依赖；不可泛化到尚未构建的正式产物。

| 证据 ID | 相对路径 |
| --- | --- |
| EV-01 | `TARGET_269.md`、`QUALIFICATION_REPORT.md`（后者历史范围） |
| EV-02 | evidence-269/results.txt、native-deps.txt、python-deps.txt |
| EV-03 | evidence-stock269/results.txt、native-deps.txt、python-deps.txt、logs/stock269-build.log、logs/stock269-qualification.log |
| EV-04 | candidate/Probe.idl、candidate/Wire.idl、candidate/probe.cpp、candidate/python/ |
| EV-05 | `candidate/gen213-binding/BindingEmitter.java`（50 物理行）、evidence-269/gen213-binding/binding.cpp、logs/gen213-exchange-269.log |
| EV-06 | evidence-269/gen213-upstream-parser/binding.cpp、logs/gen213-upstream-parser.log：本轮源构建 JAR vs 现场 JAR output cmp PASS |
| EV-07 | `logs/cross*.log` / `evidence-cross*`: 旧双 SDK 研究，保留包括 Docker bridge 发现超时，不计入新目标 Gate |

### C.1.1 从设计章节移出的原型证据注记

**EV-19/WIRE 相关原型注记（来自原创建/回滚章节）**

EV-19 Fast DDS fixture 已覆盖 participant/pub/sub/register/topic 阶段注入、writer 后失败、drop handle、多 domain、live Topic 删除拒绝、30 次逆序清理；实际同名并发、同名不同 fingerprint、失败 delete 的生产 recovery 仍是定向资格。

**EV-20 服务竞争原型注记**

EV-20 deterministic Ledger 以 ASan/UBSan 真正执行 500 response/cancel/stop 竞争与 100 stop/write barrier，以及 capacity/alloc/Fast DDS false/deadline/GUID 子项，未发现自研 fixture sanitizer 错误，全部 pending=0。它是最小仲裁模型而非完整 Fast DDS Client，不证明 CV、SDK 实际 failure 注入、reset handoff 正确、异常构造和多 reader 负载。EV-16/既有两 Client ×100/ROS peer 证据仍有效；R-06/07 需按各未覆盖退出项补齐，不能合并为生产 PASS。

**EV-19/EV-20 调度与 WaitSet 注记**

EV-19 proved actual Fast DDS WaitSet 16 + other + 24 drain, 1000 pre-wait triggers, second local WaitSet attach and empty poll; still not fully integrated executor, not complete reset/commit barrier, Service fairness or sanitizer-backed lifecycle. EV-20 proved ledger stop/write competition only. R-09 remains PARTIAL.

**EV-20 Python Slot/GIL 注记**

EV-20 slot fixture 在 Python3.10/pybind11 2.9.1 验证 100 个 self-capture cycles GC 回收、DCL binding weak adapter 不延长 callback、真实 blocking callback + 另一线程 stop / running close Busy / join 后不回调、异常路径、实际 SIGINT 与显式 closing。另在无 /opt/ros runtime 复现（EV-23）。它没有生产 `dclcpp` 实现 context/typed DDS callback 的整体整合、worker interpreter finalization/故障 cleanup、完整 Python exception translator；测试中的普通 ValueError 保留到 Python caller 仅证明DCL binding GIL/exception 边界可行，正式 spin 应捕获并继续。R-08 保留未闭合项。

### C.2 定向实验清单（Q-01..Q-09）

| ID | 具体实验/证据 | 通过条件 |
| --- | --- | --- |
| Q-01 | 在目标 ROS 2 Humble 环境记录实际 Fast DDS/Fast CDR/foonathan 系统库版本/路径/ABI/hash 与所用环境 Gen 版本/指纹，并验证编译/消费/最小测试（历史 E-269-STOCK 证据见 C.1；D-24 不固定版本） | SDK/headers/libs 兼容且记录完整，无补丁，最小测试全通过；形成目标环境依赖 fingerprint（非固定版本 pin） |
| Q-02 | 收集真实业务 LowState/LowCmd/Service IDL，生成 C++ 与自动绑定；非法字段、include、namespace、enum、数组/sequence bounds | G-IDL-01..04 全覆盖；逐字段 roundtrip、一致 oracle，unsupported fail closed；真实 corpus 不可获得则 BLOCKED |
| Q-03 | 最小父 owner sandbox：创建/rollback、drop wrapper、多个 Context、idle close、Fast DDS failure retention 与 retry | reverse rollback；无 parent-before-child、正常无残留；running topology Busy/callback WouldDeadlock；同名冲突与失败路径 oracle |
| Q-04 | 双 Client 各100、fast reply、预分配/commit、actual DDS write failure、capacity、deadline、cancel/stop/close/reset、reply alias | 单一终态、exact payload/identity、pending=0、CV waiter 退出；无 admission 穿越 reset；未接受的请求不返回 Request |
| Q-05 | Python C++/Python/Humble Server/Client、纯 Python GC-visible Slot + weak Fast DDS capture、GIL release/acquire、error/signal/explicit shutdown | 真实 typed dclcpp-like 链接路径；循环引用释放，callback/close/stop 竞争与独立子进程退出，无死锁/UAF/ref leak |
| Q-06 | 静止拓扑单 Context scheduler：本次 spin 局部 WaitSet、pretrigger/reset、ready batch>16、hot reader+Server、dual spin、running topology Busy、idle close/stop/reset、spin_once | 不丢 wake、RR 与 deadline；spin_once 在 callback/请求终态推进、idle timeout、sticky stop 三路径的返回时机精确，并以 callback/RequestState/`is_stopped()`/clock 观测（`void` 无结果结构体）；1000 次 lifecycle + sanitizer（区分 SDK instrumentation），无 mutation queue/epoch |
| Q-07 | 目标 SDK ↔ Humble 双方向 Topic/Service：两语言、相同/不兼容 QoS、DDS name、wrong type、跨物理机 UDP/domain=75；覆盖手写与 `convert-ros` 生成 IDL | 实际交换所有预期值；错误名/type/qos 无伪匹配；domain 隔离；无 Graph 依赖；转换 IDL 的 type-name/CDR/service pair 一致；容器内不能替代物理机。缺 peer/网络则 BLOCKED |
| Q-08 | UC-09 可复现 benchmark：底层 Fast DDS baseline vs DCL prototype，1.5ms Topic，Fast DDS + Python profile | 建立 p99 延迟、吞吐、丢/重、CPU/RSS、pending 与 stop bounds，确定正式 release budget；无隐式无限队列、挂死或增长 |
| Q-09 | 完整 API 声明/retcode/defaults/ownership、独立 SDK CMake consumer、Gen 原子发布与跨包安装，以及 Gate 失败注入 | GEN-01..14 / MD-I01..07 对应条件闭合；审查当前 R3 不变量/声明/接口、当前 §3.2/§3.3 重验与 PC-01..PC-09，不以编译或原型代替整体资格 |

Q-04/Q-06 实验规模是候选可复现最小资格，不是产品 `Client<RequestType, ResponseType>::Options::pending` 解析后的默认 `max=64` 或无限并发承诺。所有实验应保留命令、日志、源/SDK hash、环境、case 数据文件、实际退出码、预期与结果。真实失败要定位；禁止为 PASS 下调合同或改上游 SDK。正式实现的回归仍需重做。

### C.3 R1 DC-05 原始执行记录

本轮只执行用户优先要求的技术验证，不增加生产代码，不改变 Fast DDS 2.6.9、IDL-first、Topic/Service、Humble wire-only 边界。证据根目录：linux 主机 `/home/siyuey/workspace/dcl-mini-qualification/20261226/dc05`。所有通信在 Docker --network none 隔离容器、测试名称与数据内进行，未发布真实机器人控制指令。

| 实验 | 新证据及已通过子项 | 未闭合事项／状态 |
| --- | --- | --- |
| Q-01 / UC-01 | 官方源码构建 stock 2.6.9 + Fast CDR 1.0.28，Gen 2.1.3 source-built，pybind11 2.9.1，Python 3.10.12，GCC 11.4.0；记录 SDK/Gen commit、submodule、jar/so SHA256、镜像 ID、ldd 与 756 行 dpkg manifest（EV-08）。无上游补丁；探针 Fast DDS 依赖未链接 rcl/rmw | PARTIAL：正式 deployment lock、独立 clean install/consumer、全量目标 API 回归及 build dependency 独立于 ROS 容器待闭合；不将本次镜像当正式发行制品 |
| Q-02 / UC-02/04 | 真实 agile_wheeled 37 IDL（13 Topic 文件、24 Service 文件，61 struct），全部生成 Fast DDS PubSubType 与 61 唯一 Python class，成功编译。LowState/LowCmd/GetPowerState/GetJointMechanicalLimit CDR 往返、错误数组长度/octet 溢出/unsigned 负值拒绝且原值不变（EV-09） | PARTIAL：逐字段/61 类型全覆盖、enum/typedef/bounded sequence/key/annotation、include 与跨 package canonical ownership、确定性/clean install 尚待证据 |
| Q-03 / UC-03 | 100 次 Fast DDS participant/subscriber/topic/reader 创建、WaitSet detach、逆序释放成功（EV-10） | PARTIAL：多 Context、同名不同型、构造失败注入与并发关闭/ownership rollback 尚未验证 |
| Q-04 / UC-06 | 两 Client 分别发送 100 个相互重叠序列号请求，Python server 200 个唯一 callback；两端均正确收到 100 个响应，过滤外部身份响应，无错误关联。实际 DDS 两请求：1 deadline timeout、1 正确完成、2 late、1 duplicate、pending=0（EV-10/11） | PARTIAL：EV-16 实际 fast reply before identity commit 已通过单次 barrier；发送失败、容量、cancel/close、各终态原子性与故障注入待验证；不把原型 map 当正式 `dclcpp` 实现 |
| Q-05 / UC-05 | typed C++→Python、Python→C++、Python→Python、Python→Humble、Humble→Python 路径 payload 正确，双进程返回码均 0；阻塞时 Python heartbeat 72；callback ValueError 传回 Python、无伪造响应、客户端探针报告 missing reply、对象普通销毁，exit=0（EV-10/12） | PARTIAL：不等同正式 API deadline/error 合同；callback close、signal、interpreter teardown/引用管理、同 DCL 执行语义待验证 |
| Q-06 / UC-07 | 1000 次 GuardCondition wake/reset 握手通过（EV-10） | PARTIAL：不是完整 Executor 压力或 lifecycle 竞态。fairness、连续 reader+Server、reset race、detach during callback、dual spin、stop/deadline、ASan/TSan 尚未闭合 |
| Q-07 / UC-08 | 增加 Python↔Humble 双向 typed Server/Client 成功（EV-12），原有 Fast DDS 容器证据保留 | PARTIAL：两语言全 Topic/Service 互操作矩阵、错误 QoS/type/name、实际物理双机网络与 domain=75 隔离未闭合；未做真实机器人操作 |
| Q-08 / UC-09 | 实际 LowState IDL、1.5 ms 周期，C++ Fast DDS 与 Python 各 60s 40000 sent/received，gap/duplicate/reorder/tail=0（EV-13）；30min ×3 Fast DDS + ×3 Python 全部结束，每轮 1200000/1200000，六轮 exit=0、累计 720 万样本，无 gap/duplicate/reorder/tail（EV-13/18） | PARTIAL：同进程、同 participant、DataSharing off、容器隔离；未验证物理网络、正式 Executor、独立 baseline、warm-up、Service/多订阅压力、pending/stop；不将短时数据作为产品 SLA |
| Q-09 / UC-10 | DR-01～12 正确性与复杂度审查，见 附录 C.4；部分源证据修订，关键架构取舍仍待确认和资格 | NOT STARTED（最终合同审查）：DC-05 关键风险未闭合；DC-07 不启动、不冻结、不批准生产开发 |

**真实语料与失败证据。** 语料只读取得自远程 CNBESLPD230091 的 humanoid-driver/humanoid_driver/idl/agile_wheeled，Git commit 3d13ab67aee70682392444cb3a5627aeb28b01aa（该 IDL 路径无未提交改动），archive SHA256 048f99efdb0120bed75e4c22b7058470d72e7730f5be3daebb7406b46a5fe37b。首次 Emitter 遍历 reopened module 造成约 112789 次 class 输出，原型以 AST 对象身份去重、全限定名唯一性保护后降至 61；实际生成绑定 287 行、约 53 KB，并分 TU 编译（5 class/TU）。初次 umbrella header 自引用编译失败亦保留，修正后通过。该原型尚未证明正式跨包 canonical ownership；不能复制 flat binding 原型当生产设计。

Server/Client duplicate 探针首次失败：4 个 arrivals 中 foreign=2、late=1、duplicate=0；诊断后仅修改测试夹具为每次 write 构造独立 WriteParams 并重新设置 related_sample_identity，重测 foreign=0、late=2、duplicate=1、completed=1、timeout=1、pending=0。不得复用被 write 修改的 WriteParams 来假设相关身份不变。首次 Python↔ROS 两组失败源于测试环境 PYTHONPATH 覆盖 rclpy；修正环境后双向 exit 0。两类失败都保留，未下调验收合同。

| 60s 基线（实测，非 G-PERF 阈值） | Fast DDS run | Python run |
| --- | --- | --- |
| sent / received | 40000 / 40000 | 40000 / 40000 |
| p50 / p95 / p99 | 40 / 160 / 190 μs | 60 / 200 / 240 μs |
| max | 569 μs | 1502 μs |
| process CPU seconds / 约单核占用 | 2.041 s / 3.40% | 3.564 s / 5.94% |
| VmRSS start → end | 25860 → 26124 KiB | 25960 → 26300 KiB |

p50/p95/p99 为 10μs histogram 桶上界，CPU 为进程 CPU time / elapsed，非机器整体负载。仅报告实测 VmRSS，不用口径不一致的 ru_maxrss 作内存结论。长时单流试验进程 PID 1605534，2026-12-26 01:11:08 +08:00 启动，3 轮各 Fast DDS/Python 1200000 样本（合计约 3h）；`run-long.sh`，`logs/long-bench.log`，`results/{native,python}-30min-{1,2,3}.json`。第一轮起始期间同时执行短 Service 探针，因此需注明非独占测量；2026-12-26 04:11:10 +08:00 六轮全部 END rc=0，每轮 1,200,000/1,200,000、gap/duplicate/reorder/tail=0，合计 7,200,000。六轮详见 EV-18 / 附录 C.4。VmRSS 持续缓慢增长，不能将其认定为稳定或泄漏；需要长期 RSS 归因与独占 warm-up/pressure 控制。首轮与第二轮 Python 期间存在并行短探针，非独占基线，不宣称完成 §8.2。

| 证据 ID | dc05 内相对路径 |
| --- | --- |
| EV-08 | results/dependency-lock.txt、results/dependency-dpkg.tsv、logs/stock-pinned-build.log、stock/install/ |
| EV-09 | corpus/agile_wheeled.tar.gz、corpus/sha256.txt、corpus/inputs.txt、corpus/gen/robot_binding.cpp、`source/BindingEmitter.java`、logs/corpus-gen.log、logs/corpus-emitter-dedup.log、logs/corpus-build-umbrella-fail.log、logs/corpus-build.log、logs/corpus-roundtrip.log |
| EV-10 | source/service.cpp、`source/test_service.py`、`source/test_callback_error.py`、logs/service-life.log、logs/callback-error.log |
| EV-11 | source/deadline.cpp、source/deadline-reused-params.cpp、logs/deadline-first-fail.log、logs/deadline-diagnostic.log、logs/deadline-fresh-params.log |
| EV-12 | results/service-pairs.txt、results/service-pairs-retry.txt、`results/*-server*.log`、logs/service-ros-retry.log、source/wire_types.cpp、`source/py_peer.py`、`source/ros_peer.py` |
| EV-14 | results/native-30min-1.json、logs/long-bench.log（首轮 rc=0）；r1-qualification/generator-r1.log、corpus-A.cpp、corpus-B.cpp、Scope.idl/Scope.cpp、Enum.idl、Bound.idl/Bound.cpp |
| EV-13 | corpus/bench.cpp、`corpus/bench.py`、results/native-60s.json、results/python-60s.json、logs/bench.log、`run-long.sh`、logs/long-bench.log |

**依赖候选锁定（尚非最终 deployment pin）：** Fast DDS v2.6.9 `61f8b6406626a9b91ccbd98c1286d96f4fedab92`；Fast CDR v1.0.28 `7ebc45e03e1dd010681f5594135edbdcf3556c50`；Gen v2.1.3 `3681a3b47db44f53dd25fc47d39675b6469f9e7a`，官方 jar SHA256 `719163414c53ef84377979e96ad9b99ca05500587745d85055439da01808dc56`；Asio submodule `b84e6c16b2ea907dbad94206b7510d85aafc0b42`；Fast CDR so SHA256 `d203700e61a81ba236a9da53c9bf3821aab9e747c9e4945445585a6fcdfe7925`，Fast DDS so SHA256 `84179ab567e5040e791549acb2fd28ce6fdba66f602612dcf511685d8add955f`；Ubuntu22.04 amd64、SECURITY=OFF；镜像 ID `sha256:b95183286c85b885d2073700c121e810758c88c6b5c9c54e03c93d1f5232131d`。完整 package manifest 与链接证据见 EV-08。Humble peer 自有 SDK，不作为 DCL runtime 依赖；旧 E-269-STOCK 的 Fast CDR 1.0.29 不与本轮混用。

**R1 定向生成器探针（EV-14）**：同一真实 corpus 预处理输入，两次独立 Emitter process 产生相同字节，SHA256 8350a09727e3df0b4fb8ad338e7a5989f2820ddebae8abbeed1fac0c046208f7，cmp rc=0；范围限 emitter（不是不同绝对路径全 Fast DDS manifest 复现）。Scope.idl 中 a::Shared 与 b::Shared 均映射到 flat Python 名 Shared（生成 rc=0，但设计合同不满足；未执行 import）；Enum.idl 明确 unsupported declaration a::State（rc=1，fail closed 但 V1 enum 需求未满足）；Bound.idl 生成 rc=0，setter 直接调用 x.items(v)，无显式 bound check（静态观察，尚未证明 Fast DDS 行为或实际 overbound 拒绝）。这些结果已用于 §6 canonical submodule/owner、bounds validation、完整 emitter 流程；未修改原型以伪造 PASS。

**准入结论：** R1 修订是对原设计候选的完整工程深化，不是对 DC-05 未通过风险的豁免。DC-05 PARTIAL；DC-07 正式审查 NOT STARTED，不能冻结、不批准生产开发。

### C.4 R1 历史审查记录（DR-01..DR-12）

以下仅保存 R1 问题、建议与原始证据，不作为生产实现规范；R3 当前合同以本文件正文 §1–§6 及 §8.4 为准。

> 范围：在现有 DC-01～07 内复审合并前的 R1 分册设计，而非增加产品需求、另建架构或提前实施生产代码。审查结论：REJECTED FOR FREEZE（非正式 DC-07 独立审查）。方向正确、已有真实互操作证据，但详细运行机制尚未达到可直接开发的确定性。DR 行代表审查覆盖及发现，不能替代 §8.4 的 R 风险关闭。P1 是设计基线阻塞，P2 是需修订或明确限制项；不是生产缺陷严重度。明确源证据的修订已回到本文件 §1–§6；下述所有权、拓扑限制、GIL/stop 方案属于推荐候选，尚未被用户批准，不改变 R1 产品行为。

**C.4.1 审查矩阵：实际发现与整改决定**

| DR / DC | 审查发现（定位） | 方向、证据及处置 | Gate |
| --- | --- | --- | --- |
| DR-01 / DC-01 | §1 MD-F01.1/F05.2/Q03：配置隔离、同步关闭及资源承诺模糊。DDS limits 只约束 count，不能保证 unbounded 字段的 byte/RSS 上限；Server/Topic 完整性不依赖运行中修改拓扑 | 保留自定义 IDL、Topic/Service、两语言及 Humble wire-only。§1 MD-Q03/Q07 已纠正。运行中拓扑是否必须支持需用户确认；禁止扩大到 ROS 运行时 / Graph / 安全 / 调度框架 | P1：R-05/09/11/12 |
| DR-02 / DC-02 | §2.2、§2.4、§3.5–3.7、§4.1、§5.1–5.3：把 SDK bool 写入误当 ReturnCode，假设 Fast DDS 注册可证明 schema、XML 配置隔离不成立。重复同名 Topic 不是可直接创建 | EV-15 与官方 2.6.9 源码证实；Fast DDS entity、条件、CDR、QoS、identity、Gen 直接复用；仅保留 participant-local Topic index + typed identity 检查。§1–§3 已修正事实。配置候选见下；不写上游补丁、不复制 SDK | P1：R-01/05/12 |
| DR-03 / DC-02/03 | §2.4、§5.1–5.3、§5.5：weak parent index + child strong parent + Executor strong lease 下，最后公共 handle 与最后内部 owner 不同；callback 中 drop/析构、未 spin 的 WaitSet detach、失败 quarantine 的实际责任路径未闭合。单纯 state 枚举不能证明安全 | 推荐明确 parent-owned 生命周期与 quiescent topology，见 附录 C.4.2；原 R1 允许动态同步操作，未获授权不替换。先用最小 sandbox 证明回滚、drop、close、跨 Context、失败保活，再收敛为一个所有权图和清理算法 | P1：R-05/07/08/09 |
| DR-04 / DC-03 | §3.2、§3.3、§5.3：声明不是实际完整 interface：Node/Endpoint/Request 缺受限构造及 copy/move 声明；Error 缺 owned data / 构造接口；Python QoS/options/异常/属性缺完整 stub。ServiceOptions 给 server 暴露无效 client 参数 | 先定 ownership，再输出真正可独立编译的 header/stub、禁止非法默认构造、明确 copy/move、Error 注入、值/引用返回和错误。推荐 Client::Options=QoS+max_pending+timeout，Service 只 QoS；无多余 option wrapper；核对所有方法负向/线程行为。声明标记候选已修正，不以伪代码冒充 API 完成 | P1：R-12，GEN-06、IM-02/08 |
| DR-05 / DC-03 | §3.5–3.7、§4.1：同名 Topic share/删除、Fast DDS error、QoS/status getter、profile 生效和 sample 所有权需真实映射；每 endpoint 独立 writer/reader QoS，不应因 Topic 共享额外强绑 endpoint QoS | EV-15：同名 Topic null、live Topic delete precondition、逆序删除成功。保留一个 Context-local Topic entry 和 type fingerprint；普通 write(false) 只报告 FastDdsFailure，无具体 fastdds_code，本文件已修订；不做额外队列、重发及自定义 serializer。剩余 actual QoS/get-status reset semantics、foreign/invalid sample 与 rollback | P1：R-05/10/12；TOP/LIFE/WIRE |
| DR-06 / DC-03/05 | §4.2–4.4：pending lock 跨 Fast DDS write 可保证快速响应不丢，但 deadline eligibility ≠ API 返回时限；容量、stop/close admission recheck 与失败后的 terminal precedence 未全定。已被 SDK 接受的请求不能判定远端未执行 | EV-16 实际 DDS barrier 支持最小 per-Client pending lock；保留 fresh WriteParams、完整 GUID/sequence、有限 pending、steady deadline、单一 terminal 仲裁；不加 tombstone、timer thread、自动 retry、RPC 私有 wire header。§4.3 修复 deadline/Reserved 取消边界，进一步验证竞争/错误与 head-of-line cost | P1：R-06/07/11；SVC-01..12 |
| DR-07 / DC-03/05 | §4.5–4.6：dynamic desired mutation/epoch + control owner handoff + idle stop 临时 owner + generation 多状态，明显超出基础 single-thread 调度；spin_once(0) 的初次 poll 与 response-only 状态有缺口 | EV-15 Fast DDS wait(0) 确实可轮询真实 data/guard；§4.6 已修正。保留 Fast DDS WaitSet/StatusCondition/GuardCondition、轮转有限 batch、单 spin owner、sticky stop。推荐优先静止拓扑削减动态控制机制；比较是否允许 running 外部 close，不擅自改变 R1。EXEC-01..07 和 stop race 仍需闭合 | P1：R-07/09 |
| DR-08 / DC-03/04 | §5.4–5.5 的 deferred Python ref release 集合无明确 owner、GIL 获取时刻和 shutdown drain 责任。bounded by live holder 无法仅靠文字证明；Fast DDS thread 与解释器 finalization 可能不安全。§6.5 的跨 DSO holder 是真实 ABI 风险 | EV-17 支持单 owner type + common shared holder 跨模块；不重复注册、不 module_local；只绑定 `dclcpp` 实现，不引入 Python 通信运行时。推荐 Python 显式 callback owner/执行域，DCL binding adapter 不持有无限/延迟 PyObject 回收队列；close/stop/join/GIL/自引用需真实子进程测试，再选择。不能凭 Py_IsInitialized 安全回收 | P1：R-04/08 |
| DR-09 / DC-04 | §6.3、§6.5、§6.6、§6.7：现有 Emitter flat namespace collision、enum unsupported、bounded setter 未验证；复杂 canonical semantic schema 和全局 ELF ODR 检测非 SDK 能力；多目录原子提交未证实 | EV-09/14 证明 Gen/Parser AST 对真实 37 IDL/61 struct 有基础，但存在 FAIL；EV-17 证实跨模块共享 class/holder 子项。保留 Gen 2.1.3 官方 AST、显式 owner、scoped dedup、static traits/typed factory、有限 validation；先严格依赖/源码指纹，schema canonical 只做到 local compatibility 必需，禁止全局 registry。§6 已纠正 link-capability/输出事务承诺；完整 enum/bounds/ownership/preprocess 未闭合 | P1：R-02/03/04 |
| DR-10 / DC-06 | 附录 B、§8.1–8.2、附录 A.7：25 个需求编号与 49 实施任务已提供追踪，但 IM-02/04/05/06/07 等仍依赖未决机制；测试组名不等于 executable fixture；ROM 2350–4300 行不是质量基线 | 保留追踪 ID，不重建流水线；确认候选后删去不必要 mutation/deferred-reaper 等任务并刷新依赖、API 声明/构建签名、测试 fixture/oracle/命令。以生产功能、负向测试、安装、质量和维护成本为准，不裁剪安全检查凑行数 | P1：R-12；DC-06 CANDIDATE |
| DR-11 / DC-05 | 目前大量技术 PASS 为受控原型。此前长时测试状态过时；依赖环境带 ROS build image，实际物理网络、sanitizer/生命周期、真实语料字段覆盖、负向验证未完成 | 本轮 EV-15/16/17 三个定向探针 exit=0，EV-18 六轮完成，数据见下。收敛问题而非再建 prototype 大系统。RSS 增长待归因，不声称泄漏或稳定；保持 R-01..12 状态与数量，未证明项不得变 PASS | P1：DC-05 PARTIAL |
| DR-12 / DC-07 | §3–§5 仍是相互依赖的候选算法；没有独立 reviewer sign-off，不能把本轮作者/修改者审查等同最终独立审查 | 本轮完成静态交叉审查及有限复核，否决冻结；先确认关键产品行为取舍，再按既有 R 项验证、只回写对应正文、重新审查需求/API/测试依赖。DC-07 仍 NOT STARTED，IM-01 不准入 | P1：冻结门不通过 |

**C.4.2 R1 当时的推荐候选（历史，非 R2 规范）**

原则：复杂度来自对能力的承诺，不来自文档篇幅。基本 Topic/Service/IDL/wire 绝不降级；删除的是无法证明有产品价值的额外运行控制机制。每项比较以同一 R 风险及正式测试作为决策依据。

| 机制 | R1 成本 / 必要性 | 推荐最小候选 | 明确产品影响 / 验证 |
| --- | --- | --- | --- |
| 生命周期 | 子→父强引用、weak 索引、最后 owner、Executor lease 和 cleanup owner 多义；必须保证 Fast DDS 清理顺序 | Context state owns Nodes → Nodes own Endpoints，Python/C++ 外部 handles 指向 state，Fast DDS ownership 由父负责；child 对 parent weak/可验证引用。Executor attach 保活 Context/所需状态，in-flight operation lease 保活正在访问的 entity；显式 close 为唯一确定性退役入口；父 shutdown 反向清除 Fast DDS，残留 handle inert | drop subscription handle 不自动停止通信，与 R1 RAII 语义不同；用户须确认。测试 drop、explicit close、parent destruction、callback 捕获、failure retry；失败资源不得从唯一 owner 消失，不能用无主 quarantine 解决 |
| 拓扑/控制面 | running arbitrary create/remove/close 需要 desired/acked、generation、detach race、临时 owner，测试交错扩大 | 推荐 setup→attach→spin→request_stop→join/idle→close/remove→reset/start；V1 拓扑变更仅在静止、已无 owner 和 admitted 操作时完成（running 返回 Busy、callback 自等待 WouldDeadlock，且不改变状态）；允许多个 Context/Node；若用户确有同一 Executor 跨 Context/live mutation 需求，再保留最小必要同步协议 | 仍支持 publish/send/cancel/stop 外部并发、spin_once manual pump、多 Client。用户需确认 running 同步 close/增删是否必要及“一 Executor 绑定一个 Context”是否可接受；后者也是建议而非既定限制。不破坏独立 Context 运行。若选择保留 R1 live mutation，必须通过 R-05/07/09 完整交错验证 |
| Stop | running/idle stop handoff 复杂；不能用 try_lock 后无人负责 | running owner 负责 guard wake→安全点→sweep；idle stop 在控制锁下注明唯一 cleanup 责任，释放 control 后 sweep；reset/spin 等清理完成。静止拓扑减少 mutation ack/epoch，不自动消除 idle 与 spin exit 竞争 | barrier 覆盖 stop vs spin exit/发送 write/重复 stop/reset，pending 单终态、guard fail 有界 fallback；不得声称非阻塞或 hard deadline |
| Python callback | deferred reaper/解释器退出自动回收难维护 | 优先 Python owner 明确持 callable，C++ binding adapter 只持弱/opaque dispatch token；获取 callable 强引用、调用、释放均在合法 GIL 域；stop/join/close 由 Python owner 显式完成。DCL 不启动 Python 工作线程，不把 Fast DDS 释放队列当通用设施 | 必须明确 GC/self-capture、最后 owner、非 Python thread、signals、finalization 与异常传播；若不能证明安全，明示必须显式关闭/不支持任意 mixed-language drive，而不是继续承诺自动收尾。R-08 子进程 oracle |
| Profile | process-global XML manager 与每 Context 独立加载冲突 | 推荐单次显式 process startup Fast DDS XML load + Context participant profile name/domain；用官方 API，不自研 XML 解析/冲突 registry/热加载 | 验证不同 Context/domain 与选定 profile、无隐式默认覆盖；最终决定保留 xml_path 或移至独立初始化，不擅自更新 public API |
| Type identity/generator | 全语义 canonical schema/跨 ELF 全局查重、事务目录有过度承诺风险 | 唯一静态 owner target + IDL scope + source/dependency/option fingerprint；只做受支持类型的明确 validator；IDL semantic parse 与 Fast DDS generation 委托 Gen；如确有不同源文件同 schema 复用需求才引入完整 canonical descriptor | 不把 hash 作为远端 wire compatibility/security 证明；同名不同 local owner 在可见 manifest/participant 查错；跨 DSO common 注册由官方 pybind 复用，继续验证独立 consumer；失败输出不可被构建消费 |
| QoS/options/errors | 复用 Fast DDS QoS，但不必要 API 抽象、同 Server/Client options 有无效参数 | 独立 Client::Options；Server 接收 QoS；保留小型 C++ Error 与直接匹配查询方法，Fast DDS bool/null 不编造数值；明确 getter 读取语义、服务 QoS 固定底线 | 与既有 ROS2 风格一致，不复制 DDS 全 QoS 和日志系统；编译/负向测试确认后统一 C++/Python signatures |

目标运行路径（仅候选，用于比较复杂度）：创建时 validate→Fast DDS register/acquire→Fast DDS create→登记 parent；publish validate→live gate→Fast DDS write；reader WaitSet→take→callback；Client send/correlation→bounded pending→单一 terminal；stop/join→close Fast DDS child→Topic→parent。只有需要真实异构 dispatch 的边界做类型擦除，绝不建立新 middleware 框架。

锁与生存期验收：确定唯一 Fast DDS entity 删除责任；每个 socket/reader condition 可访问窗口明确；任何用户代码、GIL acquisition、Python decref、join 不得发生在 DCL registry/control/pending lock 内；Fast DDS delete failure 要保留明确 owner 与可诊断重试状态；正常路径不保留 quarantine、无未定 owner。要求针对每一竞态列出 admitted/linearization/terminal/cleanup owner、实际错误与无副作用边界；只有这些合同能确定时才更新 API 与实现工作包。

**C.4.3 新增事实证据（非生产代码）**

| ID | 实际执行 / 结果 | 范围与限制 |
| --- | --- | --- |
| EV-15 | dr-review/native_contract.cpp 与 native_contract.log，exit=0。register original=0/same=0/new object same generated type=0；duplicate Topic null；有 reader/writer 的 Topic 删除 PRECONDITION_NOT_MET；WaitSet 空零 poll TIMEOUT，预触发 guard/实际 data poll 成功，payload=99；detach 后逆序删除 | stock Fast DDS 2.6.9 / Fast CDR 1.0.28，Docker --network none；注册不同同生成类成功不证明 schema 等价。未证明多线程生命周期、不同 schema 错误或完整 Executor |
| EV-16 | dr-review/fast_reply.cpp 与 fast_reply.log，exit=0；实际 request 发出、server 回复、Client reader 已 take reply 的信号先于发送者提交 actual sequence，接收线程在同一 mutex 后关联成功，payload=579、pending=0 | 单 barrier 对照真实 SDK，验证锁策略可行；未证明 timeout/cancel/stop、failed write/Fast DDS accept、capacity、实时延迟或 HOL |
| EV-17 | `dr-review/binding/{box.hpp,box.cpp,common.cpp,factory.cpp,duplicate.cpp,check.py,run.sh,run.log}`，exit=0；独立 DSO 共用 libdrbox 和 libdc05gen，owner-first/factory-first 两进程正确 typed request/echo、shared_ptr Box 返回、重复 import、wrong type 拒绝，重复 py::class 注册 ImportError | pybind11 2.9.1/Python3.10，已有 Fast DDS Gen types，最小 manual binder；证明 typed holder 可行，未证明 generator 自动产物、自定义冲突错误、不同 schema DSO、Python GC/finalization/GIL |
| EV-18 | results/{native,python}-30min-{1,2,3}.json、logs/long-bench.log，六轮 rc=0，2026-12-26 04:11:10 +08:00 最终 END | 666.7 Hz actual LowState，同进程/participant、同一 SDK、DataSharing off、非全部独占; 不能替代独立 stock baseline、正式 Executor、物理网络、混合压力、RSS 稳态归因 |

源码证据（未修改官方源，Git 61f8b6406626a9b91ccbd98c1286d96f4fedab92）：Fast-DDS/include/fastdds/dds/publisher/DataWriter.hpp:140,150,165（bool write/handle RetCode）；src/cpp/fastdds/publisher/DataWriterImpl.cpp:523,535（内部返回折叠）；src/cpp/fastdds/domain/DomainParticipantImpl.cpp:470–495、1282–1338、1393–1423（Topic 删除/创建、TypeSupport 注册）；src/cpp/fastdds/domain/DomainParticipantFactory.cpp:259–279、361–418（process-global XML manager）；src/cpp/fastdds/core/condition/WaitSetImpl.cpp:54–184（attach/detach/wait、零 poll/并发 wait 限制）；DataReader.hpp:717（take_next_sample）。以该 commit 的源为准，不能引用较新版本 API 替代。EV-15 native_contract.cpp SHA256 083fb045e8d634a6101176e7f386087d20c179ff0fffa90bdef0a15e517111bd；EV-16 fast_reply.cpp SHA256 02d6f72e20f471add203fc0069ebe190721797cbc15c69289d953e48147b99b6；EV-17 `run.sh` SHA256 eb08ac228ba812f3271d810a117c7c198d6fc5a3256857b82e96c63b0be594be。根目录沿用 附录 C.3。

**C.4.4 666 Hz 长时负载实测（EV-18）**

| 30min 单流 | sent / received | p99 / max (μs) | CPU process s / 单核占用约 | VmRSS 起→止 (KiB) |
| --- | --- | --- | --- | --- |
| Fast DDS 1 | 1200000 / 1200000 | 190 / 1617 | 50.27 / 2.79% | 26064→26500 |
| Fast DDS 2 | 1200000 / 1200000 | 220 / 3192 | 60.80 / 3.38% | 26032→26348 |
| Fast DDS 3 | 1200000 / 1200000 | 220 / 1973 | 64.62 / 3.59% | 25908→26400 |
| Python 1 | 1200000 / 1200000 | 230 / 3206 | 109.44 / 6.08% | 25892→26468 |
| Python 2 | 1200000 / 1200000 | 240 / 1555 | 109.08 / 6.06% | 25940→26584 |
| Python 3 | 1200000 / 1200000 | 200 / 3209 | 86.84 / 4.82% | 25932→26508 |

各轮 gap/duplicates_or_reorder/tail_missing 都为 0；histogram p99 为 10μs 桶上界。Fast DDS RSS 增 316–492 KiB，Python 增 576–644 KiB；每约 90s 的 RSS samples 后段仍有缓慢增加，不能根据单次低增幅宣称无泄漏/达稳态。不得将峰值延迟、回调执行或 RSS 用于正式 SLA。Q-08/R-11 下一步为独占 warm-up + 相同 Fast DDS/Python payload 与进程拓扑对比，采样 smaps_rollup/allocator/SDK history 与结束后的释放；先区分 harness/SDK/allocator/绑定本身，再决定是否属于自研缺陷；官方 SDK 缺陷不自行修复。独立双 participant/process、双向流与 Service 并发/slow callback 验证仍必需。正式实现完成后重新测同一 oracle。

**C.4.5 R1 当时结论（历史；当前退出项见 §8.4）**

- 已执行 DR-01～12 的审查覆盖，正文事实修订已落于本文件 §1–§6；审查与风险证据落入 §8 与附录 C。未修改生产代码，未新增 Git 生产提交。
- DC-01 范围总体可维持，待明确 live topology/ownership/stop/profile 等行为；DC-02/03 需在上述候选确认后定向重构合同；DC-04 路线可行，生成 owner/enum/bounds/独立消费未闭合；DC-05 PARTIAL；DC-06 仍需刷新实施依赖与可执行 fixture；DC-07 NOT STARTED。暂不发布新的冻结版。
- 最小决策顺序：先确认 DR-03/07/08 的 owner、拓扑与 Python 执行域（不影响核心通信能力）；在 R-05/07/08/09 现有编号内做对照资格，取能满足产品真实需求且状态最少者；同时 R-01/02/03/04/06/10/11 按原风险台账关闭。随后在 §2–§5 写唯一可实现所有权图、公共 API 声明、线程/错误/清理合同，§6 明确生成支持范围与 owner，§8 与附录 A/B 更新对应 case/task；不平行保存相互冲突的正式机制。
- DC-07 的最低准入：R-01～12 各项有可复核退出证据或经用户正式接受的限界（不能豁免 MUST）；完整可编译公共声明和两语言 API 映射、真实 IDL 自动生成/安装、所有关键终态/生命周期 race oracle、性能与依赖合同明确；独立 reviewer 逐项复核，P1=0 后才可记录冻结。设计不通过时不启动生产开发。

### C.5 R2 关键运行合同收敛与定向资格

**本轮目标与决定。** 保留 §1 的核心 Topic 与 Server/Client、C++/Python、IDL、ROS 2 Humble wire-only 产品功能。§2–§5 采用 Context → Node → Endpoint 单一 Fast DDS owner、Context-local 唯一 scheduler（Executor 仅 view）、弱应用 wrapper、静止拓扑、每次 spin 局部 WaitSet、一个 Context control mutex + writer/pending locks；取消动态拓扑队列、generation/epoch、per-endpoint gate、全局 Python reaper。Service 预分配并 commit、deadline 优先、单终态，stop/cancel/close/reset 分别有合同。§6 采用官方 Gen 的精确预处理输入、官方 AST、包 owner 与 conservative 输入指纹、一份 Fast DDS 类型库/绑定、原子目录发布。产品范围没有新增；这些是 R2 候选合同，不是已通过全部资格的实现。

**复现目录**：远程 linux /home/siyuey/workspace/dcl-mini-qualification/20261226/dc05/contract-r2（以下简称 R2ROOT）。对应旁路工具/原始结果仍在 dc05；全部是资格 fixture，非生产仓库。隔离容器 network none（ROS wire peer 旧证据除外）；不改 Fast DDS 上游，不连接机器人实际控制 Topic。以下 PASS 表示所列具体实验通过，不代表对应 R 风险退出。

| 证据 | 实际执行与结果 | 原始文件 / 剩余边界 |
| --- | --- | --- |
| EV-19 · Fast DDS ownership/WaitSet | stock Fast DDS SDK participant、publisher、subscriber、type、topic、writer 阶段构造失败注入与逆序 rollback；live-topic deletion refusal；drop wrapper 后父仍保留实体，两个 Context/domain75/76、关闭其一不影响其二；30 次实际 create/delete。两个 reader backlog：16 后先处理另一 reader，剩余24；1000 pre-trigger zero poll、局部 WaitSet 重新 attach。exit=0 | native.cpp / `run-native.sh` / native.log；非完整 `dclcpp` 实现，未测试 Fast DDS delete 失败重试、并发入场/close、hot Service 与真实 sanitizer；R-05/09 PARTIAL |
| EV-20 · terminal / GIL / GC | C++ ASan+UBSan + leak check 隔离 ledger：allocation/false write（模型注入）、capacity、exact deadline、accepted crossing、foreign/late/dup；500 response/cancel/stop barrier、100 stop/write barrier，单终态、pending=0。真实 pybind weak Slot：100 cyclic captures 释放、callback 阻塞、running close Busy、request_stop→join→无 post-close callback、ValueError、SIGINT 后显式 close。exit=0 | terminal.cpp / slot.cpp / `slot_test.py` / `run-contract.sh` / contract.log；模型不是完整 Fast DDS Client；未实证 CV/reset actual write failure；Slot 不是完整 DDS integration，不证明 interpreter finalization live worker；R-06/07/08 PARTIAL |
| EV-21 · API | 完整 C++17 declaration + 真实 Gen State/AddTwoInts typed consumer，GCC11 -Wall -Wextra -Werror -pedantic -fsyntax-only 通过；验证 copy/move 与 Request/不可默认构造；Python3.10 .pyi ast.parse 通过 | mini_dcl_api.hpp / mini_dcl_api.pyi / api_consumer.cpp / api.log（历史证据文件名保留原命名，不代表当前代码命名）；声明不是定义/link/ABI；stub 解析不等于类型检查或实际 Python parity；从 §3.2 原文提取原样代码块（末尾 LF）核对 SHA256 与已测试文件一致：hpp 6ea9b8aaac2a6a6a40e64378e6d13cc57ef7607f95eff3ab662397e7b28007d5，pyi 9b4d2a447228eaa0e8029a7cbef8f5d7e8e0d4427d9c6a4a4cc8f5622d83863b。R-12 PARTIAL |
| EV-22 · Gen/AST | 官方 Gen 两独立目录生成相同，include 变化 AST/depfile 更新，malformed/missing 不破坏旧文件。真实 enum、同 leaf 的 alpha.Shared/beta.Shared、nested struct、二维 array、typedef bounded sequence。最初 getContentTypeCode() 剥掉 container 层导致超界成功（确实 FAIL）；改用官方 getTypedefContentTypeCode() 后过界/错误 enum/shape 拒绝且原值不变，重测 exit=0。-ppPath 捕获真实预处理文本及 marker，getScopeFile 正确映射 Dep.idl/Source.idl；isInScope 在独立 parser capture 中非归属依据 | `idl/Emitter.java` / `generate-host.sh` / generate-retest.log / bind-typedef-fail.log / bind-retest.log / captured/{gen-dep.log,gen-source.log,Dep.pp,Source.pp,parser.log,owner-source.log}；capability fixtures，不是完整驱动及所有不支持语法；R-02/03/04 PARTIAL |
| EV-23 · clean runtime | 无 /opt/ros 的独立 Jammy root runtime：Fast DDS 与 Python import/guard、Slot通过；明确 tinyxml2 9.0.0+dfsg-3 许可证。原 build CMake consumer 缺 foonathan vendor 真实失败（不是运行链接问题），显式 vendor 路径才通过，后以 EV-26 替代该依赖 | clean-runtime/{deps.log,run.log,licenses}；pkg/consumer-no-ros-prefix-fail.log 与 consumer-vendor.log；旧 SDK 不能据此宣称 build 无 ROS |
| EV-24 · corpus/owner | 真实 agile_wheeled 61 classes 默认构造/157 properties 默认 get/set；manifest 冲突拒绝、原子 symlink staging failure 旧版本保持；consumer A/B 双 import 顺序共享 owner class 与 Box。独立 CMake 消费先因 vendor 缺失失败，带 vendor 后 PASS，EV-26 真正独立 SDK 再构建 PASS | pkg/{check_`manifest.py`,corpus_`fields.py`,run.log,consumer-vendor.log,`run.sh`}；默认值不是全部非默认字段/CDR，Python fixture 不是正式生成跨包安装；R-03/04 PARTIAL |
| EV-25 · stock resource baseline | 真实 LowState，两个 Fast DDS-only 进程/不同 participant、同一 host，60s warm-up +60s measurement，总80,000样本，TX/RX exit=0，gap/dup=0，p99=320us/max=1898us（同机单调钟）。测量段平均 CPU sender 3.60% / receiver 3.75%（单核）；10k后稳态 RSS 17,000/16,736 KiB，malloc live 1,842,480/1,844,352 bytes；delete 后 RSS 15,624/15,416 KiB，malloc live 约 995/997 KB | stock_baseline.cpp / `run-stock.sh` / stock.log；诊断 malloc_trim 后 15,156/14,980 KiB，不引入生产 trim。以前 EV-18 harness Python samples list 每秒积累时间/RSS，即使 Fast DDS 测试也有 Python 监测器；该事实是可能 confounder，不足以归因全部 RSS 增长。R-11 仍须同一 R2 候选机制的正式长时混合压力 |
| EV-26 · standalone stock SDK | 官方 foonathan_memory v0.7-1/0.7.1 commit 19ab0759c7f053d88657c0eb86d879493f784d61 static PIC；Fast CDR 1.0.28、stock Fast DDS 2.6.9 commit 61f8b6406626a9b91ccbd98c1286d96f4fedab92。Docker 挂空 /opt/ros、清除 ROS/CMAKE env、network none，源码无 patch，构建安装 exit=0。consumer CMake 使用该独立 prefix，ldd 无 ROS/libpython/not found；guard、Python import、Fast DDS custom State Topic、C++↔Python/Python↔Python typed service、2×100、71 heartbeat、1000 guard、100 Fast DDS lifecycle、实际 deadline/late/dup（1 timeout/1 completed/2 late/1 dup/pending=0）、独立包 CMake build 都通过，wire-regression exit=0 | `standalone/{build.sh,build.log,wire-regression.log,install,consumer-build,consumer-pkg-build}`；只测试探针，不是正式发行 SDK、完整许可/ABI/profile/retcode matrix 尚欠；目标 stock SDK 独立构建仍采用 Jammy build container，ROS prefix 不可见，不声称所有 OS build packages 已最简 |
| EV-27 · new SDK wire/QoS/profile | 以 EV-26 同一 SDK build 隔离重测 Humble：Fast DDS Topic 双向、Fast DDS Server 两角色、Python Server/Client 两角色，6组 peer 全部 PASS（实际 String 与 AddTwoInts payload/identity 断言）；第一次 ROS setup 在 set -u 下触发环境脚本未定义变量、match timeout，保留 FAIL 并纠正 shell，重测 exit=0。另无 ROS prefix：真实 XML profile load、missing profile reject、participant name&domain 生效，R2 默认 writer/reader depth10、limits 128/1/128 有效，实际 typed payload；BE writer/RELIABLE reader 无匹配且 offered/requested incompatible total 均大于0、policy ID=RELIABILITY，exit=0 | standalone/{humble-regression-env-fail.log,humble-regression.log,qualify-profile.xml,qualify-qos.cpp,qos.log}；不是物理双机、Python Topic↔Humble、完整 profile conflict facade 或全 API 实现；R-01/10/12 仍未退出 |

EV-26 可复核产物 SHA256：`libfastrtps.so.2.6.9` = 935a878b94980514fc939e3ecf460207a84f42fc0e0b9e200b6b9515f5ddd186；`libfastcdr.so.1.0.28` = d203700e61a81ba236a9da53c9bf3821aab9e747c9e4945445585a6fcdfe7925；libfoonathan_memory-0.7.1.a = 0df2a59aeb7e4fd0bc13a2e5d09c3189cf63f68cc41a11ae29f5c9647b17d318。CMakeCache 明确 foonathan_memory_DIR 与 fastcdr_DIR 均位于 standalone/install；THIRDPARTY_Asio=FORCE、SECURITY=OFF，统计/工具关闭；OpenSSL 3.0.2/tinyxml2 系统动态依赖仍存在。独立 build 是后续基准候选，不自动替换此前 EV-08 等全部证据所用二进制；后续回归须注明确切 artifact hash。

> **D-24 依赖基线注记（2026-12-26）**：C.5 的 EV-19..EV-27 探针/库哈希均在历史独立 pinned SDK（Fast DDS 2.6.9 + Fast CDR 1.0.28 + foonathan_memory 0.7.1）与 Gen 2.1.3 上采集；D-24 后运行时 DDS 库改用目标 ROS 2 Humble 自带版本，Gen 版本不固定，上述结果仅作历史/环境限定证据，目标 Humble 环境重验归 D-23/D-24 实现阶段门禁，不改变本附录历史记录。

> **R3 证据注记（2026-12-26）**：EV-21 的声明文件/哈希只对应 R2 历史 API 版本；R3 §3.2/§3.3 已由 PC-01 重新提取、编译并通过 `.pyi`/公共头扫描（当前 SHA256 与日志见 C.6），不能把历史 EV-21 的旧哈希当作当前声明证据。EV-27 验证的是 Fast DDS 默认 resource limits/profile/QoS 与 Humble wire，不是公共 QoS 限制字段 API 或 `convert-ros` 工具；PC-02/PC-03 的单类型桥接 PoC 与转换映射预检见 C.6，仍不代表正式生成器/转换器或 DC-07 PASS。

**P1 退出判定**：Ownership/Lifecycle、Executor、Python Binding、Server Terminal、IDL Generator、Public API 均已得到明确唯一候选，具体探针取得进展；R-01～09、R-11～12 共11 PARTIAL，R-10 物理环节 BLOCKED。当前不存在已全闭合的 R 项。两台在线 host 处不同网络、未证实隔离 UDP 可达，不能以容器替代，亦未经授权修改路由/生产网。保持 §1–§6 合同与范围，不新增机制；剩余仅按 §8.4 的可证伪退出执行，不提前转入生产。

### C.6 R3 PC-01..PC-03 技术验证记录

> **D-24 历史边界**：C.6/C.7（PC-01..PC-04）的探针/生成/互通证据使用历史独立 pinned SDK（Fast DDS 2.6.9 + Fast CDR 1.0.28 + foonathan_memory 0.7.1）与 Gen 2.1.3（PC-04 peer 为当时宿主 Humble 2.6.10+1.0.24）；D-24 后仅作历史/环境限定证据，不证明目标 ROS 2 Humble 自带库或环境 Gen 版本，目标环境重验归实现阶段门禁。

**范围与性质**：本节记录 2026-12-26 对 PC-01（当前声明/证据复核）、PC-02（公共 clean value class↔私有 stock Gen 适配器 PoC）和 PC-03（ROS 2 `.msg`/`.srv`→OMG IDL 映射探针）的独立技术验证；证据根目录 `/home/siyuey/workspace/dcl-mini-qualification/20261226/pc01-pc03`。这些是资格预检/原型证据，不是生产 `dclcpp`/`dclpy` 或正式 `dcl-idl` 实现资格；本节记录时 PC-04/PC-05 尚未完成、DC-07 仍未启动（后续记录见 C.7–C.12）。

| PC | 实际执行与结果 | 原始证据与边界 |
| --- | --- | --- |
| PC-01 | 从当前 `docs/dcl.md` §3.2/§3.3 提取的 `api_current.hpp`（7341 bytes，SHA256 `fd3f52221f4654fd2161c9256bd44701e70dced1223daa25b21cd3f5e25d1e0c`）与 `api_current.pyi`（4991 bytes，SHA256 `1109c7894f5128690e2c2ebdd781e5a4a64b5097c2f60081706b611a4e505200`）：`g++ -std=c++17 -Wall -Wextra -Werror -pedantic -fsyntax-only` 对独立 header TU（`api_header_tu.cpp`）及含真实 Gen State/AddTwoInts 类型的 typed consumer（`api_consumer_current.cpp`）均 exit=0；Python 3.10 `ast.parse`/必需声明/QoS 限制字段默认 0 检查 PASS；当前公共头扫描未发现 Fast DDS/Fast CDR include/类型（仅允许公共诊断名 `FastDdsFailure`/`fastdds_code`）。历史 EV-21 原文/旧 SHA 保留不改写 | `pc01/{api_current.hpp,api_current.pyi,api_header_tu.cpp,api_consumer_current.cpp,api.log,api_header_compile.log,api_consumer_compile.log,pyi.log,header_scan.log,extracted.json}`；声明编译/解析不等于定义、链接、ABI 或 Python runtime parity |
| PC-02 | 以一个真实 IDL 结构（`State`，含嵌套、数组、有界 sequence）验证 D-17：公共 `include/pc02/PublicState.hpp` 仅依赖标准类型与 `dclcpp/api_public.hpp`；私有命名空间 `dcl_private_pc02` 由 Fast DDS-Gen 2.1.3 原样生成 class/PubSubType/序列化；私有 `PublicStateTopicDataType` 适配器完成 public↔private 值转换并调用 stock PubSubType，`setName("uc_probe::msg::State")` 保持 wire type name；`dclcpp::MessageTypeDescriptor` 定义与 `TypeTraits<State>::message_type()` 跨 DSO 返回；C++ app CDR roundtrip 44 bytes、Python pybind11 public class→bridge→private stock Gen CDR roundtrip 40 bytes 均 PASS；`ldd` 指向 standalone SDK，无 `/opt/ros`/libpython；公共头扫描零 SDK；`libpc02_business.so`/`libpc02_private.so` 跨 DSO 链接 | `pc02/{include/,private_idl/Pc02Private.idl,private_gen/,src/,run/{app.log,py.log,ldd_app.log,ldd_py.log,header_scan.log}}`；单类型手写适配器 PoC，不是完整 Emitter/所有类型/生产 ABI 冻结；正式实现与跨 DSO 符号导出仍需 IM-03-05 |
| PC-03 | 实现无 ROS runtime 依赖的 stdlib-only `convert_ros.py` 原型，转换真实 Humble `std_msgs/msg/String.msg`、`example_interfaces/srv/AddTwoInts.srv`、`sensor_msgs/msg/JointState.msg`、`geometry_msgs/msg/PoseStamped.msg`（递归包含 `std_msgs/Header`、`builtin_interfaces/Time`、`geometry_msgs/Pose/Point/Quaternion`）及自定义边界 fixture（bounded string、数组、sequence、常量、默认值忽略）；Fast DDS-Gen 2.1.3 编译生成，全部 10 个 DDS type name 与 manifest 一致；String/AddTwoInts 的 type name 与 CDR hex 与既有 pregen-Humble fixture 完全一致（String len20、Request len20、Response len12）；JointState（len88）与 PoseStamped（len84）生成/序列化/反序列化通过；负向 wstring/missing include/cycle/.action 均返回 ROS2-E02/E03 且旧输出树 SHA 不变；两次 clean-env 转换 byte 相同；脚本仅导入 stdlib，无 rosidl/rcl/rmw 导入 | `pc03/{convert_ros.py,generated-idl/,gen-cxx/,fixtures/,run/{convert.log,compare.log,type_name_check.log,no_ros_imports.log,determinism.log,negative.log,neg_*.log,dump_*.log,custom_convert.log}}`；这是映射/CDR/type-name 预检原型，不是正式 `dcl-idl convert-ros` 或 GEN-11..14/G-IDL-07 完成；未执行真实 Humble peer 端到端与 service identity 全矩阵，未证明`.action`/全部默认表达式；正式工具仍需 IM-03-08/09 与 R-13 收口 |

**结论（截至 PC-01..PC-03 记录时）**：PC-01..PC-03 的预检目标已达到并保留可复核日志；`R-13` 由 OPEN 调整为 PARTIAL（映射/类型名/CDR 预检通过，正式工具/资格未完成），`R-12` 当前声明/单类型桥接预检通过但仍保持 PARTIAL（正式生成器、完整 ABI/API 与其余资格未完成）。当时 PC-04/R-10 物理互操作 BLOCKED、PC-05 依赖/预算/排期 OPEN，因此当时不得宣称 R3 DC-07 PASS 或启动 IM-01；PC-04/PC-05 的后续结果见 C.7/C.8（仍不构成 DC-07 PASS）。

### C.7 R3 PC-04 物理双机互操作记录

**范围与性质**：本节记录 2026-12-26 对 PC-04（R-10 物理互操作）的独立技术验证；证据根目录 `/home/siyuey/workspace/dcl-mini-qualification/20261226/pc04`。测试使用授权直连的两台物理主机和隔离网段 `192.168.50.0/24` 的 domain75，仅使用受控名称/受控 payload；**不配置真实机器人环境、不连接机器人实际控制 Topic、不发布真实机器人控制指令**。被测对象为 Fast DDS/Gen 原型探针与 PC-03 转换 IDL，不是正式 `dclcpp`/`dclpy` 实现或发行资格。

| 项目 | 实际执行与结果 | 原始证据与边界 |
| --- | --- | --- |
| 物理网络/主机 | 本机 `linux`（`enp0s31f6`，`192.168.50.1/24`，路由 `192.168.50.0/24 proto kernel scope link src 192.168.50.1`，有 `/opt/ros/humble` 与 standalone SDK）；远端 SSH 别名 `linux` 实际 hostname `SiYueY`（`enxec1ac302fe6f`，`192.168.50.2/24`，路由 `192.168.50.0/24 proto kernel scope link src 192.168.50.2`，无 g++/cmake/ROS 2/docker）。远端经 SSH 部署 standalone SDK 库（Fast DDS 2.6.9/Fast CDR 1.0.28/foonathan/tinyxml2）与探针到 `~/pc04`；两端同属直连以太网网段、domain 75 | `run/network_info.log`、`run/route_info.log`、`run/pps_before.log`、`run/pps_after.log`、`run/pps_evidence.log`、`run/results.json`、`run/evidence_sha256.log`；未改动机器人/生产网络 |
| 正向互操作矩阵 | `run_pc04.py` 按实际物理对端启动，`run/matrix.log` 记录 **20/20 PASS**：C++↔C++ Topic/Service 双向（4）；ROS 2 Humble（本机）↔C++（远端）Topic/Service 双向（4）；ROS 2 Humble（本机）↔Python（远端）Topic/Service 双向（4，含 Python Topic↔Humble 两方向）；C++（本机）↔Python（远端）Topic/Service 双向（4）；Python（本机）↔Python（远端）Topic/Service 双向（4）。Topic 使用 `rt/ucmini_text`、type `std_msgs::msg::dds_::String_`、payload `"ucmini"`；Service 使用 `rq/ucmini_addRequest`/`rr/ucmini_addReply`、type `example_interfaces::srv::dds_::AddTwoInts_Request_`/`_Response_`、payload `20+22=42`；C++/Python 侧使用 PC-03 转换生成的 String/AddTwoInts C++ Gen 类型与 Python 绑定（`native_wire_pc03`、`pc04_wire*.so`、`py_topic.py`），Humble 侧使用其自身 rmw/fastrtps | `run/{matrix.log,results.json,topic_*.log,service_*.log}`；每项实际断言 exit code 与 payload/identity，不只看退出码；未覆盖 ROS↔ROS 跨主机（远端无 ROS，不作为 R-10 要求项） |
| 物理负向隔离 | `run/negative_matrix.py` 在远端启动 `pc04_negative`（受控 no-match 探针）并在本机启动 native publisher/subscriber 观察未匹配，覆盖三项：错误 domain（76 vs 75）、错误 topic 名称（`rt/ucmini_other`）、错误类型（`uc_probe::msg::StatePubSubType`）；`run/negative_matrix.log` 记录 **3/3 PASS**（远端 no-match 返回 0，本机 match timeout 非零），证明无伪匹配 | `run/negative_matrix.log`、`run/negative_domain.*.log`、`run/negative_name.*.log`、`run/negative_type.*.log`；QoS 负向未在本轮物理重跑，沿用 EV-27 容器内实际 BE/RELIABLE incompatible QoS 结果（C.5） |
| 物理传输证据 | 测试前后读取两端接口计数器：本机 `enp0s31f6` RX bytes 754343→768229、packets 7286→7347；远端 `enxec1ac302fe6f` RX bytes 46715239433→46715251843、packets 61485266→61485332（errors/dropped 为 0），证明流量经物理以太网而非仅本机回环/容器 | `run/pps_before.log`、`run/pps_after.log`、`run/pps_evidence.log`、`run/evidence_sha256.log`；计数器日志以接口 RX 为主要证据，TX 未作为断言字段 |

**结论**：PC-04 的限定环境目标已达成：授权直连双物理机、domain75、C++/Python/Humble Topic/Service 全矩阵（含 Python Topic↔Humble 与 PC-03 转换 IDL）20/20 正例、domain/name/type 3 项物理负向 PASS，并有物理接口 RX 计数器增量。`R-10` 在**限定物理环境与原型对象上 PASS**；仍须在正式 installed `dclcpp`/`dclpy` 产物上由 IM-09-02 复验，QoS 负向沿用 EV-27，远端无 ROS 故未做 ROS↔ROS。PC-04 PASS 不改变 DC-05 的 PARTIAL（其余 R 仍 PARTIAL），也不构成 DC-07 PASS。

### C.8 R3 PC-05 依赖/预算/排期收口记录

**范围与性质**：本节记录 2026-12-26 对 PC-05 的收口结果；证据根目录 `/home/siyuey/workspace/dcl-mini-qualification/20261226/pc05`。内容包括用户确认的依赖 pin/安装模式/相对性能候选预算/1 FTE 排期假设（D-19..D-22）、依赖与许可证清单、R-01..R-13 收口台账。它是 DC-07 前的候选基线及**历史快照**，不是正式发布 SBOM/clean-install/性能资格。**D-24 调整说明**：D-19 中 Fast DDS/Fast CDR/foonathan/Fast DDS-Gen 版本 pin 已被 D-24 取代（运行时使用目标 ROS 2 Humble 自带系统库、Gen 版本不固定）；本节的 pinned 依赖/许可证/哈希保留用于历史溯源，不代表当前目标 Humble 环境版本；目标环境依赖/许可证/SBOM 由 IM-01/IM-10 重验。

| 项目 | 实际结果 | 原始证据与边界 |
| --- | --- | --- |
| 依赖 pin（D-19，历史快照；已被 D-24 取代） | Fast DDS 2.6.9（commit `61f8b640...`，`libfastrtps.so.2.6.9` SHA256 `935a878b...`，Apache-2.0）；Fast CDR 1.0.28（commit `7ebc45e0...`，`libfastcdr.so.1.0.28` SHA256 `d203700e...`，Apache-2.0）；foonathan_memory 0.7.1（commit `19ab0759...`，static SHA256 `0df2a59a...`，Zlib）；Fast DDS-Gen 2.1.3（commit `3681a3b4...`，source-built jar SHA256 `71916341...`，Apache-2.0）；pybind11 2.9.1-2（BSD-3-Clause）；OpenJDK 11.0.33.1（GPL-2.0-with-Classpath-exception）；Asio 1.18.1（Boost-1.0）；系统 runtime libtinyxml2 9.0.0+dfsg-3（Zlib）、libssl3 3.0.2-0ubuntu1.31（Apache-2.0）、CPython 3.10.12（PSF 类）、libstdc++6 12.3.0（GPL-3.0-with-GCC-runtime-exception）、libc6 2.35（LGPL-2.1+）。无 upstream patch；clean-env ldd 指向 standalone SDK，无 ROS/`not found`/`libpython` | `dependencies.json`、`dependency_manifest.md`、`licenses/`（12 份 LICENSE/版权文件）、`run/license_sha256.log`、`run/system_packages.log`、`run/clean_ldd.log`；正式发行 SBOM/许可证打包/ABI/clean-install 仍归 IM-01/IM-10 |
| Humble 历史核对 | 只读克隆 `ros2-gbp/fastdds-release`/`fastcdr-release`：Fast DDS 存在 `release/humble/fastrtps/2.6.9-1` 与 `debian/ros-humble-fastrtps_2.6.9-1_jammy`（2024-11-20）；Fast CDR Humble 标签只有 1.0.24-1/-2（2022-04-20）和 1.0.29-1（2025-12-12），无 1.0.28。Fast DDS `v2.6.9` 的 `fastrtps.repos` 明确配套 `fastcdr v1.0.28`、`fastddsgen v2.1.3`、`foonathan_memory_vendor v1.2.2`。故最终 pin 选择上游配套且 PC-01..PC-04/EV-26 已实测的 2.6.9+1.0.28；同时记录 Humble 历史 2.6.9 包链接 distro Fast CDR 1.0.24、PC-04 已与当前 Humble 2.6.10+1.0.24 peer 互通 | `run/ros_history_fastdds.log`、`run/ros_history_fastcdr.log`、`dependencies.json` 的 `humble_historical_cross_check`；历史仓库仅作调查，不修改远端/系统包 |
| 安装/发行模式（D-20） | 用户确认 **Install tree + 外部 SDK**：V1 安装 `dclcpp`/`dclpy`/`dcl-idl` 与生成业务包；Fast DDS/Fast CDR/foonathan SDK 由目标 ROS 2 Humble 系统库提供（D-24 修订；不固定版本、不捆绑），安装树/wheel 不捆绑；不链接 ROS runtime；不再保留“安装树 vs wheel 待定” | `dependency_manifest.md`、`docs/dcl.md` §7.2/§7.4；正式 clean install/uninstall 仍由 IM-10-01/G-BUILD/G-REL 验证 |
| 性能候选预算（D-21） | 用户确认相对候选阈值：C++ DCL p99 ≤ 2×同 run/同配置 stock Fast DDS p99；Python DCL p99 ≤ 2×同 run C++ DCL p99；reliable 受控速率无 gap/dup；30min×3 无持续 RSS/内存增长趋势；受控条件下 close/stop ≤ 1s、stop 不阻塞 callback；close/stop 后 pending=0。throughput/CPU/RSS 绝对值记录供评审；正式 Q-08/IM-09-04 实测并 DC-07 冻结，不预设硬实时 SLA | `performance_budget.json`、`docs/dcl.md` §8.2；尚未执行正式 DCL 性能测量，R-11 保持 PARTIAL，EV-25 等 prototype 数字不能替代 |
| 52 任务 owner/估算/排期（D-22） | 用户确认 1 名全职实施工程师假设；52 个 IM 任务全部给定 Owner 角色（QE/RE/GE/DOC 为同一 1 FTE 角色帽，REV 独立审查不计 1 FTE）与工程估算：实现 188 pd + 独立审查 3 pd = 基础 191 pd ≈ 38.2 周；20% 管理储备 39 pd，计划 230 pd ≈ 46.0 周；依赖最长关键路径 112 pd（30 个任务），1 FTE 串行排期按依赖合法顺序覆盖全部 52 任务；T0=DC-07 PASS/IM-01 授权，估算非交付承诺，不含外部等待/请假/储备外返工 | `generate_plan.py`、`schedule.json`、`schedule.md`、`tasks_plan.csv`、`run/plan.log`；B.2 已同步每任务 Owner/估算列，B.3 有汇总；产能/估算变化须更新证据，不得以文档进度冒充开发完成 |
| R 收口台账与用户决策 | `closure_ledger.md` 记录 D-19..D-22 决策与 R-01..R-13 当前状态：R-10 限定物理环境/原型对象 PASS；R-01～09、R-11～13 仍 PARTIAL，并登记剩余正式实现/资格任务；无风险被文档编辑伪造成 PASS | `closure_ledger.md`、`docs/dcl.md` §8.4；正式实现/资格由 IM-01..IM-10 后续执行，DC-05 仍 PARTIAL，DC-07 仍 NOT STARTED |

**结论**：PC-05 的收口目标已达到并保留可复核证据：D-19..D-22 用户决策（其中 D-19 版本 pin 已由 D-24 取代）、依赖/许可证清单（历史 pinned 快照）、Install tree + 外部 SDK 安装模式（外部 SDK 现指目标 ROS 2 Humble 系统库）、相对性能候选预算、52 个 IM 任务 owner/估算/1 FTE 排期与 R-01..R-13 台账均已记录。PC-05 PASS 仅为 Pre-DC-07 收口，不代表正式发行 SBOM/性能/实现完成；R-01～09、R-11～13 仍 PARTIAL，DC-05 仍 PARTIAL，DC-07 仍未启动。

> **历史记录说明**：以上“R-01～09、R-11～13 仍 PARTIAL / DC-05 仍 PARTIAL”是 PC-05 当时记录；PC-06..PC-09 后续设计级收口、D-23 实现阶段门禁与当前风险状态见 §8.4 与 C.9–C.12。
>
> **D-24 调整说明**：用户已确认不再固定 Fast DDS/Fast CDR/foonathan 版本，使用目标 ROS 2 Humble 自带系统库；Fast DDS-Gen 版本也不固定。PC-05 及 PC-06..PC-08 的 pinned SDK 2.6.9 + Fast CDR 1.0.28 + Gen 2.1.3 证据保留为历史/环境限定记录，不构成目标 Humble 库/环境 Gen 的资格证明；重验由 IM-01/03/05/06/07/08/09/10 门禁负责。

### C.9 R3 PC-06 生成器/桥接/转换器收口记录

**范围与性质**：本节及 C.10–C.12 记录 2026-12-26 PC-06–PC-09 设计级收口；证据根目录 `/home/siyuey/workspace/dcl-mini-qualification/20261226/r3-closeout`。这些是资格沙箱中的设计级探针/原型证据，不是生产 `dclcpp`/`dclpy`/正式 `dcl-idl` 实现或发行资格；C.7/C.8 中当时的 PARTIAL 状态句保留为历史记录。**D-24 边界**：本节 C.9–C.11 的探针/生成/运行证据均在历史独立 pinned SDK（Fast DDS 2.6.9 + Fast CDR 1.0.28 + foonathan_memory 0.7.1）与历史 Gen 2.1.3 上采集；D-24 后不作为目标 ROS 2 Humble 自带库或环境 Gen 的资格证明，目标 Humble 环境重验归 D-23/D-24 实现阶段门禁。

| 项目 | 实际执行与结果 | 原始证据与边界 |
| --- | --- | --- |
| AST / owner / depfile / 原子发布（R-02） | 官方 Gen 2.1.3 `-ppPath` 捕获 `Source.pp`/`Dep.pp`，markers 与 `cpp -M` depfile 均包含 `Dep.idl`；两独立根捕获/binding/规范化生成树一致；include 变更更新捕获/AST binding/Dep.h；malformed、missing、reopen、wstring 均 fail closed（wstring Gen 生成但 AstTool 以 `IDL-E03` 拒绝）；staged version 原子 `current` 切换，malformed 失败保留旧树；owner/schema 冲突拒绝；发现官方 Gen 可能写 JVM identity-hash 注释，`normalize_gen.py` 规范化后消除该非语义差异 | `generator/run/{gen_determinism.log,gen_depfile.log,gen_negative.log,gen_atomic_publish.log,gen_identity_comment.log}`、`generator/AstTool.java`、`generator/normalize_gen.py`、`generator/owner_publish_test.py`；资格驱动/原型，生产 emitter 集成与完整诊断归 IM-03-01..07 |
| 真实 corpus CDR 与 clean public 桥接（R-03/R-12） | 真实 `dc05/corpus` 37 IDL/61 struct：`fill_corpus.py` 逐字段非默认填充 + `_r3_all_roundtrip` Fast DDS serialize/deserialize + C++ `operator==` + Python 属性快照相等，**61/61 PASS，fields=157**；负向 uint8 range/wrong type/嵌套值语义通过；多类型 clean bridge fixture（enum/bounded string/nested/fixed array/bounded sequence）公共头零 SDK，公共↔私有 CDR len=64 与独立 stock Gen 字节完全一致，type=`r3_probe::msg::State`；validate/非法输入保留原值；`DCLCPP_PUBLIC` 导出符号、DSO NEEDED/ldd、Python 绑定均通过 | `generator/run/{corpus_cdr.log,corpus_negative.log}`、`generator/bridge/{include,gen,idl,src,run/{app.log,py.log,ldd_app.log,ldd_py.log,ldd_all.log,header_scan.log,abi_symbols.log,readelf_business.log,readelf_private.log,build_private.log,build_business.log,build_app.log,build_py.log}}`；全 61 类型的 clean public 生成器尚未实现，正式 emitter/全 API parity 归 IM-03-05/07、IM-07-03/04 |
| 跨包安装与 owner 身份（R-04） | 安装前缀下 C++ clean CMake consumer（无 SDK 头/无 Python/JDK/ROS）编译运行 PASS；Python `pkg_a`/`pkg_b` 两种 import 顺序共享类身份 PASS；owner/schema fingerprint 冲突拒绝、原子发布旧版本保留 PASS；CMake exported imported target 与 ldd 仅指向本地安装库/pinned SDK（无 `/opt/ros`/libpython/not found） | `generator/run/{cross_pkg_cpp.log,cross_pkg_py.log,cross_pkg_conflict.log}`、`generator/cross_pkg/{prefix,consumer}`；正式版本化 owner 包、卸载与完整 scoped 生成归 IM-03-06/07、IM-07-04 |
| `dcl-idl convert-ros` 资格原型（R-13/GEN-11..14/G-IDL-07 预检） | stdlib-only CLI 转换真实 Humble `String`、`AddTwoInts`、`JointState`、`PoseStamped` 及递归 `Header`/`Time`/`Pose`/`Point`/`Quaternion` 共 9 个 IDL，manifest 无绝对路径；边界 fixture `Demo`/`DemoSrv` 生成并编译；输出确定性 byte-identical；`.action`/wstring/missing/cycle/unsupported default/nested action/错误 mapping version/空 srv/多 `---`/输出提交失败均返回 `ROS2-E01..E06` 且旧输出 SHA 保留；导入仅 stdlib、无 ROS runtime/rosidl；Fast DDS-Gen 2.1.3 生成类型 10 个 type name 全匹配 manifest；String/AddTwoInts CDR hex 与 pregen-Humble 逐字节一致（len 20/20/12），JointState len=88/PoseStamped len=84 roundtrip；GEN-14 由冻结转换器输出重建 C++/Python 模块并与 Humble Topic/Service 8/8 PASS（type name/identity/payload `ucmini`+`42` 断言，`convert_gen14_driver.log` 末尾 `DRIVER_PASS`） | `generator/{dcl-idl,convert_ros.py,run/{convert_cli.log,convert_custom.log,convert_determinism.log,convert_negative.log,convert_no_ros.log,convert_type_name.log,convert_cdr_compare.log,convert_custom_type_names.log,convert_gen14.log,convert_gen14_driver.log},gen-real,out}`（8 case 原始 `gen14_*.fg/bg.log` 已汇总于 `convert_gen14.log`）；这是资格原型（非正式安装 CLI/完整语法覆盖），正式工具/安装/CMake/示例归 IM-03-08/09、IM-08-03 |

**结论**：PC-06 的设计级目标达到并保留可复核证据（历史 pinned SDK/Gen 2.1.3 环境限定）；R-02/R-03/R-04/R-12/R-13 按 D-23/D-24 标记为设计级收口（限定探针/原型）并映射实现阶段门禁（生产 emitter、全 61 clean public 生成、正式 ABI/API parity、目标 ROS 2 Humble 自带库/环境 Gen 重验与正式 `convert-ros` 工具仍待 IM）。不得把资格沙箱原型宣称为生产实现或正式 GEN/G-IDL 资格 PASS，也不得把历史 pinned 证据宣称为目标 Humble 基线的资格证据。

### C.10 R3 PC-07 运行时/生命周期/Server/Executor/Python 收口记录

**范围与性质**：证据根 `/home/siyuey/workspace/dcl-mini-qualification/20261226/r3-closeout/runtime`；探针链接历史独立 pinned Fast DDS 2.6.9/Fast CDR 1.0.28，使用真实 Fast DDS 实体与可控 barrier/CV；ASan/UBSan 仅 instrument 探针/自研代码，Fast DDS 预编译 SDK 未 instrument；不是生产 `dclcpp`/`dclpy` 实现资格。**D-24 边界**：本节结果来自历史 pinned SDK 环境，仅作设计/探针证据，不证明目标 ROS 2 Humble 自带 Fast DDS/Fast CDR/foonathan 版本；目标 Humble 环境的运行时/生命周期/sanitizer 重验归 D-23/D-24 实现阶段门禁（IM-02/05/06/07/09）。

| 项目 | 实际执行与结果 | 原始证据与边界 |
| --- | --- | --- |
| R-05 所有权/生命周期 | 真实 Fast DDS 创建链阶段 1..5 故障注入逆序 rollback；endpoint writer 后注入 rollback；live topic delete 返回 `PRECONDITION_NOT_MET`；同名不同类型创建冲突拒绝；drop weak wrapper 不关闭父 endpoint；domain 75/76 独立；**探针级故障标志在调用原生 `delete_topic` 前注入保留/重试（不是 Fast DDS 实际返回 delete failure）**；并发 create/close（closing 锁内/受 mutex 保护）无残留；30 次 create/close/delete 循环；ASan/UBSan + leak check exit=0；R-05 TSan 运行 probe data-race=0，warning block 含探针调用帧（如 `r05_ownership.cpp:145`），锁环位于未 instrument 的 `libfastrtps.so.2.6`；本次运行 447 lock-order-inversion/41 double-lock（计数随 TSan 交错变化，以 `tsan_summary.log` 为准） | `runtime/run/{ownership.log,ownership_tsan.log,tsan_summary.log,runtime_env.log,build_r05.log,build_r05_tsan.log}`、`runtime/r05_ownership.cpp`；真实 DDS 探针，非完整 Context/Node API；真实 SDK delete-failure 并发与全失败矩阵归 IM-02/IM-05-05/IM-09-03 |
| R-06/R-07 Server/Client 终态 | 真实 Fast DDS 两 Client×100：200 请求/响应 payload/sequence/identity 全部一致；错误 client 的响应被按 related writer GUID 忽略（本次 `service_terminal.log` 记录 client2 ignored_foreign=90、client1=100），无 cross-client；实际 Fast DDS 经 `FaultyRequestType` serialize 失败写入返回失败并恢复；ledger 覆盖 allocation/write-failure/capacity/deadline crossing/late/dup/foreign/cancel/stop/reset；500 terminal response/cancel/stop 竞争单终态 pending=0；CV waiter 唤醒；100 stop/write barriers + 100 reset handoffs 无泄漏；真实 DDS response/identity + ledger timeout sweep；ASan/UBSan exit=0；**response-copy failure 未在本探针注入**，与实际 Server handler exception/多 Server/first valid/wait_for_service 一起保留实现门禁 | `runtime/run/{service_terminal.log,runtime_env.log,build_r06.log}`、`runtime/r06_r07_service.cpp`、`runtime/run/tsan_summary.log`；完整生产 Client/Server 实现归 IM-06/IM-07-06/IM-09-03 |
| R-08 Python GIL/GC | 真实 Fast DDS typed String 回调：100 cyclic weak-slot Owner GC 回收；实际 DDS 消息回调值投递；callback 阻塞时 `request_stop` 非阻塞、`close` 返回 Busy、join 后关闭；关闭后独立外部 DDS publisher 对同 topic 执行 write-only 投递（`DataWriter::write` 返回 `write_ok=True`；关闭的探针无活跃 reader，无 ack/交付确认 oracle，仅证明 callback 计数未增加）；用户 callback 异常隔离且 worker 继续；外部 Owner 释放 + 显式 close；SIGINT 被调用者观察并 request_stop/close；子进程 live probe 干净退出；ldd 仅 pinned SDK、无 ROS/libpython | `runtime/run/{python_gil_gc.log,python_ldd.log,runtime_env.log,build_r08.log}`、`runtime/r08_runtime_py.cpp`；生产 dclpy facade/完整异常翻译/Context-GC 竞争归 IM-07-01/02/07 |
| R-09 Executor/WaitSet | 真实 WaitSet/Guard：1000 pret-rigger wake/reset；实际 keyed Fast DDS invalid=1 被跳过；两 reader ready>16 RR 首轮 a=16/b=1；dual spin/add/close Busy；**probe-model callback reentry WouldDeadlock**（`in_callback` 标志模型，非完整锁序实现）；idle timeout=80ms；sticky stop spin_once 返回 0ms；running stop 相对阻塞 callback 0ms 且仅 1 callback；1000 次真实 Fast DDS create/attach/detach/delete；ASan/UBSan exit=0；TSan 运行功能全通过，probe-owned data-race 报告 0，warning 汇总为本次运行 2008 lock-order-inversion + 1004 double-lock（warning block 含探针调用帧，锁环位于未 instrument 的 `libfastrtps.so.2.6`；计数随 TSan 交错变化，以 `tsan_summary.log` 为准），不代表 probe↔SDK 集成无锁序问题 | `runtime/run/{executor.log,executor_tsan.log,tsan_summary.log,runtime_env.log,build_r09.log,build_r09_tsan.log}`、`runtime/r09_executor.cpp`；完整生产 Executor/持续 runner 与 SDK TSan 边界处理归 IM-05-01..05/IM-09-03 |

**结论**：PC-07 设计级目标达到（历史 pinned SDK 环境限定）；R-05～R-09 按 D-23/D-24 设计级收口并映射实现阶段门禁；TSan SDK 警告与探针边界已诚实记录，正式实现不得据此宣称完整 TSan 通过或目标 ROS 2 Humble 自带库资格通过。

### C.11 R3 PC-08 SDK/ABI/性能证据收口记录

**范围与性质**：证据根 `/home/siyuey/workspace/dcl-mini-qualification/20261226/r3-closeout/sdk-perf`；使用历史 PC-05 pinned SDK 与真实 LowState corpus，不是正式 `dclcpp`/`dclpy` 发行或正式 G-PERF。**D-24 边界**：本节 pinned SDK/Gen 2.1.3 的 ABI/clean ldd/retcode/重建差异/benchmark 均为历史/环境限定证据，不证明目标 ROS 2 Humble 自带 Fast DDS/Fast CDR/foonathan 或环境 Gen 版本；目标环境重验归 D-23/D-24 实现阶段门禁（IM-01/IM-09/IM-10）。

| 项目 | 实际执行与结果 | 原始证据与边界 |
| --- | --- | --- |
| R-01 SDK/ABI/clean 证据（历史 pinned 环境） | 历史 pinned SDK/Gen jar 的 SHA256 与 PC-05 dependency manifest/许可证全部匹配（D-24 后不作为目标 Humble 库/环境 Gen 资格证明）；C++ `retcode_smoke`（participant/topic/writer/reader/guard/匹配/写读、same-name/type conflict、live-topic precondition、删除）PASS；clean ldd 仅解析 pinned `libfastrtps.so.2.6`/`libfastcdr.so.1`，无 `/opt/ros`/libpython/not found；Python consumer ldd 同样 clean；SONAME/导出符号数量记录（libfastrtps 9995 / libfastcdr 197）；正式 release clean install/SBOM 归 IM-01/IM-10 | `sdk-perf/run/{sdk_clean.log,sdk_driver.log,license_manifest_check.log,pinned_hashes.log,sdk_ldd_abi.log,retcode_smoke.log,build_retcode.log}`；`retcode_smoke` 实际范围是 retcode/guard/topic/name-type/live-topic（XML profile/QoS 证据沿用 EV-27，本 smoke 无 service 路径）；运行脚本 `sdk-perf/run_sdk_verify.sh`；pinned SDK 的 `.comment` 为 GCC 11.4.0-1ubuntu1~22.04.3、源路径 `/tools/stock269` |
| SDK 源级重建差异（历史 pinned 环境观察；发布门禁） | 主机从同 commit/options fresh configure/build/install 成功，行为 smoke 通过；但 `libfastrtps.so.2.6.9` SHA256 `935a878b...`（pinned）vs `a32bb9e1...`（fresh）、`libfastcdr.so.1.0.28` `d203700e...` vs `1932270b...`；差异来自 GCC patch (22.04.3 vs 22.04.5) 与嵌入 source path；PC-05 manifest 中 host 环境字段需以本记录理解，不把 fresh rebuild 当 pinned artifact；D-24 下目标 Humble 系统库的 ABI/clean ldd/retcode/可复现构建须重验 | `sdk-perf/run/{prefix_hashes.log,sdk_reproducibility_diff.log,config_*.log,build_*.log,install_*.log,retcode_smoke_fresh_prefix.log}`；可复现构建/编译器与路径记录/SBOM 归 G-REL/IM-01/IM-10 |
| R-11 统一 benchmark 原型校准（历史 pinned 环境） | 真实 LowState 1.5ms 流：stock C++ 45s（warm 10k/measure 20k）p99=180us、零 gap/dup、teardown 1.588ms；DCL-like C++ clean public↔stock 45s p99=190us（1.06×）、conversion 641ns/512ns、teardown 2.180ms、零 gap/dup；现有 stock Python binding 30s p99=230us（1.21× C++ DCL，无独立 warm-up、非公开 clean dclpy），零 gap/dup；3 组 RSS start/end 稳定在短时观测范围 | `sdk-perf/run/{bench_summary.md,bench_stock.json,bench_dcl_cpp.json,bench_dcl_py.json,bench_smoke_*.json}`、`sdk-perf/r11_bench.cpp`；短时/单进程/单负载、不构成 30min×3/G-PERF、不替代 IM-09-04 |

**结论**：PC-08 的设计级/R-01、R-11 原型校准目标达到（历史 pinned SDK 环境限定）；历史 pinned SDK 行为与依赖边界验证通过，但二进制重建可复现性差异、目标 ROS 2 Humble 自带库 ABI/clean ldd/retcode/性能重验必须作为 G-REL/G-PERF/IM-01/IM-09-04/IM-10 门禁，正式性能测量归 IM-09-04；不得把 45s/30s 原型数字写成正式 SLA，也不得把历史 pinned 结果宣称为目标 Humble 环境资格 PASS。

### C.12 R3 PC-09 DC-07 预检证据清单与缺口报告

**范围与性质**：证据根 `/home/siyuey/workspace/dcl-mini-qualification/20261226/r3-closeout/dc07-preflight`；本次生成 `dc07-evidence-checklist.md`、`dc07-gap-report.md`、`evidence_manifest.json`、最终指纹 `rev5-fingerprint.txt`、冻结记录 `dc07-freeze-record.md` 与可重放脚本 `make_preflight.py`，并刷新 `run/evidence_sha256.log`。内容按 §8.5 七步审查组织，逐风险列出设计级状态、证据路径/SHA256、残余实现门禁与 P2 限制。**D-24 预检边界**：当前原始证据仍为历史 pinned SDK/Gen 2.1.3 环境采集；清单/缺口报告已明确标注该历史限定及目标 ROS 2 Humble 自带库/环境 Gen 的重验门禁，不将其冒充为 D-24 目标环境的资格证据。**D-25 冻结基线**：§6.8/§6.9 合同、repo/branch、版本/SONAME、CycloneDX 1.5 JSON SBOM、发布 scope 与目标环境库/Gen 前置记录见 `dc07-freeze-record.md`。

| 项目 | 实际结果 | 证据与边界 |
| --- | --- | --- |
| 预检清单与缺口 | R-01..R-13 共 13 条：R-10 为限定物理环境/原型对象 PASS；其余 12 条为设计级收口（限定探针/原型）并按 D-23 映射实现阶段门禁；无设计阶段 P0/P1 blocker；P1 实现门禁 12 项与 P2 限制（SDK 重建哈希、R-09/R-05 TSan SDK 边界、R-08 关闭后 write-only 无 ack oracle、R-11 原型范围、R-10 物理范围、Gen 注释规范化、R-13 驱动/脚本哈希）均已登记；D-24 后清单/缺口报告另标注全部历史证据的 pinned SDK/Gen 2.1.3 环境限定及目标 ROS 2 Humble 自带库/环境 Gen 重验门禁；D-25 生成合同冻结值、repo/branch/版本/SONAME/SBOM/发布 scope 与 Gen 前置已登记 | `dc07-preflight/{dc07-evidence-checklist.md,dc07-gap-report.md,evidence_manifest.json,make_preflight.py,rev5-fingerprint.txt,dc07-freeze-record.md}`、`run/evidence_sha256.log`；manifest 对所有新证据、prior PC 证据及 22 个 driver/source 脚本计算 SHA256，脚本校验路径存在性与非空；R-10 per-case 日志已登记；D-24 目标环境版本/库哈希/Gen 前置补记于 rev5 指纹与冻结记录 |
| DC-07 结论状态 | 预检证据包完成、可供独立 reviewer 审查；**正式 DC-07 仍 NOT STARTED**，独立 reviewer 尚未签署 PASS/REJECTED；生产代码/IM-01 未授权。独立预审 rev1 发现的 5 组 P1 证据完整性问题已按 rev2 修订（冻结 convert 脚本并重跑、重建 CDR compare、R-01 smoke 收紧、R-05 探针 flag/TSan/锁修复、非空构建/头扫描/环境日志、probe-model/外部投递表述）；独立复核剩余的 GEN-14 重跑 P1 与 8 项 P2 已按 rev3 修订；D-24 调整按 rev4 记录；**独立正式 R3 DC-07 审查（rev4）** 结论为 REJECTED（P0=0、P1=3、P2=6）；rev5 已按审查结论修订 P1-01（D-25 冻结 §6.8 八项生成合同与 §6.9 CLI）、P1-02（清除旧 pinned SDK/Gen 2.1.3 规范性冲突并统一为 D-24 目标 Humble 库/环境 Gen）、P1-03（D-25 冻结 repo/branch/版本/SONAME/SBOM/发布 scope，记录当前 Humble 库哈希/ABI、Gen jar 作为 IM-01/03 前置，生成 `dc07-freeze-record.md`）及 P2（Gen 兼容性验证集、双身份 GUID 规则、wait_for_service 未 attach 语义、R-10 per-case 日志、历史措辞/索引清理）；须独立 reviewer 对 rev5 重新审查签署 | 同上；本文件与 C.9–C.11 不构成 DC-07 PASS，也不能替代独立审查或正式 IM/发行资格 |

**结论**：PC-09 完成 R3 DC-07 预检证据清单与缺口报告；用户已批准的 D-23 实现阶段门禁映射、D-24 依赖策略调整（目标 ROS 2 Humble 自带库/Gen 不固定版本；历史 pinned 证据为环境限定）与 D-25 V1 冻结基线（repo/branch、0.1.0/SONAME .so.0、CycloneDX 1.5 JSON SBOM、§6.8/§6.9 合同、发布 scope、Gen 前置）已写入 §8.4/B.2 与 C.12，并刷新 `rev5-fingerprint.txt` 与 `dc07-freeze-record.md`。当前须由独立 reviewer 对 rev5 复审并签署 PASS/REJECTED；在正式签署前，DC-07 仍 NOT STARTED、不得启动 IM-01 或宣称正式 PASS。D-24 目标 Humble 环境的重新构建/运行/性能验证为 IM 实现阶段门禁，不因修订预检证据包而自动通过。
