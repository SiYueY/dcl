"""S3-13 acceptance tests: cross-language parity (DMW / DCLCPP / DCLPY / dcl CLI) and installed consumer closure."""
from __future__ import annotations

import json
import os
import pathlib
import re
import subprocess
import sys
import threading
import time

import dclpy
from dclpy import Context, Node, QoSProfile, RuntimeMode, SingleThreadedExecutor
from example_interfaces_dclpy.srv import AddTwoInts
from std_msgs_dclpy.msg import String

from dcl_cli.main import main as cli_main

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
DISTRO = os.environ.get("ROS_DISTRO", "humble")
DMW_INSTALL = pathlib.Path(os.environ.get("DCL_DMW_INSTALL", REPO_ROOT / "build" / "docker" / DISTRO / "stock" / "dmw" / "install"))
DCLCPP_INSTALL = pathlib.Path(os.environ.get("DCL_CPP_INSTALL", REPO_ROOT / "build" / "docker" / DISTRO / "stock" / "dclcpp" / "install"))
DCLPY_INSTALL = pathlib.Path(os.environ.get("DCL_PY_INSTALL", REPO_ROOT / "build" / "docker" / DISTRO / "stock" / "dclpy" / "install"))


def _readelf_dynamic(so_path: pathlib.Path) -> tuple[str | None, list[str]]:
    out = subprocess.check_output(["readelf", "-d", str(so_path)], text=True)
    soname = None
    needed: list[str] = []
    for line in out.splitlines():
        m_so = re.search(r"\(SONAME\).*\[([^\]]+)\]", line)
        if m_so:
            soname = m_so.group(1)
        m_nd = re.search(r"\(NEEDED\).*\[([^\]]+)\]", line)
        if m_nd:
            needed.append(m_nd.group(1))
    return soname, needed


def test_installed_headers_abi_and_zero_leak_closure():
    # 1. DMW installed public headers (55) + zero Fast DDS/Fast CDR/rclcpp leak
    dmw_inc = DMW_INSTALL / "include" / "dmw"
    dmw_headers = sorted(p.name for p in dmw_inc.glob("*.hpp"))
    expected_dmw = sorted(p.name for p in (REPO_ROOT / "dmw/include/dmw").glob("*.hpp"))
    assert dmw_headers == expected_dmw
    assert not {"runtime_type.hpp", "generic_subscriber.hpp", "type_archive.hpp", "observability.hpp"} & set(dmw_headers)
    forbidden_inc = re.compile(r'#\s*include\s*[<"](fastdds|fastrtps|fastcdr|rclcpp|rcl)/')
    for h in dmw_inc.glob("*.hpp"):
        txt = h.read_text(encoding="utf-8")
        assert not forbidden_inc.search(txt), f"Leak in DMW public header {h}"

    # 2. DCLCPP installed headers (25) + zero Fast DDS/Fast CDR/rclcpp leak
    cpp_inc = DCLCPP_INSTALL / "include" / "dclcpp"
    cpp_headers = sorted(p.name for p in cpp_inc.glob("*.hpp"))
    assert cpp_headers == sorted(p.name for p in (REPO_ROOT / "dclcpp/include/dclcpp").glob("*.hpp"))
    assert "serialization.hpp" in cpp_headers and "generic.hpp" not in cpp_headers
    for h in cpp_inc.rglob("*.hpp"):
        txt = h.read_text(encoding="utf-8")
        assert not forbidden_inc.search(txt), f"Leak in DCLCPP header {h}"

    # 3. ELF SONAME & DT_NEEDED hygiene
    dmw_so = DMW_INSTALL / "lib" / "libdmw.so.1.0.0"
    cpp_so = DCLCPP_INSTALL / "lib" / "libdclcpp.so.1.0.0"
    assert dmw_so.is_file() and cpp_so.is_file()

    dmw_soname, _ = _readelf_dynamic(dmw_so)
    assert dmw_soname == "libdmw.so.1"

    cpp_soname, cpp_needed = _readelf_dynamic(cpp_so)
    assert cpp_soname == "libdclcpp.so.1"
    assert "libdmw.so.1" in cpp_needed
    for lib in cpp_needed:
        assert not any(bad in lib for bad in ("fastrtps", "fastdds", "fastcdr", "rclcpp", "rcl")), (
            f"Forbidden DT_NEEDED '{lib}' in libdclcpp.so"
        )

    # 4. DCLPY installed V1 ABI header + py.typed + 7 real ROSIDL providers + build_info()
    abi_h = DCLPY_INSTALL / "include" / "dclpy" / "interface_binding.h"
    assert abi_h.is_file()
    abi_txt = abi_h.read_text(encoding="utf-8")
    assert "DCLPY_INTERFACE_BINDING_ABI = 1" in abi_txt
    assert "measure_sample" in abi_txt
    assert "schema_digest" in abi_txt
    assert (DCLPY_INSTALL / "dclpy" / "py.typed").is_file()

    expected_pkgs = (
        "builtin_interfaces_dclpy",
        "unique_identifier_msgs_dclpy",
        "action_msgs_dclpy",
        "std_msgs_dclpy",
        "std_srvs_dclpy",
        "example_interfaces_dclpy",
        "rcl_interfaces_dclpy",
    )
    for pkg in expected_pkgs:
        mf = DCLPY_INSTALL / pkg / "manifest.json"
        assert mf.is_file(), f"Missing manifest for {pkg}"
        doc = json.loads(mf.read_text(encoding="utf-8"))
        assert doc["format_major"] == 1
        assert len(doc["interfaces"]) >= 1
        for entry in doc["interfaces"]:
            assert re.fullmatch(r"[0-9a-f]{64}", entry["schema_digest"])

    binfo = dclpy.build_info()
    assert binfo["dclpy_version"] == "1.0.0"
    assert binfo["dmw_version"] == "1.0.0"
    assert binfo["dmw_soversion"] == "1"
    assert binfo["ros_profile"] == DISTRO


