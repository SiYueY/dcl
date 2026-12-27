# DCL 工程开发就绪度审查记录

> 审查日期：2026-12-26
> 审查输入：`mini` 分支 `docs/` 原 01～05 分册与 README（输入基线提交 `bf1b95e`）
> 性质：**审查记录与问题台账，不是设计 Authority**。原 01～05 分册已合并重写为 [`dcl.md`](dcl.md)，是 DCL 当前唯一设计 Authority；本文件保留审查当时的分册编号、章节引用与证据台账，不改变产品范围，不替代 DC-05/DC-07，也不新增任何测试 PASS 结论。
> **文档整合说明**：阅读本记录中的旧编号时对应关系为 01→`dcl.md` §1、02→§2、03→§3–§5、04→§6、05→§7–§8 与附录 A–C；D-01..D-03 及待决策项已同步至 `dcl.md` §8.4，资格与风险状态保持不变。
> **项目名说明**：项目整体名称后续统一为 **DCL（DDS Client Library）**，C++ 组件为 `dclcpp`（CMake target `dclcpp::dclcpp`），Python 组件为 `dclpy`。本记录中出现的 Mini DCL、`dclcpp::core`、`native_code` 等为审查当时的历史用语，保留原始审查证据语义，不代表当前 API。当前接口、ROS 2 转换、Limit 零值语义、生成类型桥接、内部命名、依赖/安装/性能候选预算/排期以 `dcl.md` §8.4 的 D-11..D-23 及 C.6–C.12 为准；本记录不重写历史审查证据，当前风险/资格状态以 `dcl.md` §8.4 与 D-23 实现阶段门禁为准（设计级收口不等于正式实现/发行 PASS）。

## 1. 审查范围、标准与方法

审查以 01 的 25 条需求（17 条 MD-F + 8 条 MD-Q）和 05 §8 DC-07 检查项为骨架，覆盖 9 个维度：

1. 需求与验收闭环（01、05 §4/§5.2/§6.2）
2. 架构、所有权与静止拓扑（02 §3–§4/§7、03 §5–§7）
3. C++/Python 公共 API 合同与错误通道（03 §1–§7）
4. 名称、QoS、Wire 与 Service 请求关联（02 §5、03 §2/§4/§6.4）
5. IDL 类型生成与语言绑定（04 全篇）
6. 构建、依赖、安装与工程结构（02 §2.2/§6、04 §5、05 §7）
7. 测试规格、性能与资格证据（03/04 case 表、05 §4/§6/§8）
8. 实施任务可执行性（05 §5）
9. 文档一致性与交叉引用（01～05、README）

方法：只读静态审查 + 自动化映射核对。本轮**不编写生产代码、不运行新的 DDS/资格实验、不修改既有 EV/Q/R 证据状态**。严重度定义：

- **P0**：合同缺失或自相矛盾，直接导致实现方无法确定行为、跨语言/跨模块不兼容或不安全资源管理；进入正式开发前必须解决或明确决策。
- **P1**：不阻塞最小骨架搭建，但会在实现/联调/发布前造成返工或验收争议，应在 DC-07 前解决或登记明确关闭条件。
- **P2**：文档清晰度、示例或可维护性改进。

## 2. 用户确认的设计决策（2026-12-26）

以下决策已在本轮应用到 01–05、README 和本记录；三项均为用户确认（当时工作名为 Mini DCL，现统一为 DCL）。

| ID | 决策 | 应用范围 | 状态 |
| --- | --- | --- | --- |
| D-01 | 项目/设计名保持 Mini DCL；代码标识统一为 C++ `dclcpp`（namespace、`include/dclcpp/`、CMake package/target `dclcpp`/`dclcpp::core`、`dclcpp::TypeTraits`、`dclcpp::Error`）与 Python `dclpy`（import 包、`DclpyError`、`dclpy._dclpy`）；生成 CMake 函数 `dclcpp_generate_types`、CLI `dcl-idl`、factory token `_dclpy_factory`。 | 02/03/04/05/README/06；05 历史 EV 证据文件名保留原样，不改写历史记录（见 05 EV-21 标注） | APPLIED（文档） |
| D-02 | 公共 C++ 头文件（`include/dclcpp/` 与生成业务公共头）不得 include 或声明 Fast DDS/Fast CDR 类型；`dclcpp::core` 仅 PRIVATE 链接 SDK；`TypeTraits<T>` 仅暴露 `dds_name`/`owner_input_sha256`/`validate`/`message_type()`，`message_type()` 返回公共不透明 `dclcpp::MessageType`，官方 Gen `PubSubType`/序列化只在私有生成单元；公共头扫描列为 Gate。 | 01 MD-Q01/Q04、02 §2.2/§6/§7、03 §1/§2.1、04 §1/§2/§4/§5/§6、05 G-BUILD/G-API/§7/tasks | APPLIED（文档） |
| D-03 | IDL 生成支持并默认同时产出 C++ 与 Python；CMake `LANGUAGES` 默认 `CXX;PYTHON`，CLI `--language` 默认两者；显式 `CXX`-only 仅作为无 Python 环境的裁剪优化，默认/主资格路径必须覆盖两者。 | 01 MD-F02.1/F02.2/F08.1、04 §2/§4/§5/§6、05 IM-01/03/07/10 与 Gate | APPLIED（文档） |

