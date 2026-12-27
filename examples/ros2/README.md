# ROS 2 消息包与 DCL C++ 示例

本示例参考 ROS 2 Humble 官方示例：

- `example_interfaces` 的 `.msg`/`.srv` 组织方式；
- `examples_rclcpp_minimal_publisher` / `examples_rclcpp_minimal_subscriber` 的 talker/listener；
- `examples_rclcpp_minimal_service` / `examples_rclcpp_minimal_client` 的 AddTwoInts 服务。

示例包含一个自定义 ROS 2 接口包 `dcl_example_interfaces`，以及直接使用 DCL 的 C++ 程序：

```text
examples/ros2/
  interfaces/dcl_example_interfaces/
    package.xml
    CMakeLists.txt
    msg/HelloWorld.msg
    srv/AddTwoInts.srv
  cpp/
    CMakeLists.txt
    talker.cpp
    listener.cpp
    add_two_ints_server.cpp
    add_two_ints_client.cpp
```

类型生成流程使用官方工具，不生成任何 DCL 胶水文件：

```text
dcl_example_interfaces/msg/HelloWorld.msg
dcl_example_interfaces/srv/AddTwoInts.srv
    -- rosidl translate -->
IDL
    -- fastddsgen -typeros2 -->
HelloWorld.h + HelloWorldPubSubTypes.h
AddTwoInts.h + AddTwoIntsPubSubTypes.h
    -- 直接作为 DCL 模板参数 -->
create_publisher<dcl_example_interfaces::msg::HelloWorldPubSubType>
create_server<AddTwoInts_RequestPubSubType, AddTwoInts_ResponsePubSubType>
```

## 1. 前置条件

- CMake 3.22+、C++17 编译器；
- 已安装的 DCL `dclcpp`（见下方安装步骤）；
- ROS 2 Humble 环境（仅用于类型生成）：
  - `/opt/ros/humble/bin/rosidl`（`rosidl_adapter`）；
- OpenJDK/JRE 11+；
- 环境提供的官方 `fastddsgen.jar`；
- 用于编译生成类型的目标系统 Fast DDS / Fast CDR 开发库（默认 `/opt/ros/humble`）。

## 2. 安装 DCL 并构建示例

在仓库根目录：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DDCLCPP_BUILD_TESTS=OFF
cmake --build build -j
cmake --install build --prefix /tmp/dcl-install
```

然后构建示例：

```bash
source /opt/ros/humble/setup.bash

cmake -S examples/ros2/cpp -B build/examples/ros2 \
  -DCMAKE_PREFIX_PATH=/tmp/dcl-install \
  -DDCL_ROS_PREFIX=/opt/ros/humble \
  -DDCL_FASTDDSGEN_JAR=/path/to/fastddsgen.jar

cmake --build build/examples/ros2 -j
```

构建时会自动调用 `tools/ros2/convert_ros.py`，依次执行：

```text
rosidl translate dcl_example_interfaces ... --to idl
java -jar fastddsgen.jar -replace -typeros2 ...
```

生成文件位于 `build/examples/ros2/generated/{idl,cpp}/dcl_example_interfaces/...`。应用代码直接 include 生成的 `HelloWorldPubSubTypes.h` / `AddTwoIntsPubSubTypes.h`，不需要 `TypeTraits` 或 DCL 专用胶水文件。

## 3. 运行 Topic 示例（talker / listener）

在两个终端中，或让 listener 后台运行：

```bash
# 终端 1：订阅者
./build/examples/ros2/listener 5

# 终端 2：发布者
./build/examples/ros2/talker 5
```

预期 listener 输出类似：

```text
I heard: 'Hello World' 0
I heard: 'Hello World' 1
...
```

`listener` 带参数 `5` 表示收到 5 条消息后退出；不带参数则持续运行，直到 Ctrl-C。`talker` 默认发布 5 条，也支持传入次数。

Topic 名称使用显式 DDS 名称 `rt/dcl_example_topic`，与 ROS 2 节点中的逻辑 topic 名称 `dcl_example_topic` 对应；DCL 不会自动添加 `rt/` 前缀。QoS 为 `reliable + volatile + keep_last(10)`，与 ROS 2 默认 Topic QoS 兼容。

## 4. 运行 Service 示例（AddTwoInts）

```bash
# 终端 1：服务端，处理 1 个请求后退出（不传参数则持续运行）
./build/examples/ros2/add_two_ints_server 1

# 终端 2：客户端
./build/examples/ros2/add_two_ints_client 20 22
```

预期客户端输出：

```text
Result: 20 + 22 = 42
```

Service 的 DDS topic 名称为 `rq/add_two_intsRequest` 和 `rr/add_two_intsReply`，与 ROS 2 服务 `add_two_ints` 的 Fast DDS 命名约定对应；类型为：

```text
dcl_example_interfaces::srv::dds_::AddTwoInts_Request_
dcl_example_interfaces::srv::dds_::AddTwoInts_Response_
```

## 5. 与 ROS 2 Humble peer 互通注意事项

- 运行程序的进程必须使用相同 domain（示例默认 `domain_id = 0`，可通过代码中的 `Context::Options.domain_id` 修改；ROS 2 peer 对应 `ROS_DOMAIN_ID=0`）；
- DDS topic/service 名称需匹配：ROS 2 的 topic `dcl_example_topic` 对应 DDS `rt/dcl_example_topic`；service 名称按 `rq/...Request` / `rr/...Reply` 对应；
- QoS 需兼容，示例使用 reliable + volatile + keep_last(10)；
- DCL 不发布 ROS Graph 信息，`ros2 topic list` 等工具不保证能发现 DCL endpoint，但相同 type name/CDR/QoS 下 wire 通信可互通；
- 生成的 `dcl_example_interfaces::msg::dds_::HelloWorld_` 等 DDS type name 由 `fastddsgen -typeros2` 提供，必须与 ROS 2 peer 的 type name 一致。

## 6. 示例范围

- 当前只演示 C++ DCL 路径；
- 不包含 `dcl-idl` 生成器、自动 Python 类型生成或绑定；
- `.action` 不支持；示例仅使用 `.msg` 和 `.srv`。
