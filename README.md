# DCL

DDS Client Libraries — 基于 Fast DDS 的轻量级 C++ / Python 通信库，提供语言无关的通信运行时及符合各语言习惯的客户端接口。

项目处于开发阶段，目标支持 Topic、Service、Action、Graph、Clock/Timer、QoS、Parameter、WaitSet，以及明确的动态类型与通用数据能力。目标兼容 ROS 2 Humble / Fast DDS 2.6.x 和 Jazzy / Fast DDS 2.14.x；具体支持范围以正式工程验证为准。

## 模块

| 模块 | 职责 |
| --- | --- |
| DMW | C++17 通信运行时、协议状态与资源管理 |
| DCLCPP | C++ 客户端库 |
| DCLPY | Python 客户端库及 native binding |
| DCL Tool | 独立命令行工具，通过公开 Client API 使用通信能力 |

## 设计与开发

- [DCL 正式设计](https://app.notion.com/p/41cda2b2a80f81e69befd347f7ade4f3)
- [开发实施计划](https://app.notion.com/p/426da2b2a80f815a898adf193c167fa6)
- [项目状态与验证证据](https://app.notion.com/p/41cda2b2a80f81318a3ce1995f1c3ec9)

## 构建与测试

仓库提供 Ubuntu 22.04 / Humble 与 Ubuntu 24.04 / Jazzy 的 Docker 开发环境。当前 wrapper 构建、测试 DMW：

```bash
./docker/humble.sh build
./docker/humble.sh test
./docker/jazzy.sh build
./docker/jazzy.sh test
```

独立互操作验证使用 `integration-test`。环境、依赖与其他操作见 [Docker 开发与兼容性验证环境](docs/docker.md)。

## License

见 [LICENSE](LICENSE)。
