# DCL

DDS Client Libraries — 基于 Fast DDS 的轻量级 C++17 / Python 通信库与命令行工具，提供语言无关的通信运行时（DMW）及符合各语言习惯的公开客户端接口。

支持 Topic、Service、Action、Graph、Clock/Timer、QoS、Parameter、WaitSet、RuntimeType / Generic Data、TypeArchive Format 1.0、Observability 统计门面与 MCAP 0.1 / G-MCAP 录制回放；已在 **Ubuntu 22.04 / ROS 2 Humble / 受控 Fast DDS 2.6.12** 与 **Ubuntu 24.04 / ROS 2 Jazzy / 受控 Fast DDS 2.14.7** 双构建线完成全量实现、跨容器 UDPv4 四组合互操作及 Sanitizer 资格验证。

## 模块

| 模块 | 目录 | 职责 |
| --- | --- | --- |
| **DMW** | `dmw/` | C++17 通信运行时（`dmw::dmw`, `libdmw.so.1.0.0`）、协议状态机、TypeRegistry、TypeArchive、Observability 与原生资源安全边界 |
| **DCLCPP** | `dclcpp/` | 零 Fast DDS / `rclcpp` 泄露的 C++17 客户端库（`dclcpp::dclcpp`, `libdclcpp.so.1.0.0`），提供类型安全 Topic/Service/Action/Executor/Future 与扩展门面 |
| **DCLPY** | `dclpy/` | CPython 3.10–3.12 客户端库（`_dclpy` + 7 个标准 ROSIDL V1 ABI Provider 包），提供 `SingleThreadedExecutor`、`AsyncIOExecutor`、`AsyncParametersClient` 与公开 CDR / Generic 扩展门面 |
| **DCL Tool** | `dcltool/` | 严格仅依赖 `dclpy` 公开 API 的官方 `dcl` CLI（`node` / `topic` / `service` / `action` / `param` / `interface` / `doctor` / `record` / `replay`） |

## 权威设计与交付文档

- [DCL 正式设计（Notion Authority）](https://app.notion.com/p/41cda2b2a80f81e69befd347f7ade4f3)
- [01 · DCL 正式开发实施计划](https://app.notion.com/p/426da2b2a80f815a898adf193c167fa6)
- [00 · 开发实施计划与项目状态](https://app.notion.com/p/41cda2b2a80f81318a3ce1995f1c3ec9)
- [发布资格与一致性评审报告](docs/RELEASE_QUALIFICATION.md)
- [Docker 开发与兼容性验证环境](docs/docker.md)

## 公开 API 快速示例

### C++17 (`dclcpp::dclcpp`)

```cpp
#include <dclcpp/dclcpp.hpp>

dclcpp::ContextOptions opts{};
opts.runtime.domain_id = 0;
opts.runtime.runtime_mode = dclcpp::RuntimeMode::ROS2;
auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
auto node = dclcpp::value_or_throw(ctx->create_node("example_cpp_node"));
auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
dclcpp::value_or_throw(exec->add_node(node));
```

### Python (`dclpy`)

```python
import dclpy
from std_msgs_dclpy.msg import String

ctx = dclpy.Context(domain_id=0, runtime_mode=dclpy.RuntimeMode.ROS2)
node = dclpy.Node("example_py_node", context=ctx)
pub = node.create_publisher(String, "/chatter", dclpy.QoSProfile(depth=10))
pub.publish(String(data="hello dcl"))
pub.close()
node.close()
ctx.shutdown(timeout=5.0)
```

### CLI (`dcl`)

```bash
python3 -m dcl_cli --help
python3 -m dcl_cli --output json doctor
python3 -m dcl_cli interface list
python3 -m dcl_cli topic echo /chatter --count 5
python3 -m dcl_cli record /chatter --output capture.mcap --duration 10
python3 -m dcl_cli replay capture.mcap --rate 1.0
```

## 构建与测试

仓库提供 Ubuntu 22.04 / Humble 与 Ubuntu 24.04 / Jazzy 的 Docker 开发环境：

```bash
./docker/humble.sh build
./docker/humble.sh test
./docker/jazzy.sh build
./docker/jazzy.sh test
```

完整四层组件（DMW / DCLCPP / DCLPY / DCL Tool）在受控 SDK 下的精确构建、安装与验证清单见 [docs/RELEASE_QUALIFICATION.md](docs/RELEASE_QUALIFICATION.md)。

## License

见 [LICENSE](LICENSE)。
