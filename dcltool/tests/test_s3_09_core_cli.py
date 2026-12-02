"""S3-09 acceptance tests: core `dcl` CLI built strictly on public DCLPY API."""
from __future__ import annotations

import ast
import json
import os
import pathlib
import signal
import subprocess
import sys
import threading
import time

import pytest

import dclpy
from dclpy import (
    ActionServer,
    Context,
    GoalResponse,
    Node,
    Parameter,
    ParameterDescriptor,
    ParameterServices,
    QoSProfile,
    RuntimeMode,
    SingleThreadedExecutor,
)
from example_interfaces_dclpy.action import Fibonacci
from example_interfaces_dclpy.srv import AddTwoInts
from std_msgs_dclpy.msg import String

from dcl_cli.main import main as cli_main

DCL_CLI_DIR = pathlib.Path(__file__).resolve().parents[1] / "dcl_cli"


def _run_cli(args: list[str], capsys: Any) -> tuple[int, str, str]:
    code = cli_main(args)
    captured = capsys.readouterr()
    return code, captured.out, captured.err


def test_public_api_only_dependency_audit():
    """TOOL-REQ-001 / TOOL-INV-002: dcl_cli must NEVER import private DCLPY/DMW/FastDDS/ROS APIs."""
    forbidden_roots = {"_dclpy", "dmw", "fastdds", "fastrtps", "rclpy", "rclcpp"}
    py_files = sorted(DCL_CLI_DIR.glob("*.py"))
    assert len(py_files) >= 5
    for path in py_files:
        tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                for alias in node.names:
                    parts = alias.name.split(".")
                    assert not (set(parts) & forbidden_roots), f"Forbidden import {alias.name} in {path.name}"
            elif isinstance(node, ast.ImportFrom):
                mod = node.module or ""
                parts = mod.split(".")
                assert not (set(parts) & forbidden_roots), f"Forbidden from-import {mod} in {path.name}"
                for alias in node.names:
                    assert alias.name not in forbidden_roots, f"Forbidden symbol {alias.name} in {path.name}"
            elif isinstance(node, ast.Attribute):
                assert node.attr != "_native", f"Forbidden private ._native access in {path.name}"


def test_interface_and_doctor_commands_text_and_json(capsys):
    code, out, err = _run_cli(["--domain-id", "210", "--output", "json", "interface", "list"], capsys)
    assert code == 0, err
    items = json.loads(out)
    names = {i["name"] for i in items}
    assert "std_msgs/msg/String" in names
    assert "example_interfaces/srv/AddTwoInts" in names
    assert "example_interfaces/action/Fibonacci" in names

    code, out, err = _run_cli(
        ["--domain-id", "210", "--output", "json", "interface", "show", "std_msgs/msg/String"],
        capsys,
    )
    assert code == 0, err
    info = json.loads(out)
    assert info["wire_type_name"] == "std_msgs::msg::dds_::String_"
    assert len(info["schema_digest"]) == 64

    code, out, err = _run_cli(
        ["--domain-id", "210", "--discover-timeout", "0.05", "--output", "json", "doctor"],
        capsys,
    )
    assert code == 0, err
    doc = json.loads(out)
    assert doc["build_info"]["dclpy_version"] == "1.0.0"
    assert doc["build_info"]["dmw_version"] == "1.0.0"
    assert doc["domain_id"] == 210
    assert doc["installed_interface_count"] >= 7


