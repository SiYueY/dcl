# DCL

DDS Client Libraries — 基于 Fast DDS 的轻量级 C++17 / Python 通信库与命令行工具，提供语言无关的通信运行时（DMW）及符合各语言习惯的公开客户端接口。

现行设计基线为 DI-V1-R2：Topic、Service、Action、Graph、Clock/Timer、QoS、Parameter、WaitSet 和 Event 等 Typed Core，配合已安装 Provider 的类型查询与 CDR 序列化。C++ 提供编译期 Typed API；Python 支持按名称发现和选择已安装 Provider。Tool 通过公开 Python API 使用 Provider，并使用官方 MCAP SDK。

当前为工程实施候选。已通过的定向测试与未资格环境分别记录在 [项目状态](https://app.notion.com/p/41cda2b2a80f81318a3ce1995f1c3ec9) 和 [发布资格报告](docs/RELEASE_QUALIFICATION.md)；不继承历史受控 SDK 的发布资格。

## 模块

| 模块 | 目录 | 职责 |
| --- | --- | --- |
| **DMW** | `dmw/` | C++17 通信运行时（`dmw::dmw`, `libdmw.so.1.0.0`）、协议状态机、真实 native registration、Graph identity 和 owned CDR 资源边界 |
| **DCLCPP** | `dclcpp/` | 零 Fast DDS / Fast CDR / `rclcpp` 泄露的 C++17 客户端库（`dclcpp::dclcpp`, `libdclcpp.so.1.0.0`，25 个公开头文件 + 2 个 `private/` 桥接头文件 = 27 个安装头文件）+ 7 个官方 ROSIDL C++ Provider（`dclcpp::*_dcl`），提供类型安全 Topic/Service/Action/Remote Parameter/Executor/Future 与扩展门面 |
| **DCLPY** | `dclpy/` | CPython 客户端库（`dclpy 1.0.0` + 18 个 `.pyi` 文件 + 7 个标准 ROSIDL Provider 包），严格对齐冻结的 157 个公开导出、Executor、远程参数与 Provider CDR |
| **DCL Tool** | `dcltool/` | 严格仅依赖 `dclpy` 公开 API 的官方 `dcl` CLI（`node` / `topic` / `service` / `action` / `param` / `interface` / `doctor` / `record` / `replay`） |

## 权威设计与交付文档

- [DCL 正式设计（Notion Authority）](https://app.notion.com/p/41cda2b2a80f81e69befd347f7ade4f3)
- [01 · DCL 正式开发实施计划](https://app.notion.com/p/426da2b2a80f815a898adf193c167fa6)
- [00 · 开发实施计划与项目状态](https://app.notion.com/p/41cda2b2a80f81318a3ce1995f1c3ec9)
- [发布资格与一致性评审报告](docs/RELEASE_QUALIFICATION.md)
- [Docker 开发与兼容性验证环境](docs/docker.md)

## 公开 API 快速示例

### C++17 (`dclcpp::dclcpp` + `dclcpp::std_msgs_dcl`)

```cpp
#include <dclcpp/dclcpp.hpp>
#include <std_msgs_dcl/msg/string.hpp>

dclcpp::ContextOptions opts{};
opts.runtime.domain_id = 0;
opts.runtime.runtime_mode = dclcpp::RuntimeMode::ROS2;
auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
auto node = dclcpp::value_or_throw(ctx->create_node("example_cpp_node"));
auto pub = dclcpp::value_or_throw(node->create_publisher<std_msgs::msg::String>("/chatter", 10));
auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
dclcpp::value_or_throw(exec->add_node(node));
```

### Python (`dclpy`)

```python
import dclpy
from std_msgs_dclpy.msg import String

with dclpy.Context(domain_id=0, runtime_mode=dclpy.RuntimeMode.ROS2) as ctx:
    node = ctx.create_node("example_py_node")
    pub = node.create_publisher(String, "/chatter", dclpy.Qos.keep_last(10))
    pub.publish(String(data="hello dcl"))
    pub.close()
```

### CLI (`dcl`)

```bash
python3 -m dcl_cli --help
python3 -m dcl_cli --output json doctor
python3 -m dcl_cli interface list
python3 -m dcl_cli topic echo /chatter --count 5
python3 -m dcl_cli record /chatter --output capture.mcap --duration 10
python3 -m dcl_cli replay capture.mcap --rate 1.0 [--transient-local] [--best-effort] [--depth 10]
```

## 构建与测试

### 1. DMW 单层快速开发脚本（仅构建/测试 `dmw/`）

```bash
./docker/humble.sh build
./docker/humble.sh test
./docker/jazzy.sh build
./docker/jazzy.sh test
```

DMW 的 ROS metadata 布局在构建时显式选择：`-DDMW_ROS_PROFILE=humble`
使用 24 字节 GID，`jazzy` 使用 16 字节；默认 `none` 仅允许 DDS runtime，
创建 ROS2 Context 返回 `Unsupported`。布局独立于 Fast DDS 版本，旧 GID override 已移除。
安装包通过 `dmw_ROS_PROFILE` 提供所选 profile。Fast DDS 与 Fast CDR 必须来自匹配的官方 SDK，
当前依赖检查接受 2.6 系列起并检查公开 factory API；实际支持范围以资格报告的运行证据为准。

显式 XML profile 按文件内容快照加载，digest 记录到 `effective_deployment()`。
官方 factory 解析 native QoS，DCL options 覆盖 profile，最后应用强制兼容约束。
DCL 串行自己的 load/query：同名同 digest 可复用，同名不同 digest 或已可观察的外部同名 profile 拒绝。
加载失败可能留下 native 全局副作用，相关名称不重试。进程内应使用不冲突的 profile 名和 transport descriptor ID，
并避免其他库并发修改相同 native 配置；DCL 不提供全局隔离或 rollback。未指定 profile 时不主动加载用户文件。

### 2. 官方 SDK 核心回归验证

使用普通 ROS 2 Humble / Jazzy Docker 开发环境，不再构建或安装定制 Fast DDS SDK：

```bash
./scripts/verify_contract_closure.sh --distro humble
./scripts/verify_contract_closure.sh --distro jazzy
```

当前为 DI 整改阶段；原版 SDK 定向回归不等于完整发布资格。详见 [docs/RELEASE_QUALIFICATION.md](docs/RELEASE_QUALIFICATION.md)。

## License

见 [LICENSE](LICENSE)。
