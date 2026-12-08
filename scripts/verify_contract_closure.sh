#!/usr/bin/env bash
# Stock ROS SDK core verification during DI. Does not grant release qualification.
set -euo pipefail
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [[ $# != 2 || "$1" != --distro || ( "$2" != humble && "$2" != jazzy ) ]]; then
    echo "Usage: $0 --distro {humble|jazzy}" >&2
    exit 2
fi
distro="$2"
domain=188
if [[ "$distro" == jazzy ]]; then domain=189; fi

docker run --rm --entrypoint /bin/bash \
    --user "$(id -u):$(id -g)" \
    -e HOME=/tmp -e ROS_DOMAIN_ID="$domain" -e ROS_LOG_DIR=/tmp/dcl_ros_log \
    -e RMW_IMPLEMENTATION=rmw_fastrtps_cpp -e FASTDDS_BUILTIN_TRANSPORTS=UDPv4 \
    -v "$repo:/workspace/dcl" -w /workspace/dcl "dcl:$distro" -c '
        set -eo pipefail
        source "/opt/ros/$ROS_DISTRO/setup.bash"
        unset LD_PRELOAD
        root="$PWD/build/docker/$ROS_DISTRO/stock"
        dmw_install="$root/dmw/install"
        cpp_install="$root/dclcpp/install"
        py_install="$root/dclpy/install"
        jobs="${DCL_BUILD_JOBS:-4}"
        dpkg-query -W "ros-$ROS_DISTRO-fastrtps" "ros-$ROS_DISTRO-fastcdr"
        cmake -S dmw -B "$root/dmw" -G Ninja -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_CXX_FLAGS_RELEASE="-O3 -UNDEBUG" -DBUILD_TESTING=ON \
            -DDMW_ENABLE_DDS_INTEGRATION_TESTS=ON -DDMW_ROS_PROFILE="$ROS_DISTRO" \
            -Dfastrtps_DIR="/opt/ros/$ROS_DISTRO/share/fastrtps/cmake" \
            -DCMAKE_INSTALL_PREFIX="$dmw_install"
        cmake --build "$root/dmw" --parallel "$jobs" --target dmw_ros2_topic_interop_test \
            dmw_ros2_service_interop_test dmw_ros2_action_interop_test dmw_ros2_graph_interop_test dmw_ros2_graph_native_observer_test \
            dmw_native_sample_test dmw_deployment_test dmw_context_shutdown_test dmw_endpoint_creation_fault_test
        cmake --install "$root/dmw"
        ldd "$dmw_install/lib/libdmw.so" | grep -E "libfastrtps|libfastcdr"
        ldd "$dmw_install/lib/libdmw.so" | grep -E "libfastrtps.so.* => /opt/ros/$ROS_DISTRO/lib/"
        ldd "$dmw_install/lib/libdmw.so" | grep -E "libfastcdr.so.* => /opt/ros/$ROS_DISTRO/lib/"
        if nm -D "$dmw_install/lib/libdmw.so" | grep -F dcl_fastdds_; then
            echo "Unexpected DCL private Fast DDS symbol" >&2; exit 1
        fi
        ctest --test-dir "$root/dmw" -R "^dmw\.(ros2_(topic|service|action|graph)_interop|ros2_graph_native_observer|native_sample|deployment|context_shutdown|native_creation_fault\.)" --output-on-failure
        export CMAKE_PREFIX_PATH="$dmw_install:${CMAKE_PREFIX_PATH:-}"
        export LD_LIBRARY_PATH="$dmw_install/lib:${LD_LIBRARY_PATH:-}"
        cmake -S dclcpp -B "$root/dclcpp" -G Ninja -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_CXX_FLAGS_RELEASE="-O3 -UNDEBUG" -DBUILD_TESTING=ON \
            -DDCLCPP_BUILD_STANDARD_PROVIDERS=ON -DCMAKE_INSTALL_PREFIX="$cpp_install"
        cmake --build "$root/dclcpp" --parallel "$jobs"
        cmake --install "$root/dclcpp"
        if readelf -d "$cpp_install/lib/libdclcpp.so" | grep "(NEEDED)" | grep -E "libfastrtps|libfastdds|libfastcdr|librclcpp"; then
            echo "Forbidden DT_NEEDED leak in libdclcpp.so" >&2; exit 1
        fi
        export LD_LIBRARY_PATH="$cpp_install/lib:$LD_LIBRARY_PATH"
        ctest --test-dir "$root/dclcpp" --output-on-failure
        cmake -S dclpy -B "$root/dclpy" -G Ninja -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_CXX_FLAGS_RELEASE="-O3 -UNDEBUG" -DDCLPY_BUILD_TESTS=ON \
            -DDCLPY_ENABLE_DDS_TESTS=ON -DDCLPY_BUILD_STANDARD_INTERFACES=ON \
            -DDCLPY_ROS_PROFILE="$ROS_DISTRO" -DCMAKE_INSTALL_PREFIX="$py_install"
        cmake --build "$root/dclpy" --parallel "$jobs"
        cmake --install "$root/dclpy"
        ctest --test-dir "$root/dclpy" --output-on-failure
        export PYTHONPATH="$py_install:$PWD/dcltool:${PYTHONPATH:-}"
        export DCL_DMW_INSTALL="$dmw_install" DCL_CPP_INSTALL="$cpp_install" DCL_PY_INSTALL="$py_install"
        export LD_LIBRARY_PATH="$cpp_install/lib:$LD_LIBRARY_PATH"
        python3 -m pytest -q -o cache_dir=/tmp/dcl_pytest \
            dclpy/tests/unit/test_s3_05_provider_abi.py dcltool/tests/test_s3_13_parity_closure.py
        echo "Stock core verification complete; full release qualification remains separate."
    '
