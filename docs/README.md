# DCL 文档

DCL（DDS Client Library）是轻量静态类型 DDS 客户端库：在目标 ROS 2 Humble 自带 Fast DDS 上提供 Topic 与 Server/Client（不固定 Fast DDS 相关库版本，D-24）。当前 V1 聚焦 C++ 组件 `dclcpp`（C++17 API）；类型由外部官方工具链生成：`rosidl translate`/`rosidl_adapter` 将 ROS 2 `.msg`/`.srv` 转为 OMG IDL，`fastddsgen -typeros2` 生成 stock C++ 与 `*PubSubType`，应用直接把生成的 `*PubSubType` 作为 DCL 模板参数使用（D-26）。`tools/ros2/convert_ros.py` 仅提供官方工具薄封装；核心 `dclpy` Python 绑定/facade 已实现；完整 `dcl-idl` 生成器/Python 自动类型生成仍 deferred/out of V1 scope。DCL runtime 不依赖 ROS 2 runtime/名称解析/Graph，与 ROS 2 Humble peer 通过匹配的 DDS 名称、类型和 QoS 互通。

## 文档入口

| 文档 | 定位 |
| --- | --- |
| [dcl.md](dcl.md) | **DCL 唯一设计 Authority**：需求与范围、系统架构、公共 API 与 QoS、通信与执行运行时、生命周期/错误/Python 边界、IDL 生成与绑定、构建安装与工程质量、验证与治理，以及测试用例、需求追踪/任务表与历史证据三个附录 |
| [engineering-readiness-review.md](engineering-readiness-review.md) | 工程开发就绪度审查记录与 ER 问题台账；保留历史编号与证据，不是设计 Authority，也不改变任何资格状态 |
| [ros2-msg-srv.md](ros2-msg-srv.md) | ROS 2 `.msg`/`.srv` → IDL → stock C++ → DCL 直接使用的官方工具步骤、极简封装用法与限制 |
| [../examples/ros2/README.md](../examples/ros2/README.md) | 可编译运行的 ROS 2 消息包 `dcl_example_interfaces` 与 DCL talker/listener、AddTwoInts server/client 示例 |
| [development-plan.md](development-plan.md) | 实现阶段详细开发计划（IM 任务路线、代码质量/规范、开发期必要测试与最终全面验证策略、协作与触发决策规则）；不是设计 Authority |
| [release.md](release.md) | CPack 发布压缩包、SHA256 校验、第三方 CMake 集成与 Python 3.10/3.12 分包构建指南 |
| [test-report.md](test-report.md) | 2026-12-27 完整测试报告：C++/Python 功能与并发、ASan/UBSan/TSan、C++↔Python 互通、CPack 发布包验证与已知限制 |

阅读建议：先看 `dcl.md` 文档头的术语表、第 1 章产品范围与第 2 章架构边界，再按实现需要阅读第 3–6 章技术合同；§3 开头的“保证与非保证速查”和 §3.4 的最小端到端快速路径最接近首次使用；§6 与 `ros2-msg-srv.md` 为 ROS 2 msg/srv 官方工具转换与直接使用生成 C++；构建与发布约束见第 7 章（§7.4 ABI/版本、§7.5 测试缝）；测试 Gate、性能候选预算、风险台账、D-01..D-25 与 Pre-DC-07 PC-01..PC-09 收口证据（C.6–C.12）、DC-07 准入见第 8 章及附录 A–C。

## 当前状态与基线

