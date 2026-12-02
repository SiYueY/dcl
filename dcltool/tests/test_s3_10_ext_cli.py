"""S3-10 acceptance tests: idl/keys/echo/pub/hz/bw/latency/loss/node stats."""
from __future__ import annotations

import json
import pathlib
import threading
import time

import dclpy
from dclpy import (
    Context,
    DynamicValueBuilder,
    Node,
    QoSProfile,
    RuntimeMode,
    SingleThreadedExecutor,
    TopicIdentity,
    TypeArchive,
)
from std_msgs_dclpy.msg import String

from dcl_cli.main import main as cli_main

FIXTURE_ARCHIVE = (
    pathlib.Path(__file__).resolve().parents[2]
    / "dclpy"
    / "tests"
    / "unit"
    / "fixtures"
    / "dcl_arch_outer.dclta"
)


def _run(args: list[str], capsys) -> tuple[int, str, str]:
    code = cli_main(args)
    cap = capsys.readouterr()
    return code, cap.out, cap.err


def test_idl_and_keys_cold_and_unverified_rejected(capsys):
    assert FIXTURE_ARCHIVE.is_file()
    base = ["--domain-id", "215", "--mode", "dds", "--output", "json"]

    # Verified cold TypeArchive -> IDL & Keys work cleanly
    code, out, err = _run(
        base + ["topic", "idl", "/arch_topic", "--archive", str(FIXTURE_ARCHIVE)], capsys
    )
    assert code == 0, err
    idl_doc = json.loads(out)
    assert idl_doc["wire_type_name"] == "DclArchOuter"
    assert "DclArchOuter" in idl_doc["idl"]

    code, out, err = _run(
        base + ["topic", "keys", "/arch_topic", "--archive", str(FIXTURE_ARCHIVE)], capsys
    )
    assert code == 0, err
    keys_doc = json.loads(out)
    assert keys_doc["wire_type_name"] == "DclArchOuter"
    assert isinstance(keys_doc["keyed"], bool)
    assert isinstance(keys_doc["key_members"], list)

    # Unresolvable topic MUST fail honestly (NEVER fabricate IDL or keys!)
    code, _, _ = _run(
        base + ["--discover-timeout", "0.05", "--timeout", "0.2", "topic", "keys", "/no_such_topic"],
        capsys,
    )
    assert code in (3, 4)