## 3. 结论摘要

- 结构性与可追溯性基线通过：01/05 需求集合完全一致（25 条）；49 个唯一 IM task、前置依赖可解析、DAG 无环且全部被需求矩阵直接引用；42 个测试 case 与 12 个风险均已定义并被引用；跨文档章节引用与相对链接有效。
- 前一轮识别 13 项发现（**P0 × 3、P1 × 9、P2 × 1**），无歧义的合同缺口已直接修订到 03/04/05；需用户决策或外部验证的项保持 OPEN，并在本文登记。本轮追加 D-01/D-02/D-03 用户确认决策，已应用到规范文档；受影响的 ER 状态同步更新，外部证据项仍 OPEN。
- **就绪结论：仍为 MD-V1-R2 设计候选，不是工程开发基线。** DC-07 仍未通过（预检 REJECTED）；R-01～09、R-11～12 仍为 PARTIAL，R-10 物理互操作仍 BLOCKED。本文不能替代 DC-07 独立审查，也不能把文档修订当作实现或资格完成。
- **D-24 调整注记（非历史 ER 原文改写）**：用户已调整依赖策略：不再固定 Fast DDS 相关库版本，运行时使用目标 ROS 2 Humble 自带 Fast DDS/Fast CDR/foonathan 系统库；Fast DDS-Gen 版本也不固定（环境官方 Gen + 兼容性验证）。下文 ER-08/ER-13 等历史审查条目保留当时记录；当前规范以 `docs/dcl.md` §8.4 D-24 与 §1.7/§7.2/§7.4 为准，目标 Humble 环境重验归 IM 实现阶段门禁。

## 4. 发现与处理台账