def test_cross_language_dclcpp_dclpy_cli_live_parity(tmp_path, capsys):
    """Compile an out-of-tree C++17 consumer against installed dclcpp::dclcpp and verify live C++ <-> Python <-> CLI parity."""
    # Compile a minimal out-of-tree C++17 consumer that uses installed dclcpp::dclcpp + ROSIDL String & AddTwoInts
    consumer_src = tmp_path / "consumer"
    consumer_src.mkdir()
    (consumer_src / "CMakeLists.txt").write_text(
        f"""cmake_minimum_required(VERSION 3.16)
project(s313_parity_consumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(dmw REQUIRED)
find_package(dclcpp REQUIRED)
find_package(std_msgs REQUIRED)
find_package(example_interfaces REQUIRED)
find_package(rosidl_typesupport_fastrtps_cpp REQUIRED)
find_package(rosidl_typesupport_cpp REQUIRED)
find_package(fastcdr REQUIRED)
add_executable(parity_peer main.cpp)
target_include_directories(parity_peer PRIVATE "{REPO_ROOT / 'dclcpp' / 'tests'}")
target_link_libraries(parity_peer PRIVATE
  dclcpp::dclcpp
  dmw::fastdds_binding
  std_msgs::std_msgs__rosidl_typesupport_fastrtps_cpp
  example_interfaces::example_interfaces__rosidl_typesupport_fastrtps_cpp
  fastcdr
)
""",
        encoding="utf-8",
    )
    (consumer_src / "main.cpp").write_text(
        """#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include "dclcpp/dclcpp.hpp"
#include "rosidl_test_provider.hpp"

int main(int argc, char** argv) {
    const uint32_t dom = argc > 1 ? static_cast<uint32_t>(std::stoul(argv[1])) : 230U;
    dclcpp::ContextOptions opts{};
    opts.runtime.domain_id = dom;
    opts.runtime.runtime_mode = dclcpp::RuntimeMode::ROS2;
    auto ctx = dclcpp::value_or_throw(dclcpp::Context::create(opts));
    auto node = dclcpp::value_or_throw(ctx->create_node("cpp_parity_peer"));
    auto exec = dclcpp::value_or_throw(dclcpp::SingleThreadedExecutor::create(ctx));
    dclcpp::value_or_throw(exec->add_node(node));

    auto pub = dclcpp::value_or_throw(
        node->create_publisher<std_msgs::msg::String>("/s313_cpp_to_py", dclcpp::Qos::ros2_default()));

    std::string received;
    auto sub = dclcpp::value_or_throw(node->create_subscription<std_msgs::msg::String>(
        "/s313_py_to_cpp", dclcpp::Qos::ros2_default(),
        [&](const std_msgs::msg::String& msg) { received = msg.data; }));

    auto cli = dclcpp::value_or_throw(
        node->create_client<example_interfaces::srv::AddTwoInts>("/s313_py_add"));

    if (!cli->wait_for_service(dclcpp::WaitTimeout::finite(std::chrono::seconds(5)).value()).value()) {
        std::cerr << "service not ready\\n";
        return 8;
    }
    example_interfaces::srv::AddTwoInts::Request req{};
    req.a = 100;
    req.b = 23;
    auto fut = dclcpp::value_or_throw(
        cli->call_async(req, dclcpp::WaitTimeout::finite(std::chrono::seconds(5)).value()));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline && (!fut.ready() || received.empty())) {
        std_msgs::msg::String out_msg{};
        out_msg.data = "hello_from_dclcpp";
        (void)pub->publish(out_msg);
        (void)exec->spin_once(dclcpp::WaitTimeout::finite(std::chrono::milliseconds(20)).value());
    }
    if (!fut.ready()) { std::cerr << "svc timeout\\n"; return 10; }
    auto resp = fut.get();
    if (!resp || resp.value()->sum != 123) { std::cerr << "bad sum\\n"; return 11; }
    if (received != "hello_from_dclpy") { std::cerr << "bad msg: " << received << "\\n"; return 12; }

    for (int i = 0; i < 10; ++i) {
        std_msgs::msg::String out_msg{};
        out_msg.data = "hello_from_dclcpp";
        (void)pub->publish(out_msg);
        (void)exec->spin_once(dclcpp::WaitTimeout::finite(std::chrono::milliseconds(20)).value());
    }
    (void)exec->shutdown();
    (void)ctx->shutdown();
    std::cout << "CPP_PARITY_OK sum=123 msg=" << received << "\\n";
    return 0;
}
""",
        encoding="utf-8",
    )
    build_dir = tmp_path / "build"
    prefix_path = f"{DMW_INSTALL};{DCLCPP_INSTALL};/opt/ros/{DISTRO}"
    subprocess.run(
        [
            "cmake",
            "-S",
            str(consumer_src),
            "-B",
            str(build_dir),
            "-G",
            "Ninja",
            f"-DCMAKE_PREFIX_PATH={prefix_path}",
        ],
        check=True,
    )
    subprocess.run(["cmake", "--build", str(build_dir), "-j2"], check=True)
    peer_bin = build_dir / "parity_peer"
    assert peer_bin.is_file()

    # Now start live DCLPY peer (publisher + subscriber + AddTwoInts server) on domain 230
    dom = 230
    ctx = Context(domain_id=dom, runtime_mode=RuntimeMode.ROS2)
    node = Node("py_parity_peer", context=ctx)
    exec_py = SingleThreadedExecutor(ctx)
    exec_py.add_node(node)

    got_from_cpp: list[str] = []
    sub_py = node.create_subscription(
        String, "/s313_cpp_to_py", lambda m: got_from_cpp.append(m.data), QoSProfile(depth=10)
    )
    pub_py = node.create_publisher(String, "/s313_py_to_cpp", QoSProfile(depth=10))
    srv_py = node.create_service(
        AddTwoInts,
        "/s313_py_add",
        lambda req, resp: (setattr(resp, "sum", req.a + req.b) or resp),
    )

    stop_ev = threading.Event()

    def py_pump():
        while not stop_ev.is_set():
            pub_py.publish(String(data="hello_from_dclpy"))
            exec_py.spin_once(0.01)
            time.sleep(0.02)

    py_thread = threading.Thread(target=py_pump, daemon=True)
    py_thread.start()

    try:
        env = os.environ.copy()
        env["LD_LIBRARY_PATH"] = (
            f"{DCLCPP_INSTALL / 'lib'}:{DMW_INSTALL / 'lib'}:"
            + env.get("LD_LIBRARY_PATH", "")
        )
        res = subprocess.run(
            [str(peer_bin), str(dom)],
            env=env,
            capture_output=True,
            text=True,
            timeout=15.0,
        )
        assert res.returncode == 0, f"cpp peer failed: stdout={res.stdout!r} stderr={res.stderr!r}"
        assert "CPP_PARITY_OK sum=123 msg=hello_from_dclpy" in res.stdout
        assert "hello_from_dclcpp" in got_from_cpp

        # Also verify `dcl` CLI sees the Python peer and calls its service cleanly!
        code = cli_main(
            [
                "--domain-id",
                str(dom),
                "--mode",
                "ros2",
                "--timeout",
                "5.0",
                "--output",
                "json",
                "service",
                "call",
                "/s313_py_add",
                "example_interfaces/srv/AddTwoInts",
                "{a: 50, b: 73}",
            ]
        )
        cap = capsys.readouterr()
        assert code == 0, cap.err
        assert json.loads(cap.out)["response"]["sum"] == 123
    finally:
        stop_ev.set()
        exec_py.request_shutdown()
        py_thread.join(timeout=5.0)
        exec_py.shutdown(timeout=5.0)
        srv_py.close()
        pub_py.close()
        sub_py.close()
        node.close()
        ctx.shutdown(timeout=5.0)
