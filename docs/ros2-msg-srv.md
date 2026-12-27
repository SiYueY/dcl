# ROS 2 `.msg` / `.srv` → 使用 DCL

DCL 运行时不解析 ROS 2 `.msg` / `.srv`。类型来源使用官方工具链完成：

```text
ROS 2 .msg/.srv
    -- rosidl translate (官方 ROS 2 工具) -->
OMG IDL
    -- java -jar fastddsgen.jar -typeros2 (官方 Fast DDS-Gen) -->
stock C++ 类型与 PubSubType
    -- 应用直接包含并交给 DCL 模板参数使用 -->
DCL Publisher / Subscriber / Client / Server
```

不需要生成任何 DCL 胶水头/源文件，也不需要手写 `TypeTraits` 或 `MessageType` 工厂。Fast DDS-Gen 生成的 `*PubSubType` 类直接作为 DCL 模板参数；生成的数据类直接作为消息类型。

完整可运行的 ROS 2 消息包与 DCL C++ 示例见 [`examples/ros2/README.md`](../examples/ros2/README.md)（包含 `dcl_example_interfaces` 的 `.msg`/`.srv`、talker/listener、AddTwoInts server/client）。

## 1. 前置条件

- Linux，C++17 编译器；
- ROS 2 Humble 环境（仅用于生成阶段）：
  - `rosidl` / `rosidl translate`（`rosidl_adapter`）；
  - 如果使用依赖包，准备好对应 `.msg`/`.srv` 源或 ROS 2 安装中的接口定义；
- OpenJDK/JRE 11+（仅用于运行 Fast DDS-Gen）；
- 环境提供的官方 `fastddsgen.jar`；
- 编译生成代码所需的 Fast DDS / Fast CDR 头文件与库：DCL 安装包已在 `include/dclcpp/thirdparty/` 与 `lib/dclcpp/thirdparty/` 携带这些副本，并通过 `dclcpp::dclcpp` 自动导出；
- DCL `dclcpp` 已安装或处于构建树中。

DCL runtime 本身不依赖 ROS 2；生成阶段需要 ROS 2 官方工具和 Java。

## 2. 使用极简脚本转换（推荐）

```bash
source /opt/ros/humble/setup.bash

python3 tools/ros2/convert_ros.py \
  --include-dir /path/to/ros2_ws/src \
  --msg my_pkg/msg/Sample.msg \
  --srv my_pkg/srv/Sample.srv \
  --idl-out build/generated/idl \
  --cpp-out build/generated/cpp \
  --fastddsgen-jar /path/to/fastddsgen.jar
```

脚本只调用外部官方工具：

1. `rosidl translate` 将 `.msg/.srv` 转成 OMG IDL；
2. `java -jar fastddsgen.jar -replace -typeros2` 将 IDL 转成 stock C++ 类型和 `PubSubType`。

输出布局：

```text
build/generated/
  idl/
    my_pkg/msg/Sample.idl
    my_pkg/srv/Sample.idl
  cpp/
    my_pkg/msg/Sample.h
    my_pkg/msg/Sample.cxx
    my_pkg/msg/SamplePubSubTypes.h
    my_pkg/msg/SamplePubSubTypes.cxx
    my_pkg/srv/Sample.h
    my_pkg/srv/Sample.cxx
    my_pkg/srv/SamplePubSubTypes.h
    my_pkg/srv/SamplePubSubTypes.cxx
```

工具路径也可以使用环境变量：

```bash
export DCL_ROSIDL=/opt/ros/humble/bin/rosidl
export DCL_FASTDDSGEN_JAR=/path/to/fastddsgen.jar
export JAVA_HOME=/usr/lib/jvm/java-11-openjdk-amd64
```

跨 package 或嵌套消息：把被引用的 `.msg`/`.srv` 也通过 `--msg` / `--srv` 传给脚本，或用 `--include-dir` 提供其源文件；脚本只保留显式输入对应的生成文件。`--dry-run` 可以只打印实际会执行的命令。

## 3. 手工执行官方命令

如果不想使用脚本，直接执行官方工具即可。

### 3.1 `.msg/.srv → IDL`

```bash
source /opt/ros/humble/setup.bash

rosidl translate my_pkg \
  src:my_pkg/msg/Sample.msg \
  --to idl \
  --from msg \
  -I src \
  -o build/generated/idl

rosidl translate my_pkg \
  src:my_pkg/srv/Sample.srv \
  --to idl \
  --from srv \
  -I src \
  -o build/generated/idl
```

### 3.2 IDL → C++

```bash
java -jar /path/to/fastddsgen.jar \
  -replace \
  -typeros2 \
  -d /tmp/sample_gen \
  -I build/generated/idl \
  build/generated/idl/my_pkg/msg/Sample.idl
```

`-typeros2` 必须保留，它使生成的 `TopicDataType` 使用 ROS 2 兼容的 DDS type name：

```text
my_pkg::msg::dds_::Sample_
my_pkg::srv::dds_::Sample_Request_
my_pkg::srv::dds_::Sample_Response_
```

将生成的 `Sample.h/.cxx`、`SamplePubSubTypes.h/.cxx` 放到应用构建目录的 `my_pkg/msg/` 和 `my_pkg/srv/` 下。生成头依赖 Fast DDS/Fast CDR，属于应用构建产物，不是 DCL 公共头。

## 4. 直接使用 DCL 发布/订阅

DCL 模板参数是生成的 `PubSubType` 类；消息类型通过 `PubSubType::type` 取得。