def test_typed_and_generic_echo_pub_hz_bw(capsys):
    dom = 216
    ctx = Context(domain_id=dom, runtime_mode=RuntimeMode.DDS)
    node = Node("s310_peer", context=ctx)
    executor = SingleThreadedExecutor(ctx)
    executor.add_node(node)

    # 1. Typed publisher for std_msgs/msg/String
    typed_pub = node.create_publisher(String, "/s310_typed", QoSProfile(depth=20))
    # 2. Generic unknown-type publisher using cold TypeArchive (no static provider!)
    archive = TypeArchive.from_bytes(FIXTURE_ARCHIVE.read_bytes())
    rt = ctx.import_type_archive(archive)
    dv = DynamicValueBuilder.create(rt).build()
    gen_tid = TopicIdentity("/s310_unknown", rt.identity.wire_type_name)
    gen_sample = rt.encode(gen_tid, dv)
    gen_pub = node.create_generic_publisher("/s310_unknown", rt, QoSProfile(depth=20))

    # Typed subscriber to verify `dcl topic pub`
    got_from_cli: list[str] = []
    sub_from_cli = node.create_subscription(
        String, "/s310_cli_pub", lambda m: got_from_cli.append(m.data), QoSProfile(depth=10)
    )

    stop_ev = threading.Event()

    def pump():
        i = 0
        while not stop_ev.is_set():
            i += 1
            typed_pub.publish(String(data=f"msg_{i}"))
            gen_pub.publish(gen_sample)
            executor.spin_once(0.02)
            time.sleep(0.03)

    t = threading.Thread(target=pump, daemon=True)
    t.start()
    try:
        base = ["--domain-id", str(dom), "--mode", "dds", "--discover-timeout", "0.25", "--timeout", "4.0", "--output", "json"]

        # Typed echo prefers static provider
        code, out, err = _run(base + ["topic", "echo", "/s310_typed", "--count", "2"], capsys)
        assert code == 0, err
        rows = [json.loads(line) for line in out.strip().splitlines()]
        assert len(rows) == 2
        assert rows[0]["mode"] == "typed"
        assert rows[0]["data"]["data"].startswith("msg_")

        # Unknown-type echo via generic RuntimeType + explicit decode!
        code, out, err = _run(
            base + ["topic", "echo", "/s310_unknown", "--archive", str(FIXTURE_ARCHIVE), "--count", "2"],
            capsys,
        )
        assert code == 0, err
        grows = [json.loads(line) for line in out.strip().splitlines()]
        assert len(grows) == 2
        assert grows[0]["mode"] == "generic"
        assert isinstance(grows[0]["data"], dict)

        # Unknown-type echo --raw returns base64 CDR without implicit decode
        code, out, err = _run(
            base
            + [
                "topic",
                "echo",
                "/s310_unknown",
                "--archive",
                str(FIXTURE_ARCHIVE),
                "--raw",
                "--count",
                "1",
            ],
            capsys,
        )
        assert code == 0, err
        rrow = json.loads(out.strip())
        assert rrow["mode"] == "generic"
        assert rrow["byte_length"] == len(gen_sample.payload)

        # Typed `dcl topic pub` delivers to live subscriber
        code, out, err = _run(
            base
            + [
                "topic",
                "pub",
                "/s310_cli_pub",
                "std_msgs/msg/String",
                "{data: hello_from_cli}",
                "--times",
                "3",
                "--rate",
                "20",
            ],
            capsys,
        )
        assert code == 0, err
        assert json.loads(out)["published_count"] == 3
        deadline = time.monotonic() + 2.0
        while not got_from_cli and time.monotonic() < deadline:
            time.sleep(0.02)
        assert "hello_from_cli" in got_from_cli

        # `dcl topic hz` and `dcl topic bw`
        code, out, err = _run(base + ["topic", "hz", "/s310_typed", "--count", "5"], capsys)
        assert code == 0, err
        hz_doc = json.loads(out)
        assert hz_doc["sample_count"] >= 5 and hz_doc["average_rate_hz"] > 1.0

        code, out, err = _run(
            base + ["topic", "bw", "/s310_unknown", "--archive", str(FIXTURE_ARCHIVE), "--count", "5"],
            capsys,
        )
        assert code == 0, err
        bw_doc = json.loads(out)
        assert bw_doc["mode"] == "generic"
        assert bw_doc["sample_count"] >= 5 and bw_doc["bytes_per_sec"] > 0.0
    finally:
        stop_ev.set()
        executor.request_shutdown()
        t.join(timeout=5.0)
        executor.shutdown(timeout=5.0)
        sub_from_cli.close()
        gen_pub.close()
        typed_pub.close()
        node.close()
        ctx.shutdown(timeout=5.0)


def test_observability_latency_loss_and_node_stats_honest_availability(capsys):
    # Disabled statistics MUST report NOT_ENABLED or UNSUPPORTED (never fabricate data!)
    base = ["--domain-id", "217", "--discover-timeout", "0.05", "--output", "json"]

    code, out, err = _run(base + ["topic", "latency", "/t"], capsys)
    assert code == 0, err
    lat = json.loads(out)
    assert lat["statistics_enabled"] is False
    assert lat["history_latency"]["availability"] in ("NOT_ENABLED", "UNSUPPORTED")
    assert lat["history_latency"]["samples"] == []

    code, out, err = _run(base + ["topic", "loss", "/t"], capsys)
    assert code == 0, err
    loss = json.loads(out)
    assert loss["rtps_packets_lost"]["availability"] in ("NOT_ENABLED", "UNSUPPORTED")

    code, out, err = _run(base + ["node", "stats", "/n"], capsys)
    assert code == 0, err
    st = json.loads(out)
    assert st["metrics"]["data_count"]["availability"] in ("NOT_ENABLED", "UNSUPPORTED")

    # Enabled statistics: returns valid MetricAvailability (UNSUPPORTED/NO_DATA/AVAILABLE) honestly
    code, out, err = _run(base + ["--enable-statistics", "topic", "latency", "/t"], capsys)
    assert code == 0, err
    lat_on = json.loads(out)
    assert lat_on["statistics_enabled"] is True
    assert lat_on["history_latency"]["availability"] in (
        "AVAILABLE",
        "INSUFFICIENT_DATA",
        "STALE",
        "UNSUPPORTED",
    )
