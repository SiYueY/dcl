# DCL 发布与第三方集成指南

## 1. 支持的构建/发布形态

- **C++ SDK**：`find_package(dclcpp CONFIG REQUIRED)` 使用安装树或解压后的发布包；
- **源码集成**：`add_subdirectory(dclcpp)` 或 CMake `FetchContent`；
- **发布压缩包**：CPack 生成 `.tar.gz` 和 `.zip`，并生成 `SHA256SUMS`；
- **Python 包**：按解释器分别构建发布，当前支持 **CPython 3.10（Ubuntu 22.04 默认）** 与 **CPython 3.12（Ubuntu 24.04 默认）**，两个版本分别打包，不要求单包跨版本兼容。

## 2. 构建与发布

### Python 3.10 包（Ubuntu 22.04）

```bash
cmake -S . -B build/py310 \
  -DCMAKE_BUILD_TYPE=Release \
  -DPython3_EXECUTABLE=/usr/bin/python3.10
cmake --build build/py310 -j
ctest --test-dir build/py310 --output-on-failure
cmake --build build/py310 --target package
cmake --build build/py310 --target dclcpp_package_checksums
```

产物位于 `build/py310/packages/`：

```text
dclcpp-0.1.0-Linux-x86_64-py310.tar.gz
dclcpp-0.1.0-Linux-x86_64-py310.zip
SHA256SUMS
```

### Python 3.12 包（Ubuntu 24.04）

Python 3.12 需要兼容的 pybind11（>= 2.11；系统 pybind11 过旧时通过 `pybind11_DIR` 指定）：

```bash
cmake -S . -B build/py312 \
  -DCMAKE_BUILD_TYPE=Release \
  -DPython3_EXECUTABLE=/usr/bin/python3.12 \
  -Dpybind11_DIR=/path/to/pybind11/share/cmake/pybind11
cmake --build build/py312 -j
ctest --test-dir build/py312 --output-on-failure
cmake --build build/py312 --target package
cmake --build build/py312 --target dclcpp_package_checksums
```

产物位于 `build/py312/packages/`：

```text
dclcpp-0.1.0-Linux-x86_64-py312.tar.gz
dclcpp-0.1.0-Linux-x86_64-py312.zip
SHA256SUMS
```

仅构建 C++ SDK 时设置 `-DDCLCPP_BUILD_PYTHON=OFF`，包名不带 Python 后缀：

```bash
cmake -S . -B build/cpp -DCMAKE_BUILD_TYPE=Release -DDCLCPP_BUILD_PYTHON=OFF
cmake --build build/cpp -j
cmake --build build/cpp --target package
cmake --build build/cpp --target dclcpp_package_checksums
```

### Python 版本与 ABI 说明

`_dclpy` 是 pybind11/CPython 原生扩展，不是 Python stable ABI（abi3），扩展文件名带 CPython ABI tag：

```text
_dclpy.cpython-310-x86_64-linux-gnu.so
_dclpy.cpython-312-x86_64-linux-gnu.so
```

因此：

- 一个包只适用于对应 CPython minor 版本（以及对应平台架构）；
- Python 3.10 与 3.12 分别生成独立包，互不替代；
- 纯 Python `python/dclpy/__init__.py` 本身无版本绑定，但加载 `_dclpy` 时受上述 ABI 限制；
- 其他 Python 版本当前不在支持范围内，需扩展支持矩阵时再补充构建/验证。

## 3. 发布包内容

压缩包解压后包含：

```text
dclcpp-<version>-Linux-x86_64-[py310|py312]/
  include/dclcpp/                  # DCL C++ 公共头
  include/dclcpp/thirdparty/       # Fast DDS / Fast CDR 头文件
  lib/libdclcpp.so*                # DCL 共享库
  lib/dclcpp/thirdparty/           # Fast DDS / Fast CDR / tinyxml2 共享库
  lib/cmake/dclcpp/                # find_package(dclcpp) 配置与导出 target
  lib/pythonX.Y/site-packages/dclpy/  # Python facade + _dclpy 扩展（Python 包）
  share/doc/dclcpp/                # README、LICENSE、docs
```

`libdclcpp.so` 使用相对 RPATH `$ORIGIN/dclcpp/thirdparty`，`_dclpy` 使用相对 RPATH 找到同前缀下的 `libdclcpp`；解压到任意目录即可运行（仍依赖系统 OpenSSL/libstdc++/glibc）。

> `.zip` 内的 `lib*.so*` 版本别名以 Unix 符号链接条目保存，请使用保留符号链接的解压工具（例如 Linux 下 `unzip`）；Python `zipfile.extractall` 不会恢复符号链接。无法恢复符号链接的环境请使用 `.tar.gz`。

## 4. 第三方 C++ 集成

### 使用发布包 / 安装树

```cmake
find_package(dclcpp CONFIG REQUIRED)

add_executable(app main.cpp ${GENERATED_SOURCES})
target_include_directories(app PRIVATE "${GENERATED_DIR}")
target_link_libraries(app PRIVATE dclcpp::dclcpp)
```

`dclcpp::dclcpp` 自动传播：

- `include/dclcpp/`；
- `include/dclcpp/thirdparty/fastrtps`、`fastcdr`（用于编译生成的 `*PubSubType`）；
- `lib/dclcpp/thirdparty/` 中的 Fast DDS/Fast CDR 链接库。

也可以在非 target 场景使用 `dclcpp_INCLUDE_DIRS` 与 `dclcpp_LIBRARIES`。

### 源码集成（add_subdirectory / FetchContent）

```cmake
include(FetchContent)
FetchContent_Declare(
  dclcpp
  SOURCE_DIR /path/to/dcl)
FetchContent_MakeAvailable(dclcpp)

add_executable(app main.cpp ${GENERATED_SOURCES})
target_include_directories(app PRIVATE "${GENERATED_DIR}")
target_link_libraries(app PRIVATE dclcpp::dclcpp)
```

作为子项目引入时默认：

```text
DCLCPP_BUILD_TESTS=OFF
DCLCPP_BUILD_PYTHON=OFF
DCLCPP_INSTALL=OFF
```

需要时可显式开启；`DCLCPP_INSTALL=OFF` 不会生成安装规则或 CPack 发布配置。

## 5. Python 使用解压包

```bash
export PYTHONPATH=/path/to/extracted/lib/python3.10/site-packages
python3 -c "import dclpy; print(dclpy.__file__)"
```

Python 3.12 使用对应 `py312` 包和 `lib/python3.12/site-packages`。

## 6. 发布前检查清单

1. 生成 `.tar.gz`、`.zip` 与 `SHA256SUMS`；
2. `cd packages && sha256sum -c SHA256SUMS`；
3. 解压到新目录，使用解压目录作为 `CMAKE_PREFIX_PATH` 构建外部 consumer 与 `examples/ros2/cpp`；
4. 用对应 Python 版本设置 `PYTHONPATH=<extracted>/lib/pythonX.Y/site-packages` 导入 `dclpy` 并运行最小 smoke；
5. 检查 `ldd` 确认 `libdclcpp`/Fast DDS 库来自解压包而非构建目录或 `/opt/ros`。