```cpp
#include <dclcpp/dclcpp.hpp>
#include <my_pkg/msg/Sample.h>
#include <my_pkg/msg/SamplePubSubTypes.h>

int main() {
    dclcpp::Context::Options options;
    options.domain_id = 42;  // 与 ROS_DOMAIN_ID 一致
    dclcpp::Context ctx(options);
    auto node = ctx.create_node("sample_node");

    const auto qos = dclcpp::QoS::reliable(10);

    auto pub = node->create_publisher<my_pkg::msg::SamplePubSubType>(
        "rt/sample", qos);

    auto sub = node->create_subscriber<my_pkg::msg::SamplePubSubType>(
        "rt/sample", qos,
        [](const my_pkg::msg::Sample& msg) {
            // 处理消息
        });

    dclcpp::Executor executor(ctx);
    executor.add_node(node);

    my_pkg::msg::Sample msg;
    msg.value() = 42;
    pub->publish(msg);

    for (int i = 0; i < 100; ++i) {
        executor.spin_once(std::chrono::milliseconds(10));
    }

    executor.close();
    sub->close();
    pub->close();
    node->close();
    ctx.shutdown();
}
```

关键点：

- 数据类 `my_pkg::msg::Sample` 直接使用 Fast DDS-Gen 生成的类；
- 不需要 `dclcpp::TypeTraits`、`dclcpp::MessageType` 或任何 DCL 胶水文件；
- DCL runtime 从实际 `TopicDataType` 获取 wire type name，并自动计算本地类型一致性指纹；
- Subscriber 默认为 callback 模式，回调由 `Executor` 驱动；也可使用 `create_subscriber<T>(name, qos)` 创建 polling Subscriber，再由应用线程调用 `subscribe(Message&, timeout=0)` 主动读取，不需要 `Executor`；只发布时不需要 `Executor`（若配置 QoS event callback，则需要 Executor spin 分发）；
- 匹配/QoS 查询采用 ROS2 风格接口：`get_subscriber_count()`/`get_publisher_count()`、`get_qos()`、`get_topic_name()`；
- 所有 DDS topic 名称由应用显式传入，DCL 不自动添加 `rt/` 前缀；与 ROS 2 Humble peer 互通时需匹配 peer 的 topic 名称与 QoS。

## 5. `.srv`：Client / Server

`Sample.srv` 生成两个 `PubSubType`：`Sample_RequestPubSubType` 和 `Sample_ResponsePubSubType`。DCL `Client` / `Server` 直接接受这两个类型参数：

```cpp
#include <dclcpp/dclcpp.hpp>
#include <my_pkg/srv/Sample.h>
#include <my_pkg/srv/SamplePubSubTypes.h>

using RequestType = my_pkg::srv::Sample_RequestPubSubType;
using ResponseType = my_pkg::srv::Sample_ResponsePubSubType;

auto server = server_node->create_server<RequestType, ResponseType>(
    "rq/sampleRequest", "rr/sampleReply",
    [](const my_pkg::srv::Sample_Request& req) {
        my_pkg::srv::Sample_Response resp;
        resp.sum() = req.a() + req.b();
        return resp;
    });

auto client = client_node->create_client<RequestType, ResponseType>(
    "rq/sampleRequest", "rr/sampleReply");

client->wait_for_service(std::chrono::milliseconds(100));

my_pkg::srv::Sample_Request req;
req.a() = 20;
req.b() = 22;
auto future = client->async_send_request(req);

// 通过 Executor 推进后：
auto response = future.get();
// response.sum() == 42
```

Service 的 request/response topic 名称同样由应用显式指定，通常按 ROS 2 约定使用匹配的 `rq/...` 和 `rr/...` 名称。

## 6. CMake 集成

DCL 公共头本身保持零 Fast DDS 类型暴露；安装包携带的 Fast DDS/Fast CDR 头文件和库通过 `dclcpp::dclcpp` target 自动传播，生成文件可直接编译链接，无需手工查找 ROS 2/Fast DDS 路径。

```cmake
find_package(dclcpp CONFIG REQUIRED)

# 生成的 C++ 目录结构：cpp-out/my_pkg/msg/...、cpp-out/my_pkg/srv/...
set(GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/generated/cpp")
set(GENERATED_SOURCES
  "${GENERATED_DIR}/my_pkg/msg/Sample.cxx"
  "${GENERATED_DIR}/my_pkg/msg/SamplePubSubTypes.cxx")

add_executable(sample_app
  main.cpp
  ${GENERATED_SOURCES})

target_include_directories(sample_app PRIVATE "${GENERATED_DIR}")
target_link_libraries(sample_app PRIVATE dclcpp::dclcpp)
```

可以先用 `tools/ros2/convert_ros.py` 生成，再把生成源文件加入目标；也可在 CMake 中用 `add_custom_command` 调用该脚本生成。

## 7. 限制

- 不支持 ROS 2 `.action`；仅支持 DCL 支持的 `.msg`/`.srv` 子集；
- DCL 不发布 ROS Graph 信息，不保证 `ros2 topic list` 等工具能发现 DCL endpoint；
- DCL 不自动拼接/改写 topic、service 或 type 名称；
- 生成头包含 Fast DDS/Fast CDR 依赖；DCL 安装包携带其头文件/共享库并通过 `dclcpp::dclcpp` 导出，DCL 公共头仍保持零 Fast DDS/Fast CDR 暴露；
- 不自动生成 Python 类型绑定（当前 V1 仅覆盖 C++ 路径）；
- 没有绑定 Java/Python/ROS 工具到 DCL 包内，生成阶段依赖环境中安装的官方工具。