| ID | 级别 | 维度 | 证据（文档/位置） | 问题与工程影响 | 处理与关闭条件 | 状态 |
| --- | --- | --- | --- | --- | --- | --- |
| ER-01 | P0 | API 错误/生命周期 | 03 §1.2、§5.1、§6.3、§6.4；03 §2.4/§4.2/§6.4 对 `wait_for_service`、`matched_count`、`close` 的描述 | 公共 API 多数返回 `bool`/`int32_t`/`void`，但 `Closed`/`CleanupFailed`/`Busy`/`WouldDeadlock`/错误码（如 `add_node` 重复/跨 Context、`remove_node` 未附着）没有逐方法错误通道；实现者无法确定是返回值还是抛异常 | 在 03 §1.2 明确异常通道与不抛出的查询；在 §5.1 定义 Executor view/node 附着错误；在 §6.4 增加非 Result API 与 closed/cleanup 行；按 D-01 统一 Python 单一 `DclpyError` 口径。已修订，待独立 reviewer 对照声明复核 | FIXED（文档） |
| ER-02 | P0 | Client 请求合同 | 03 §1.2 `Client::async_send_request` 重载、`ClientOptions::default_timeout`、§4.2、§1.2 Request 说明 | 未说明无 timeout 重载是否使用 `default_timeout`、显式 timeout 如何覆盖、`<=0/NaN/溢出` 行为；`Request::cancel()`/`wait_for()` 的边界不完整，容易造成 deadline 与返回值实现分歧 | 在 03 §1.2/§4.2 明确 `default_timeout` 仅被无 timeout 重载使用、显式 timeout 覆盖、正有限校验、`wait_for` 只观测、`cancel` 仅 Pending→Cancelled 返回 true、终态异常映射。已修订，待 EV/SVC 回归 | FIXED（文档） |
| ER-03 | P0 | IDL traits/生成合同 | 04 §4.1（原仅 conceptual traits）、§2.5、03 §2.1 | `TypeTraits`/`ServiceTraits` 只给出概念片段：缺少 `validate` 异常类型、`dds_name` 必须等于官方 `get_type_name()` 的约束、`owner_input_sha256` 格式及 Service alias 的精确要求；Core 与生成器无法据此对齐模板合同；公共头还曾暴露 Fast DDS `TypeSupport` | 按 D-01/D-02/D-03：04 §4.1 明确 `dds_name`/`owner_input_sha256`、`validate` 抛 `dclcpp::Error(InvalidArgument)` 且不改输入、`ServiceTraits` 即 Request/Response alias 静态 pair；`TypeTraits<T>::message_type()` 返回公共不透明 `dclcpp::MessageType`，官方 Gen `PubSubType`/序列化只编译进私有生成单元；03 §2.1 明确 registered name 来源；默认生成 C++ + Python。已修订，待生成 fixtures 编译验证 | FIXED（文档） |
| ER-04 | P1 | 架构/Executor 边界 | 02 §3、03 §5.1–§5.2 | Executor 多 view 共享 state 时其他旧 view 的 `is_closed`/调用错误、`Executor(Context&)` 关闭 Context、`add_node`/`remove_node` 的错误码以及无 attached reader 时 `spin`/`spin_once` 行为没有明确合同 | 03 §5.1 增加 view 失效、构造 Closed、node 附着错误码、无 reader 的 spin/timeout 规则；保留 05 EXEC-03/04 验证。已修订，待并发/负向测试覆盖 | FIXED（文档） |
| ER-05 | P1 | Python API/stub | 03 §1.2/§1.3/§7.1、04 §4.1/§4.2、05 R-08/R-12 | 03 §1.3 原先声明的 Python 错误类名与 §1.2 表述有歧义；Python 枚举值/导入路径/生成的 stub 与 runtime 类一致性缺少明确验证口径；Python 生成原先为可选路径 | 按 D-01/D-03：03 统一为单一 `DclpyError`（按 `code` 分支），明确枚举成员名稳定而数值非 ABI；04 补充生成 Python 包 `dclpy` import/Service alias/stub 覆盖合同，并改为默认与 C++ 同次生成。生成 stub 与 runtime 一致性仍需在 IM-07-03/07 用 GEN-10 验证 | PARTIAL（设计已澄清；实现验证未做） |
| ER-06 | P1 | QoS/Duration/MatchStatus | 03 §1.2/§2.2/§2.4 | `QoS::reliable(depth)` 非法 depth 的处理、Duration 可为零/正值的边界、`MatchStatus` 三个字段的累计/重置/closed 语义及查询错误通道不完整；TRANSIENT_LOCAL 仍需资格 | 03 补充 depth 在 endpoint 创建时校验、Duration 正/零/有限规则、MatchStatus 当前/累计/最近 policy/不重置/closed 抛错；`Durability::TransientLocal` 仍按 05 风险与 MD-F06.2 保留待资格，见 §6 | FIXED（文档）；TRANSIENT_LOCAL OPEN |
| ER-07 | P1 | IDL 生成器/安装 | 04 §2.2、§2.3、§5 | CMake target/export/install 命名、manifest JSON schema 与字段名、业务包安装后可被 `find_package` 消费的合同仍多为“候选/概述”，生成器实现与消费端容易各自定义 | 按 D-01/D-02/D-03：04 §2.2/§2.3 明确 `dclcpp_generate_types`/`dcl-idl`/`dclcpp::core`、默认 `LANGUAGES CXX;PYTHON`、公共生成头零 Fast DDS/FastCDR、私有官方 Gen 输出、候选 target/export/install/Python 包约定；§2.3 给出 manifest v1 必需字段。具体字段/CMake 名称仍需 G-IDL-01/DC-07 冻结 | PARTIAL（合同已具体化；待冻结） |
| ER-08 | P1 | 依赖/构建/发行决策 | 01 §6、04 §5、05 §4.3 R-01/R-12、05 §8 | Fast CDR 1.0.28、foonathan_memory 0.7.1、pybind11 2.9.1、JDK 11 仍是候选 pin；Python 采用安装树还是 wheel、CMake option/初始仓库骨架未冻结；这会影响 CI、许可证、ABI 和消费者入口 | D-03 已解决“IDL 默认生成 C++ + Python”产物范围；剩余依赖 pin/许可证与安装方式保留 05 R-01/R-12 候选状态，并在 §6 列为待用户/工程决策。关闭条件：Q-01/R-01 给出 SDK/Gen/CDR/ABI/许可证指纹，IM-01-01/02 固化 configure-time pin 与干净消费端 | OPEN（待决策/证据；产物范围已定） |
| ER-09 | P1 | 测试/资格/性能 | 05 §6.2、§6.3、§4.3 R-10/R-11；01 MD-F06.2/MD-Q05 | group 行不足以直接执行逐 case；TransientLocal QoS、物理双机 R-10、MD-Q05 性能阈值与长期 RSS 归因仍无关闭证据；不能用 exit code 或容器结果代替 | 05 §6.2 已强制每个 case 落成独立 fixture 并引用实际 case/日志；§4.3/§4.5 账本状态不变。关闭条件：R-10 在授权隔离双机完成、Q-08 确定阈值、R-11/§6.3 完成长时与压力归因、各 case 的逐 ID fixture 通过 | PARTIAL / OPEN（外部条件） |
| ER-10 | P1 | 实施任务计划 | 05 §5、§5.2 任务表 | 49 个任务已有范围/前置/退出证据与需求追踪，但未逐任务列影响文件/CMake target/构建测试命令/证据路径；任务粒度对实现者仍可能产生不同理解 | 05 §5 已增加每任务启动前必须补充四项映射与歧义回流 03/04 的规则；具体任务映射需在产开发准入前补齐并复核 | PARTIAL（规则已补） |
| ER-11 | P1 | 诊断与错误值 | 03 §6.3、§6.4、§7.1 | 已要求 operation/endpoint/native_code 与 bounded stderr，但 operation/endpoint 命名和“不可解析消息”原则不明确，跨语言错误翻译/诊断可能不一致 | 03 §6.3 明确 operation 为公开 API/动作名、endpoint 为 best-effort 标识、按 ErrorCode 分支、native_code 仅 RetCode 存在；§6.4 新增错误行。实现侧 translator/日志验证仍属 IM-02/07/09 | FIXED（文档） |
| ER-12 | P2 | 示例/索引 | 03 §1.5 Python 示例、docs/README.md | Python 示例没有说明 `executor.spin()` 需由另一线程/信号 `request_stop()` 才能退出；README 未索引本轮审查记录 | 03 §1.5 已补注释；README 已补 06 链接（标注非 Authority）。文档格式/链接已重新校验 | FIXED（文档） |
| ER-13 | P1 | DC-07 准入门禁 | 05 §1/§2/§4.3/§4.5/§8 | 当前 11 项 R 为 PARTIAL、R-10 物理环节为 BLOCKED；清理失败最终 owner fallback、Python 真实 typed DDS+GC 组合、完整生成跨包链、物理双机与性能阈值尚无完整证据；DC-07 预检 REJECTED | 本轮不改变证据状态；按 05 §4.3 风险顺序关闭 R-01～12，完成真实故障注入/ASan/TSan/物理网络证据，再由独立 reviewer 执行 §8；任何 P0/P1 必须关闭或形成用户批准的明确边界 | OPEN（DC-07 阻塞） |