- 设计版本：**MD-V1-R3 工程设计候选（未冻结）**。
- 当前状态：DC-05 设计级收口完成（限定探针/原型）；R-01～09、R-11～13 已完成设计级收口并按用户批准 D-23 映射实现阶段 Gate/IM 任务；R-10 在授权直连双物理机/domain75/原型对象上限定 PASS；PC-01..PC-09 收口记录见 `dcl.md` C.6–C.12（含生成器/桥接/转换器、运行时、SDK/ABI/性能与 DC-07 预检清单/缺口报告）。R2 预检 REJECTED 保留为历史记录；DC-07 独立设计基线审查仍 NOT STARTED，预检证据包已备但独立 reviewer 尚未签署，不能由文档宣称 DC-07 PASS。生产代码实施未获批准，IM-01 未启动。
- 依赖基线（D-24；D-20 安装模式保留）：不再固定 Fast DDS/Fast CDR/foonathan 版本，使用目标 **ROS 2 Humble 自带系统库**（当前主机实测 Fast DDS 2.6.10 / Fast CDR 1.0.24 / foonathan-memory-vendor 1.2.0 仅作环境记录；构建/运行记录实际包版本、库路径/SONAME/SHA256/ABI；不保证跨 Humble 版本适配）；**Fast DDS-Gen 版本也不固定**（使用环境可用的官方 jar，构建时记录版本/SHA256 并验证 parser/AST/生成兼容性，不兼容 fail closed）；Install tree + 外部 SDK（外部 SDK = 目标 Humble 系统库，不捆绑 DDS SDK，仅使用 DDS 库/头文件、不链接 `rclcpp`/`rmw`/`rosidl`/`rcl`）；Ubuntu 22.04 amd64 / GCC 11.4 / CMake 3.22、Python 3.10 + pybind11 2.9.1-2、OpenJDK 生成端、ROS 2 Humble wire-only（msg/srv 仅 build-time 转换）。D-19 的 pinned 2.6.9+1.0.28 / Gen 2.1.3 记录仅作历史/环境限定证据（PC-05..PC-08），目标 Humble 环境重验归 IM 门禁。性能采用用户确认的相对候选预算（D-21，正式 Q-08/IM-09-04 实测），排期按 1 FTE 假设（D-22，基础 191 pd ≈ 38.2 周，含 20% 储备约 46 周）。
- 代码命名：C++ `dclcpp`（namespace、`include/dclcpp/`、CMake 目标 `dclcpp::dclcpp`）；类型来自官方 `rosidl_adapter` + `fastddsgen -typeros2`，由 `tools/ros2/convert_ros.py` 薄封装；核心 `dclpy` 绑定已实现；完整 `dcl-idl`/`dclcpp_generate_types` 与自动 Python 类型生成仍 deferred（D-26）。
- 边界约束：DCL 公共 C++ 头文件（`include/dclcpp/`）零 Fast DDS/Fast CDR include 或类型暴露；官方 Fast DDS-Gen 生成的 stock C++ 头属于应用构建输入，可直接包含 Fast DDS/Fast CDR 并由应用链接目标 SDK；生成 `*PubSubType` 直接作为 DCL 模板参数，无需 DCL 胶水/TypeTraits（D-26）。
- 已确认设计决策（见 `dcl.md` §8.4）：D-01..D-03 为命名/公共头/双语言决策；D-04 域优先级使用 optional；D-05 `TransientLocal` 为条件支持（`TOP-08` 资格未通过前不标 PASS）；D-06 生成 C++ umbrella+scoped header 与 Python scoped 导入；D-07 项目名 DCL、C++ `dclcpp`（`dclcpp::dclcpp`）/Python `dclpy`、只保留 dclcpp/dclpy 组件；D-08 显式 DDS 名称与 `Publisher`/`Subscriber`、`Client`/`Server`、`ResponseFuture` 命名；D-09 `FastDdsFailure`/`fastdds_code`；D-10 内部控制块精简；D-11 `ResponseFuture<R>` 为最终异步句柄命名；D-12 公共接口改用直接查询，`spin_once` 返回 `void`；D-13 公共限制不再使用 `Limit<T>`：QoS 使用直接 `max_*` 字段，Client::Options 使用 `pending`/`default_timeout` 直接字段；D-14 内部按职责使用 `dclcpp::bridge`、`src/runtime/`、`src/fastdds/`、D-15 ROS 2 wire-first 与 build-time `.msg`/`.srv`→IDL 转换（runtime 仅 IDL）；D-16 QoS 限制字段默认 0 表示未配置/默认解析，Client::Options 使用默认 64/1s；D-17 clean public value class + 私有 stock Gen 适配器与 `MessageType` ABI；D-18 `Executor::is_stopped()` 查询；D-19 历史依赖 pin（Fast DDS 2.6.9 + Fast CDR 1.0.28 等，版本 pin 部分已被 D-24 取代）；D-20 Install tree + 外部 SDK（外部 SDK = 目标 ROS 2 Humble 系统库）；D-21 相对性能候选预算；D-22 1 FTE 排期假设与 52 任务 owner/估算/关键路径；D-23 设计级收口后的残余验证映射实现阶段 Gate/IM 门禁；D-24 不固定 Fast DDS/Fast CDR/foonathan 与 Fast DDS-Gen 版本，改用目标 ROS 2 Humble 自带库/环境 Gen 并记录实际版本/指纹（历史 pinned 证据仅作环境限定，目标环境重验归 IM 门禁；不降低正式实现、安装、G-PERF 与独立 DC-07 要求）；D-25 冻结 V1 repo `mini` 分支、版本 0.1.0/SONAME `.so.0`、CycloneDX 1.5 JSON SBOM 与发布 scope；D-26 调整 V1 类型接入：移除完整 `dcl-idl`/clean/Python 生成器，改为官方工具步骤 + 极简封装 + 直接消费生成 `*PubSubType`。