def _start_live_peer(domain_id: int):
    ctx = Context(domain_id=domain_id, runtime_mode=RuntimeMode.ROS2)
    node = Node("peer_node", context=ctx)
    node.declare_parameter("gain", 2.5)
    node.declare_parameter("label", "initial")
    ro_desc = ParameterDescriptor()
    ro_desc.read_only = True
    ro_desc.description = "immutable flag"
    node.declare_parameter("locked", 42, ro_desc)

    pub = node.create_publisher(String, "/peer_chatter", QoSProfile(depth=10))
    param_srv = ParameterServices(node)

    def on_add(req, resp):
        resp.sum = req.a + req.b
        return resp

    srv = node.create_service(AddTwoInts, "/peer_add", on_add)

    def on_goal(req):
        return GoalResponse.ACCEPT if req.order >= 0 else GoalResponse.REJECT

    def on_exec(handle):
        seq = [0, 1]
        for i in range(2, handle.request.order + 1):
            seq.append(seq[-1] + seq[-2])
            fb = Fibonacci.Feedback()
            fb.sequence = list(seq)
            handle.publish_feedback(fb)
            time.sleep(0.02)
        res = Fibonacci.Result()
        res.sequence = seq[: handle.request.order + 1]
        handle.succeed(res)
        return res

    act = ActionServer(node, Fibonacci, "/peer_fib", on_exec, goal_callback=on_goal)
    executor = SingleThreadedExecutor(ctx)
    executor.add_node(node)
    stop_ev = threading.Event()

    def spin_loop():
        while not stop_ev.is_set() and executor.state != dclpy.ExecutorState.STOPPED:
            executor.spin_once(0.02)

    thread = threading.Thread(target=spin_loop, daemon=True)
    thread.start()

    def cleanup():
        stop_ev.set()
        executor.request_shutdown()
        thread.join(timeout=5.0)
        executor.shutdown(timeout=5.0)
        act.close()
        srv.close()
        param_srv.close()
        pub.close()
        node.close()
        ctx.shutdown(timeout=5.0)

    return cleanup


def test_core_graph_service_action_param_e2e(capsys, tmp_path):
    dom = 211
    cleanup = _start_live_peer(dom)
    try:
        base = ["--domain-id", str(dom), "--discover-timeout", "0.35", "--timeout", "5.0", "--output", "json"]

        # 1. node list (hidden tool node filtered by default, visible with --include-hidden)
        code, out, err = _run_cli(base + ["node", "list"], capsys)
        assert code == 0, err
        nodes = json.loads(out)
        assert "/peer_node" in nodes
        assert not any("_dclcli_" in n for n in nodes)

        code, out, err = _run_cli(base + ["--include-hidden", "node", "list"], capsys)
        assert code == 0, err
        all_nodes = json.loads(out)
        assert any("_dclcli_" in n for n in all_nodes)

        # 2. node info
        code, out, err = _run_cli(base + ["node", "info", "/peer_node"], capsys)
        assert code == 0, err
        ninfo = json.loads(out)
        assert ninfo["node"] == "/peer_node"
        assert any(p["topic"] == "/peer_chatter" for p in ninfo["publishers"])
        assert "/peer_add" in ninfo["service_servers"]
        assert "/peer_fib" in ninfo["action_servers"]

        # 3. topic list & info
        code, out, err = _run_cli(base + ["topic", "list"], capsys)
        assert code == 0, err
        topics = json.loads(out)
        assert any(t["topic"] == "/peer_chatter" for t in topics)

        code, out, err = _run_cli(base + ["topic", "info", "/peer_chatter"], capsys)
        assert code == 0, err
        tinfo = json.loads(out)
        assert tinfo["publisher_count"] >= 1
        assert "std_msgs/msg/String" in tinfo["types"]

        # 4. service list, type, call
        code, out, err = _run_cli(base + ["service", "list"], capsys)
        assert code == 0, err
        assert "/peer_add" in json.loads(out)

        code, out, err = _run_cli(base + ["service", "type", "/peer_add"], capsys)
        assert code == 0, err
        assert "example_interfaces/srv/AddTwoInts" in json.loads(out)["types"]

        code, out, err = _run_cli(
            base + ["service", "call", "/peer_add", "example_interfaces/srv/AddTwoInts", "{a: 17, b: 25}"],
            capsys,
        )
        assert code == 0, err
        assert json.loads(out)["response"]["sum"] == 42

        # 5. action list, info, send_goal --feedback (NDJSON stream!)
        code, out, err = _run_cli(base + ["action", "list"], capsys)
        assert code == 0, err
        assert "/peer_fib" in json.loads(out)

        code, out, err = _run_cli(base + ["action", "info", "/peer_fib"], capsys)
        assert code == 0, err
        assert "/peer_node" in json.loads(out)["action_servers"]

        code, out, err = _run_cli(
            base
            + [
                "action",
                "send_goal",
                "/peer_fib",
                "example_interfaces/action/Fibonacci",
                "{order: 5}",
                "--feedback",
            ],
            capsys,
        )
        assert code == 0, err
        ndjson_lines = [json.loads(line) for line in out.strip().splitlines()]
        assert any(row["event"] == "feedback" for row in ndjson_lines)
        assert ndjson_lines[-1]["event"] == "result"
        assert ndjson_lines[-1]["accepted"] is True
        assert ndjson_lines[-1]["result"]["sequence"] == [0, 1, 1, 2, 3, 5]

        # 6. param list, get, describe, set (ok & read-only rejection), dump (atomic no-replace), load (atomic)
        code, out, err = _run_cli(base + ["param", "list", "/peer_node"], capsys)
        assert code == 0, err
        assert {"gain", "label", "locked"}.issubset(set(json.loads(out)))

        code, out, err = _run_cli(base + ["param", "get", "/peer_node", "gain"], capsys)
        assert code == 0, err
        assert json.loads(out)["value"] == pytest.approx(2.5)

        code, out, err = _run_cli(base + ["param", "describe", "/peer_node", "locked"], capsys)
        assert code == 0, err
        assert json.loads(out)["read_only"] is True

        code, out, err = _run_cli(base + ["param", "set", "/peer_node", "label", "updated"], capsys)
        assert code == 0, err
        assert json.loads(out)["successful"] is True

        # Read-only parameter rejection returns nonzero and reports reason!
        code, out, err = _run_cli(base + ["param", "set", "/peer_node", "locked", "99"], capsys)
        assert code == 6
        assert json.loads(out)["successful"] is False
        assert json.loads(out)["reason"]

        dump_file = tmp_path / "peer_params.yaml"
        code, out, err = _run_cli(
            base + ["param", "dump", "/peer_node", "--output-file", str(dump_file)], capsys
        )
        assert code == 0, err
        assert dump_file.is_file()

        # No-replace guarantee: second dump to same path MUST fail with exit 2
        code, out, err = _run_cli(
            base + ["param", "dump", "/peer_node", "--output-file", str(dump_file)], capsys
        )
        assert code == 2

        load_file = tmp_path / "load_params.yaml"
        load_file.write_text("/peer_node:\n  ros__parameters:\n    gain: 7.5\n    label: loaded\n", encoding="utf-8")
        code, out, err = _run_cli(
            base + ["param", "load", "/peer_node", str(load_file)], capsys
        )
        assert code == 0, err
        assert json.loads(out)["successful"] is True

        code, out, err = _run_cli(base + ["param", "get", "/peer_node", "gain"], capsys)
        assert code == 0 and json.loads(out)["value"] == pytest.approx(7.5)
    finally:
        cleanup()


