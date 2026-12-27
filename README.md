# DCL（DDS Client Library）

`mini` 分支的 DCL 设计文档（唯一 Authority）与项目概览：

- C++ 组件：`dclcpp`（CMake target `dclcpp::dclcpp`）
- Python 组件：`dclpy`（pybind11 扩展 `dclpy._dclpy` + Python facade），当前已覆盖核心 C++ runtime API，调用风格对齐 rclpy（`init/shutdown/spin/spin_once/spin_until_future_complete`、Node 直接构造、`call_async` Future、Service `(request, response)` callback）；按解释器分别构建，支持 CPython 3.10 与 3.12（分别对应 Ubuntu 22.04/24.04 默认 Python），自动 Python 类型生成 deferred/out of V1 scope（D-26）
- 构建开关：`DCLCPP_BUILD_PYTHON`（默认 `ON`；纯 C++ 构建可设为 `OFF`），绑定扩展链接共享 `dclcpp` 并安装为 Python 包 `dclpy`
- 运行时依赖打包：安装包同时携带 Fast DDS / Fast CDR 头文件与共享库（以及 tinyxml2 运行库）到 `include/dclcpp/thirdparty/` 和 `lib/dclcpp/thirdparty/`；`dclcpp::dclcpp` 自动导出这些 include 路径与链接库，使用 `find_package(dclcpp CONFIG REQUIRED)` 即可直接编译/链接生成的 `*PubSubType` 与 Fast DDS 程序，无需手动查找 ROS 2 SDK。运行时仍依赖系统 OpenSSL（`libssl3`/`libcrypto3`）、libstdc++ 和 glibc。
- 公共 API 约定：`ResponseFuture<R>` 为异步句柄；Publisher/Subscriber/Client/Server owning handle 采用 RAII ownership，作用域结束自动关闭，`close()` 为可选提前关闭（D-28）；`Subscriber` 支持 callback 模式与 polling 模式（`subscribe(Message& out, Duration timeout = 0)`，默认非阻塞），polling 模式不需要 `Executor`；`Executor::spin_once(timeout)` 返回 `void`，`Executor::is_stopped()` 查询 sticky stop；匹配/查询接口参考 ROS2：`get_subscriber_count()`/`get_publisher_count()`、`get_qos()`、`get_topic_name()`、`Client::service_is_ready()`；`QoS` 直接使用 `max_samples`/`max_instances`/`max_samples_per_instance`/`max_blocking_time` 字段（0 表示未配置/采用工程默认），`Context::Options` 为 `Context` 嵌套类型，`Limit<T>` 已移除；DCL 公共模板直接以 Fast DDS-Gen 生成的 `*PubSubType` 为模板参数（完整决策见 [docs/dcl.md](docs/dcl.md) §8.4 与 D-26）。
- ROS 2 互通：使用官方 `rosidl translate`/`rosidl_adapter` 将 `.msg`/`.srv` 转为 OMG IDL，再用官方 `fastddsgen -typeros2` 生成 stock C++ 类型；应用直接把生成的 `*PubSubType` 作为 DCL 模板参数，无需 DCL 胶水/TypeTraits。`tools/ros2/convert_ros.py` 只是官方工具薄封装；步骤见 [docs/ros2-msg-srv.md](docs/ros2-msg-srv.md)。DCL runtime 不依赖 ROS，不承诺 ROS Graph/CLI 可见，`.action` 不支持。
- 当前状态：MD-V1-R3 设计候选（未冻结）；PC-01..PC-09 设计级收口记录见 [docs/dcl.md](docs/dcl.md) C.6–C.12；R-01～09、R-11～13 设计级收口并按 D-23 映射实现阶段门禁，R-10 限定物理环境/原型对象 PASS；DC-07 独立审查未启动（预检证据清单/缺口报告已备，独立 reviewer 未签署）、生产开发/IM-01 未获批准。
- 依赖基线（D-24）：不再固定 Fast DDS/Fast CDR/foonathan 版本，使用目标 ROS 2 Humble 自带系统库；Fast DDS-Gen 版本也不固定（环境官方 Gen + 兼容性验证）；PC-05..PC-08 的 pinned SDK/Gen 2.1.3 证据仅作历史/环境限定，目标 Humble 环境重验归 IM 实现阶段门禁。V1 冻结基线（D-25）：repo `mini` 分支、版本 0.1.0/SONAME `.so.0`、CycloneDX 1.5 JSON SBOM、§6.8 生成合同与发布 scope；Gen jar 作为 IM-01/IM-03 前置。
- [设计文档 docs/dcl.md](docs/dcl.md)
- [ROS 2 msg/srv 转换与使用 docs/ros2-msg-srv.md](docs/ros2-msg-srv.md)
- [ROS 2 消息包与 DCL C++ 示例 examples/ros2/README.md](examples/ros2/README.md)
- [发布与第三方集成指南 docs/release.md](docs/release.md)：CPack `.tar.gz`/`.zip` 发布包、`find_package`/`add_subdirectory`/`FetchContent`、Python 3.10/3.12 分包说明
- [完整测试报告 docs/test-report.md](docs/test-report.md)：按领域拆分的 C++/Python 功能与并发测试、C++↔Python 互通、ASan/UBSan/TSan、CPack 发布包验证与已知限制
- Python 绑定源码位于 `python/bindings/`，Python facade 位于 `python/dclpy/`，测试按领域位于 `tests/unit/` 与 `tests/integration/`
- [文档索引 docs/README.md](docs/README.md)