## 5. 需求—设计—验证缺口摘要

| 需求 / 领域 | 设计条款 | 对应验证/case | 未闭合事项与归属 |
| --- | --- | --- | --- |
| MD-F01.1/F01.2 创建事务、所有权、关闭 | 02 §3、03 §2.4/§2.5/§6 | LIFE-01..04、EXEC-03、R-05/R-09 | native delete failure 保留/重试、最后 owner fallback 尚未被真实失败注入证明；见 R-05/R-09、05 §4.3 |
| MD-F02.1/F02.2/F02.3 IDL 生成与类型语义 | 04 §2–§4、03 §2.1 | GEN-01..10、G-IDL-01..06 | 默认 C+++Python 产物与公共头零 Fast DDS/FastCDR 已入合同；真实 corpus 之外 enum/typedef/bounded sequence/key/跨包安装完整链仍 PARTIAL；见 R-02/03/04、IM-03/IM-07 |
| MD-F03.1/F03.2 Topic 数据路径 | 03 §2/§3、02 §4 | TOP-01..07 | TOP 规范已补非法 outbound/closed/QoS 负向；仍需逐 case 可执行 fixture（05 §6.2） |
| MD-F04.1/F04.2/F04.3 Service | 03 §4、§6.4 | SVC-01..13、G-SVC | wait_for_service 已补 SVC-13；R-06/R-07/R-08 的真实 SDK failure/CV/GIL 与多 Client 证据仍 PARTIAL |
| MD-F05.1/F05.2 Executor/并发 | 03 §5、§6、§7、02 §3.2 | EXEC-01..07、G-LIFE | 方法错误/视图/回调边界已明确；真实调度公平性、双 view、callback WouldDeadlock、GIL 集成仍待实现验证 |
| MD-F06.1/F06.2 名称/QoS/网络配置 | 02 §5、03 §2、§4.1 | WIRE-01、TOP-01/07、SVC-13、G-WIRE | TRANSIENT_LOCAL 与真实跨物理机 UDP 仍 OPEN；R-10 BLOCKED、R-01/R-12 PARTIAL |
| MD-F07.1 Humble wire | 02 §5、03 §2/§4 | WIRE-01、SVC-12、G-WIRE | 容器/原型证据不等于物理双机与完整多语言负向资格；需 R-10 关闭 |
| MD-F08.1/F08.2 安装/示例/文档 | 02 §6、04 §2/§5、03 §7.2 | GEN-07/08/09/10、G-API/G-BUILD | CMake/安装/manifest 合同已具体化但仍需 G-IDL-01/06 冻结；C++/Python 默认产物、无 Python/JDK 的 C++ 消费端需实现后验证 |
| MD-Q01～Q04/Q06/Q07 质量约束 | 02 §2.2/§6、03 §6/§7、05 §7 | G-BUILD/G-REL/G-LIFE/G-API | 公共头零 Fast DDS/FastCDR 扫描已纳入 Gate；依赖 pin、许可证/ABI/符号/诊断与故障清理证据尚未全部闭合；见 R-01/R-05/R-08/R-12 |
| MD-Q05 性能/资源 | 05 §6.3 | G-PERF、R-11 | 阈值/业务 SLA 待用户确认；长时混合负载、Service/压力/RSS 归因未闭合（Q-08/R-11） |
| MD-Q08 独立验证 | 05 §1/§4/§6/§8 | 全部 Gate + 独立审查 | DC-07 未启动；不得以本轮文档审查或原型结果替代 |