def test_exit_codes_and_sigint_teardown(capsys):
    # Exit 2: invalid CLI argument / unknown payload field / integer overflow
    code, _, _ = _run_cli(["--timeout", "-1", "doctor"], capsys)
    assert code == 2

    code, _, _ = _run_cli(
        ["--domain-id", "212", "service", "call", "/s", "example_interfaces/srv/AddTwoInts", "{bogus: 1}"],
        capsys,
    )
    assert code == 2

    code, _, _ = _run_cli(
        [
            "--domain-id",
            "212",
            "service",
            "call",
            "/s",
            "example_interfaces/srv/AddTwoInts",
            "{a: 999999999999999999999999999999}",
        ],
        capsys,
    )
    assert code == 2

    # Exit 3: provider / target not found
    code, _, _ = _run_cli(["--domain-id", "212", "interface", "show", "no_pkg/msg/NoSuch"], capsys)
    assert code == 3

    code, _, _ = _run_cli(
        ["--domain-id", "212", "--discover-timeout", "0.05", "node", "info", "/does_not_exist"],
        capsys,
    )
    assert code == 3

    # Exit 4: timeout waiting for unavailable service
    code, _, _ = _run_cli(
        [
            "--domain-id",
            "212",
            "--timeout",
            "0.2",
            "service",
            "call",
            "/no_such_service",
            "example_interfaces/srv/AddTwoInts",
            "{a: 1, b: 2}",
        ],
        capsys,
    )
    assert code == 4

    # Exit 7: real subprocess SIGINT clean teardown
    env = os.environ.copy()
    proc = subprocess.Popen(
        [
            sys.executable,
            "-m",
            "dcl_cli",
            "--domain-id",
            "212",
            "--discover-timeout",
            "10.0",
            "node",
            "list",
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        env=env,
    )
    time.sleep(0.4)
    proc.send_signal(signal.SIGINT)
    out, err = proc.communicate(timeout=5.0)
    assert proc.returncode == 7, f"expected 7, got {proc.returncode}; out={out!r} err={err!r}"
