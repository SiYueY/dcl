# DCL 测试报告（2026-12-27）

本报告记录当前工作区基线（`mini` 分支，基于提交 `a4d68f5`，项目版本 `0.1.0`）执行的功能、并发、Sanitizer、Python 双版本与 CPack 发布包验证结果。本轮不涉及性能基准、物理双机、外部 ROS 2 wire 资格或 SBOM 验证。

## 1. 测试环境

| 项目 | 版本 / 路径 |
| --- | --- |
| 操作系统 | Ubuntu 22.04.5 LTS，Linux 6.8.0-149-generic x86_64 |
| 编译器 | g++ 11.4.0 |
| CMake | 3.22.1 |
| Fast DDS | 2.6.10（`/opt/ros/humble/lib/libfastrtps.so.2.6.10`） |
| Fast CDR | 1.0.24（`/opt/ros/humble/lib/libfastcdr.so.1.0.24`） |
| tinyxml2 | 9.0.0（系统库及发布包内捆绑副本） |
| Python 3.10 | CPython 3.10.12，pybind11 2.9.1（系统 `/usr/lib/cmake/pybind11`） |
| Python 3.12 | CPython 3.12.12，pybind11 3.1.0（满足 CMake 对 pybind11 >= 2.11 的要求） |
| 类型生成工具 | `rosidl`（`/opt/ros/humble/bin/rosidl`）与 `/opt/sw/3rdparty/fastdds/bin/fastddsgen.jar`（SHA-256 `a9d7185d9db1a174a0b0ddf08e456cbf071217f19a3ac916a7dfa01f2148342e`） |

## 2. 测试组织

C++ 与 Python 测试均按领域拆分：

| 领域 | C++ 测试 | Python 测试 |
| --- | --- | --- |
| 基础运行时 | `tests/unit/runtime_test.cpp` | — |
| QoS / Topic | `tests/unit/qos_topic_test.cpp` | `tests/unit/python_topic_test.py` |
| Service / Client | `tests/unit/service_test.cpp` | `tests/unit/python_service_test.py` |
| Executor / 生命周期 | `tests/unit/executor_lifecycle_test.cpp` | `tests/unit/python_executor_lifecycle_test.py` |
| 并发 | `tests/unit/concurrency_test.cpp` | `tests/unit/python_concurrency_test.py` |
| C++↔Python 互通 | `tests/integration/interop_helper.cpp` + `tests/integration/python_cpp_interop_test.py` | 同左（跨进程） |

公共测试支持位于 `tests/support/`（`test_support.hpp`、`alt_test_message.*` 等）；质量检查合并为单个 `dclcpp_quality_checks`，包含公共头零 Fast DDS/Fast CDR 扫描、公共头自包含编译与 `src/` 依赖边界检查。

## 3. 执行结果

| 构建 / 配置 | 测试范围 | 结果 |
| --- | --- | --- |
| Debug，Python 3.10 | CTest 全部 11 项（C++ 5、质量 1、Python 4、互通 1） | **11/11 通过** |
| Debug，Python 3.12 | CTest 全部 11 项 | **11/11 通过** |
| Debug，`DCLCPP_BUILD_PYTHON=OFF` | CTest 全部 6 项（C++ 5 + 质量 1） | **6/6 通过** |
| ASan + UBSan，C++ only（`detect_leaks=1`） | CTest 全部 6 项 | **6/6 通过** |
| ASan + UBSan，Python 3.10（`LD_PRELOAD=libasan:libstdc++`，`detect_leaks=0`） | CTest 全部 11 项 | **11/11 通过** |
| TSan，C++ only | `dclcpp_concurrency_test` | 运行完成；605 条警告均来自未 instrument 的 Fast DDS 或已知 libstdc++ `wait_until` 误报，详见 §4 |
| CPack 发布包 | TGZ/ZIP 解包、Python 导入与 Topic smoke、外部 C++ consumer、ROS 2 示例 | **全部通过**，详见 §5 |

稳定性补充验证：

- `dclpy_python_executor_lifecycle_test` 连续 10 次运行全部通过；
- 修复客户端请求竞态后，`dclcpp_concurrency_test` 连续 200 次运行全部通过。

## 4. Sanitizer 与并发结果说明

### 4.1 ASan / UBSan

- C++ 构建使用 `-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined`，开启 `detect_leaks=1`，6/6 通过。
- Python 扩展构建同样启用 ASan/UBSan；由于 CPython 解释器自身未 instrument 且运行时存在已知生命周期分配，测试通过 `LD_PRELOAD` 预加载 libasan 与 libstdc++ 并使用 `detect_leaks=0`，11/11 CTest（含跨进程互通）通过，另执行基础 Python Topic smoke 通过。

### 4.2 TSan

- 直接运行 TSan 测试会受到本机 ASLR 影响报 `FATAL: ThreadSanitizer: unexpected memory mapping`；使用 `setarch x86_64 -R` 关闭 ASLR 后运行完成。
- 共 605 条警告：
  - 554 条 lock-order-inversion 与 48 条 double-lock 位于 `/opt/ros/humble/lib/libfastrtps.so.2.6` 内部（Fast DDS 未使用 TSan 插桩构建，涉及 `ResourceEvent`、`WaitSetImpl`、`DataReaderImpl` 等）；
  - 3 条 data race 指向 `ResponseFutureState::try_terminalize` / `get` 与 `ResponseFuture<TestMessage>::get()`。
