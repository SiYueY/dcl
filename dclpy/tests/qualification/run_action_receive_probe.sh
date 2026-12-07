#!/usr/bin/env bash
# Build/install a test-only Provider and exercise a real dynamic Goal receive.
# Invoke in an isolated SDK environment after sourcing /opt/ros/<distro>/setup.bash.
set -euo pipefail
if [[ $# -ne 3 ]]; then
    echo "usage: $0 <work-root> <dmw-install> <dclpy-install>" >&2
    exit 2
fi
case "${ROS_DISTRO:-}" in humble|jazzy) ;; *) echo "source the Humble/Jazzy ROS environment first" >&2; exit 2 ;; esac
work_root=$(realpath -m "$1")
dmw_prefix=$(realpath "$2")
python_prefix=$(realpath "$3")
source_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
export CMAKE_PREFIX_PATH="$dmw_prefix:${CMAKE_PREFIX_PATH:-}"
cmake -S "$source_dir/tests/fixtures/resource_probe" -B "$work_root/rosidl" \
    -DCMAKE_INSTALL_PREFIX="$work_root/rosidl-install" -DBUILD_TESTING=OFF
cmake --build "$work_root/rosidl" --parallel 2
cmake --install "$work_root/rosidl"
export CMAKE_PREFIX_PATH="$work_root/rosidl-install:$CMAKE_PREFIX_PATH"
python3 "$source_dir/tools/interface_generator/generate.py" --package dcl_resource_probe \
    --prefix "$work_root/rosidl-install" --prefix "/opt/ros/$ROS_DISTRO" --output "$work_root/provider"
cmake -S "$work_root/provider" -B "$work_root/provider-build" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo -DDCLPY_ROS_PROFILE="$ROS_DISTRO" -DDCLPY_INCLUDE_DIR="$source_dir/include"
cmake --build "$work_root/provider-build" --target dcl_resource_probe_dclpy --parallel 2
mkdir -p "$work_root/provider-install"
# Install only the new canonical package. Its dependencies come from the
# existing installed Providers, never from duplicate regenerated modules.
cp -a "$work_root/provider/dcl_resource_probe_dclpy" "$work_root/provider-install/"
cp "$work_root/provider-build"/_dcl_resource_probe*.so "$work_root/provider-install/dcl_resource_probe_dclpy/"
export LD_LIBRARY_PATH="$work_root/rosidl-install/lib:$dmw_prefix/lib:${LD_LIBRARY_PATH:-}"
export PYTHONPATH="$work_root/provider-install:$python_prefix:${PYTHONPATH:-}"
python3 -m pytest -q -o cache_dir="$work_root/pytest-cache" "$source_dir/tests/qualification/action_receive_dynamic_probe.py"
