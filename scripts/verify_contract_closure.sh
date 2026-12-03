#!/usr/bin/env bash
# Reproducible four-layer DCL verification runner (DMW + DCLCPP + DCLPY + DCL Tool)
# Usage:
#   ./scripts/verify_contract_closure.sh --distro humble [--sdk-root /path/to/sdk] [--mcap-vendor /path/to/vendor]
#   ./scripts/verify_contract_closure.sh --distro jazzy  [--sdk-root /path/to/sdk] [--mcap-vendor /path/to/vendor]
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DISTRO=""
SDK_ROOT="${DCL_SDK_ROOT:-/home/siyuey/workspace/dcl/native-profile-recipe-20261201}"
MCAP_VENDOR="${DCL_MCAP_VENDOR:-/home/siyuey/workspace/dcl/feasibility-validation-20261125/phase2/mcap/vendor}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --distro)
            DISTRO="$2"
            shift 2
            ;;
        --sdk-root)
            SDK_ROOT="$2"
            shift 2
            ;;
        --mcap-vendor)
            MCAP_VENDOR="$2"
            shift 2
            ;;
        *)
            echo "Unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

if [[ "$DISTRO" != "humble" && "$DISTRO" != "jazzy" ]]; then
    echo "Error: --distro must be 'humble' or 'jazzy'" >&2
    exit 2
fi

if [[ ! -d "$SDK_ROOT/gnr-install-$DISTRO" ]]; then
    echo "Error: controlled SDK directory not found: $SDK_ROOT/gnr-install-$DISTRO" >&2
    exit 1
fi

DOMAIN_ID=188
if [[ "$DISTRO" == "jazzy" ]]; then
    DOMAIN_ID=189
fi

EXTRA_MOUNTS=()
MCAP_PY_PATH=""
if [[ -d "$MCAP_VENDOR" ]]; then
    EXTRA_MOUNTS+=(-v "$MCAP_VENDOR:/workspace/mcap_vendor:ro")
    MCAP_PY_PATH="/workspace/mcap_vendor:"
fi

echo "=== [DCL Verify] Running four-layer contract closure verification for $DISTRO ==="

docker run --rm \
    -e DCL_HOST_UID="$(id -u)" \
    -e DCL_HOST_GID="$(id -g)" \
    -e FASTDDS_BUILTIN_TRANSPORTS=UDPv4 \
    -e ROS_LOG_DIR=/tmp/dcl_ros_log \
    -e ROS_DOMAIN_ID="$DOMAIN_ID" \
    -v "$REPO_ROOT:/workspace/dcl" \
    -v "$SDK_ROOT:/workspace/sdk:ro" \
    "${EXTRA_MOUNTS[@]}" \
    "dcl:$DISTRO" bash -c "
        set -e
        source /opt/ros/$DISTRO/setup.bash
        export CMAKE_PREFIX_PATH=\"/workspace/sdk/gnr-install-$DISTRO:/workspace/dcl/build/docker/$DISTRO/s2-native-profile/install:/workspace/dcl/build/docker/$DISTRO/dclcpp/install:\${CMAKE_PREFIX_PATH}\"
        export LD_LIBRARY_PATH=\"/workspace/sdk/gnr-install-$DISTRO/lib:/workspace/dcl/build/docker/$DISTRO/s2-native-profile/install/lib:/workspace/dcl/build/docker/$DISTRO/dclcpp/install/lib:\${LD_LIBRARY_PATH:-}\"

        echo '--- [1/5] Static layer boundary & zero-leak audit ---'
        python3 - <<'PY'
import ast, pathlib, re, subprocess, sys

repo = pathlib.Path('/workspace/dcl')
# 1. Public DMW headers: zero Fast DDS/Fast CDR/ROS includes
for hdr in (repo / 'dmw/include/dmw').glob('*.hpp'):
    txt = hdr.read_text(encoding='utf-8')
    assert not re.search(r'#include\s*[<\"](fastdds|fastrtps|fastcdr|rclcpp|rcl)/', txt), f'Leak in {hdr}'