## 6. 待用户决策 / 外部条件

1. **性能阈值与 SLA（MD-Q05）**：等待 Q-08/IM-09-04 给出 C++/Python 相对 native baseline 的 throughput/RSS/p99/close 预算，再由用户确认业务门槛；本文件不预设数值。
2. **物理双机互操作（MD-F07.1 / R-10）**：需要授权且可隔离的至少两台主机/网络，验证 Humble 双方向 Topic/Service 与全语言组合；容器结果不能代替。
3. **最终依赖与发布 pin（R-01/R-12）**：Fast CDR、foonathan_memory、pybind11、JDK 的最终版本/指纹、许可证清单与部署方式（安装树 vs wheel）需由用户/工程确认；当前只保留候选（D-03 已确定默认生成 C++ + Python 产物，不改变依赖 pin）。
4. **Durability::TRANSIENT_LOCAL 的范围**：03 §2.2 允许显式 TRANSIENT_LOCAL 但要求完整 history/resource 资格；是否作为 V1 必须交付项继续保留，或明确限定/移除，需要用户决定（不擅自改变 01 MD-F06.2 的范围）。

## 7. 验证记录

- 本轮修改后执行只读核对：01/05 需求集合一致（25 条）；05 49 个任务唯一、DAG 无环、全被矩阵引用；矩阵所有 R-01..12、case、Gate、task 引用可解析；03/04 case 定义（含 LIFE-01..04、WIRE-01、SVC-13）齐全；章节引用/相对链接/代码围栏/格式残留检查通过。
- 命名与边界核对：规范文档不再含 Mini DCL 旧代码命名标识（05 历史 EV-21 证据文件名除外）；公共头设计条款无 `eprosima`/`Fast DDS`/`Fast CDR` 类型暴露；04 默认 `LANGUAGES CXX;PYTHON` / CLI `--language` 两者；01/02/03/04/05 命名与接口一致。
- 本轮仅修改 `docs/` 文档，不修改源码或构建产物；不新增资格 PASS 记录。
- 后续关闭条件：逐项处理 §4 中 OPEN/PARTIAL 行，按 05 §4.3/§8 执行独立复核；本文件只记录审查发现，不替代 DC-07 结论。