- 3 条 data race 已定性为 TSan 与 libstdc++ 11 的同步跟踪缺口而非 DCL 实际竞态：访问均由同一 `std::mutex` 保护，但等待路径使用 `std::condition_variable::wait_until`，底层 `pthread_cond_clockwait` 未被本机 libtsan 拦截。使用仅包含 `std::mutex` + `std::condition_variable::wait_until` 的最小标准程序同样复现 data race 报告。
- 本轮在 TSan 之外通过高重复压力测试发现并修复了真实的客户端请求竞态（见 §6）。

## 5. 发布包验证

三个构建分别生成 TGZ/ZIP 与 `SHA256SUMS`：

- `dclcpp-0.1.0-Linux-x86_64-py310.{tar.gz,zip}`
- `dclcpp-0.1.0-Linux-x86_64-py312.{tar.gz,zip}`
- `dclcpp-0.1.0-Linux-x86_64.{tar.gz,zip}`（C++ only，包内不含 Python 文件）

验证项与结果：

1. `sha256sum -c SHA256SUMS`：6 个包全部成功。
2. Python 包解压后执行 `tests/package_verify.py`：py310 与 py312 的 TGZ、ZIP 均输出 `PACKAGE_PYTHON_OK 0.1.0`，并完成 `dclpy.Context` / `Node` 生命周期与 TestMessage Topic 发布订阅 smoke。
3. C++ consumer：以 `find_package(dclcpp 0.1.0 CONFIG REQUIRED)` 链接 `dclcpp::dclcpp`，使用生成风格 `TestMessagePubSubType` 编译并运行发布订阅，TGZ 与 ZIP 解包前缀均输出 `PACKAGE_CONSUMER_OK 0.1.0`。
4. 依赖检查：清空 `LD_LIBRARY_PATH` 后 `ldd` 均解析到解压前缀内的 `libdclcpp.so.0` 与 `lib/dclcpp/thirdparty/libfastrtps.so.2.6`、`libfastcdr.so.1`、`libtinyxml2.so.9`，无 `/tmp/dclw`、`/opt/ros` 或仓库绝对路径。
5. ROS 2 示例：使用解压后的 C++-only 包重新配置并构建 `examples/ros2/cpp`，生成 `HelloWorld`/`AddTwoInts` 类型；运行 `listener`/`talker` 收到 3 条消息，运行 `add_two_ints_server`/`add_two_ints_client` 得到 `20 + 22 = 42`；示例 `ldd` 同样无构建目录或 `/opt/ros` 依赖。
6. ZIP 说明：CPack ZIP 以 Unix 符号链接条目保存 `.so` 版本别名，需要使用保留符号链接的解压工具（如 Linux 下 `unzip`）；Python `zipfile.extractall` 不会恢复符号链接，会得到短文件而无法加载。TGZ 无此限制。

## 6. 本轮发现并修复的缺陷

1. **Client 请求响应竞态（真实缺陷）**
   - 现象：并发多 Client 请求偶发超时（`request timed out`，约 1/24 次压力运行复现）。
   - 原因：`Client::async_send_request` 在 `request_writer_->write()` 返回后才调用 `PendingRequest::commit(sample_identity)`；同进程响应可能在提交前被 `Client::execute` 取走，并因 `!is_committed()` 被过滤，导致未来永远等待。
   - 修复：将写入与 `commit` 放入 `pending_mu_` 临界区，确保执行器只能在提交完成后匹配该 pending。修复后 200/200 次并发压力测试通过。
2. **dclpy `wait_for_service(None)` 被并发 close 中断**
   - 现象：`Client.wait_for_service(None)` 轮询期间另一线程 `close()` 进入拓扑维护状态，轮询抛 `PRECONDITION_NOT_MET` 而非按预期返回 `False`。
   - 修复：facade 将该瞬态错误视为可重试状态，等待 close 完成后通过 `ALREADY_DELETED` 返回 `False`；生命周期测试连续 10 次通过。
3. **Executor attach/detach 错误码一致性**
   - `dds::Executor` 附着/移除节点时，已关闭 executor 统一抛 `AlreadyDeleted`，空 node 抛 `BadParameter`，与生命周期测试合同一致。
4. **测试资产修正**
   - `tests/package_verify.py` 改用 `context.create_node(...)` 创建节点，符合 dclpy 上下文 API。

## 7. 已知限制与未覆盖项

- TSan 受本机 libtsan 与 libstdc++ `wait_until` 拦截缺口以及 Fast DDS 未插桩影响，不能作为无警告结论；DCL 自身并发路径已通过 ASan/UBSan、压力重复与代码审查验证。
- ZIP 发布包要求使用保留符号链接的解压方式（Linux `unzip`）；跨平台解压需改用 TGZ 或 `unzip`。
- 本机 ROS 2 Humble 环境默认设置 `LD_LIBRARY_PATH=/opt/ros/humble/lib:...`，会优先解析系统 Fast DDS/Fast CDR；发布包验证在清空 `LD_LIBRARY_PATH` 的干净环境中完成。
- 本轮未执行：30min×3 性能基准、物理双机资格、外部 ROS 2 wire 资格、CycloneDX SBOM、可复现构建与正式 clean install/uninstall 流程。