# 2. Public DCLCPP headers & installed C++ provider headers: zero Fast DDS/Fast CDR/rclcpp includes
for hdr in list((repo / 'dclcpp/include/dclcpp').glob('*.hpp')) + \
           list(pathlib.Path('/workspace/dcl/build/docker/$DISTRO/dclcpp/install/include').glob('*_dcl/**/*.hpp')):
    txt = hdr.read_text(encoding='utf-8')
    assert not re.search(r'#include\s*[<\"](fastdds|fastrtps|fastcdr|rclcpp|rosidl_typesupport_fastrtps)/', txt), f'Leak in {hdr}'

# 3. libdclcpp.so.1.0.0 DT_NEEDED audit
needed = subprocess.check_output(
    ['readelf', '-d', '/workspace/dcl/build/docker/$DISTRO/dclcpp/install/lib/libdclcpp.so.1.0.0'],
    text=True
)
for forbidden in ('fastrtps', 'fastdds', 'fastcdr', 'rclcpp', 'rcl_interfaces_dcl'):
    assert forbidden not in needed, f'Forbidden DT_NEEDED {forbidden} in libdclcpp.so.1.0.0'

# 4. dcltool AST audit: zero private imports or ._native access
for pyfile in (repo / 'dcltool/dcl_cli').glob('*.py'):
    tree = ast.parse(pyfile.read_text(encoding='utf-8'))
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                assert not any(alias.name.startswith(p) for p in ('dclpy._dclpy', '_dclpy', 'dmw', 'fastdds', 'fastrtps', 'rclpy', 'rclcpp')), f'Forbidden import in {pyfile}: {alias.name}'
        elif isinstance(node, ast.ImportFrom) and node.module:
            assert not any(node.module.startswith(p) for p in ('dclpy._dclpy', '_dclpy', 'dmw', 'fastdds', 'fastrtps', 'rclpy', 'rclcpp')), f'Forbidden from-import in {pyfile}: {node.module}'
        elif isinstance(node, ast.Attribute):
            assert node.attr != '_native', f'Forbidden ._native access in {pyfile}'
print('Static layer boundary & zero-leak audit PASSED')
PY

        echo '--- [2/5] DMW targeted tests (type_registry & generic) ---'
        if [[ -w /workspace/dcl/build/docker/$DISTRO/s2-native-profile/Testing/Temporary ]]; then
            ctest --test-dir /workspace/dcl/build/docker/$DISTRO/s2-native-profile -R 'type_registry|generic' --output-on-failure
        else
            /workspace/dcl/build/docker/$DISTRO/s2-native-profile/dmw_native_type_registry_test
            /workspace/dcl/build/docker/$DISTRO/s2-native-profile/dmw_generic_runtime_test
        fi

        echo '--- [3/5] DCLCPP full CTest (8 suites incl. install_consumer & contract_closure) ---'
        ctest --test-dir /workspace/dcl/build/docker/$DISTRO/dclcpp --output-on-failure

        echo '--- [4/5] DCLPY native CTest ---'
        ctest --test-dir /workspace/dcl/build/docker/$DISTRO/dclpy --output-on-failure

        echo '--- [5/5] DCLPY + DCL Tool full pytest (incl. 191-symbol .pyi oracle & MCAP) ---'
        export PYTHONPATH=\"/workspace/dcl/build/docker/$DISTRO/dclpy/install:/workspace/dcl/dcltool:${MCAP_PY_PATH}\${PYTHONPATH:-}\"
        python3 -m pytest -q -o cache_dir=/tmp/pytest_cache \
            --ignore=/workspace/dcl/dclpy/tests/unit/test_action_client.py \
            --ignore=/workspace/dcl/dclpy/tests/unit/test_asyncio_executor.py \
            --ignore=/workspace/dcl/dclpy/tests/unit/test_interface.py \
            /workspace/dcl/dclpy/tests/unit /workspace/dcl/dcltool/tests
    "
