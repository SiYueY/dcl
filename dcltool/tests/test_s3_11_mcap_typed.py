"""S3-11 acceptance tests: MCAP typed_reencoded record/replay, queue, rotation, CRC, SIGINT."""
from __future__ import annotations

import json
import os
import pathlib
import signal
import subprocess
import sys
import threading
import time

from dclpy import Context, Node, QoSProfile, RuntimeMode, SingleThreadedExecutor
from std_msgs_dclpy.msg import String

from dcl_cli.main import main as cli_main
from dcl_cli.mcap_codec import read_and_verify_mcap_fd


def _run(args: list[str], capsys) -> tuple[int, str, str]:
    code = cli_main(args)
    cap = capsys.readouterr()
    return code, cap.out, cap.err


def test_typed_record_rotation_replay_and_no_replace(capsys, tmp_path):
    dom = 220
    ctx = Context(domain_id=dom, runtime_mode=RuntimeMode.DDS)
    node = Node("s311_peer", context=ctx)
    executor = SingleThreadedExecutor(ctx)
    executor.add_node(node)
    pub = node.create_publisher(String, "/s311_chatter", QoSProfile(depth=64))

    stop_ev = threading.Event()
    sent_counter = [0]

    def pump():
        while not stop_ev.is_set():
            sent_counter[0] += 1
            pub.publish(String(data=f"typed_sample_{sent_counter[0]:03d}"))
            executor.spin_once(0.01)
            time.sleep(0.02)

    t = threading.Thread(target=pump, daemon=True)
    t.start()
    try:
        out_mcap = tmp_path / "typed_rec.mcap"
        base = ["--domain-id", str(dom), "--mode", "dds", "--discover-timeout", "0.25", "--output", "json"]

        # 1. Record with rotation (--max-file-bytes 350 forces >= 2 segments!)
        code, out, err = _run(
            base
            + [
                "record",
                "/s311_chatter",
                "--output",
                str(out_mcap),
                "--type",
                "/s311_chatter=std_msgs/msg/String",
                "--count",
                "8",
                "--max-file-bytes",
                "350",
            ],
            capsys,
        )
        assert code == 0, err
        rec_doc = json.loads(out)
        assert rec_doc["written_data_records"] == 8
        assert rec_doc["dropped_records"] == 0
        assert rec_doc["topics"]["/s311_chatter"]["payload_kind"] == "typed_reencoded"
        assert len(rec_doc["topics"]["/s311_chatter"]["provider_schema_sha256"]) == 64
        assert rec_doc["topics"]["/s311_chatter"]["archive_sha256"] is None
        files = rec_doc["files"]
        assert len(files) >= 2
        for f in files:
            assert pathlib.Path(f).is_file()
            assert not pathlib.Path(f + ".partial").exists()
            fd = os.open(f, os.O_RDONLY)
            try:
                parsed = read_and_verify_mcap_fd(fd, f)
                assert parsed.header.profile == "dcl-dds"
            finally:
                os.close(fd)
            # Cross-verify wire compliance with official mcap==1.3.0 library when available!
            try:
                from mcap.reader import make_reader as official_make_reader
                with open(f, "rb") as mf:
                    reader = official_make_reader(mf, validate_crcs=True)
                    summary = reader.get_summary()
                    assert summary is not None and summary.statistics is not None
                    assert summary.statistics.message_count >= 1
            except ImportError:
                pass

        # 2. No-replace guarantee on existing segment destination
        code, _, _ = _run(
            base
            + [
                "record",
                "/s311_chatter",
                "--output",
                str(out_mcap),
                "--type",
                "/s311_chatter=std_msgs/msg/String",
                "--count",
                "1",
                "--max-file-bytes",
                "350",
            ],
            capsys,
        )
        assert code == 2
    finally:
        stop_ev.set()
        executor.request_shutdown()
        t.join(timeout=5.0)
        executor.shutdown(timeout=5.0)
        pub.close()
        node.close()
        ctx.shutdown(timeout=5.0)

    # 3. Replay all rotated segments into a fresh subscriber on clean domain!
    rdom = 221
    rctx = Context(domain_id=rdom, runtime_mode=RuntimeMode.DDS)
    rnode = Node("s311_sub", context=rctx)
    rexec = SingleThreadedExecutor(rctx)
    rexec.add_node(rnode)
    replayed: list[str] = []
    rsub = rnode.create_subscription(
        String, "/s311_chatter", lambda m: replayed.append(m.data), QoSProfile(depth=64)
    )
    rstop = threading.Event()

    def rspin():
        while not rstop.is_set():
            rexec.spin_once(0.01)

    rt = threading.Thread(target=rspin, daemon=True)
    rt.start()
    try:
        code, out, err = _run(
            [
                "--domain-id",
                str(rdom),
                "--mode",
                "dds",
                "--discover-timeout",
                "0.3",
                "--output",
                "json",
                "replay",
                *files,
                "--rate",
                "10.0",
            ],
            capsys,
        )
        assert code == 0, err
        rep_doc = json.loads(out)
        assert rep_doc["sent_data_records"] == 8
        deadline = time.monotonic() + 2.0
        while len(replayed) < 8 and time.monotonic() < deadline:
            time.sleep(0.02)
        assert len(replayed) == 8
        assert all(s.startswith("typed_sample_") for s in replayed)
    finally:
        rstop.set()
        rexec.request_shutdown()
        rt.join(timeout=5.0)
        rexec.shutdown(timeout=5.0)
        rsub.close()
        rnode.close()
        rctx.shutdown(timeout=5.0)

    # 4. Negative checks: mode mismatch, .partial rejected, CRC corruption rejected!
    code, _, _ = _run(
        ["--domain-id", str(rdom), "--mode", "ros2", "--output", "json", "replay", files[0]],
        capsys,
    )
    assert code == 5  # TypeMismatchError for mode mismatch!

    partial_copy = tmp_path / "unfinished.mcap.partial"
    partial_copy.write_bytes(pathlib.Path(files[0]).read_bytes())
    code, _, _ = _run(
        ["--domain-id", str(rdom), "--mode", "dds", "--output", "json", "replay", str(partial_copy)],
        capsys,
    )
    assert code == 6

    corrupt = tmp_path / "corrupt.mcap"
    raw = bytearray(pathlib.Path(files[0]).read_bytes())
    raw[len(raw) // 2] ^= 0xFF
    corrupt.write_bytes(raw)
    code, _, _ = _run(
        ["--domain-id", str(rdom), "--mode", "dds", "--output", "json", "replay", str(corrupt)],
        capsys,
    )
    assert code == 6


def test_record_sigint_clean_finalize_and_exit_7(tmp_path):
    out_mcap = tmp_path / "sigint_rec.mcap"
    proc = subprocess.Popen(
        [
            sys.executable,
            "-m",
            "dcl_cli",
            "--domain-id",
            "222",
            "--mode",
            "dds",
            "--discover-timeout",
            "0.05",
            "--output",
            "json",
            "record",
            "/s311_idle",
            "--type",
            "/s311_idle=std_msgs/msg/String",
            "--output",
            str(out_mcap),
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    time.sleep(0.5)
    proc.send_signal(signal.SIGINT)
    out, err = proc.communicate(timeout=5.0)
    assert proc.returncode == 7, f"expected 7, got {proc.returncode}; out={out!r} err={err!r}"
    assert out_mcap.is_file()
    assert not pathlib.Path(str(out_mcap) + ".partial").exists()
    fd = os.open(str(out_mcap), os.O_RDONLY)
    try:
        parsed = read_and_verify_mcap_fd(fd, str(out_mcap))
        assert parsed.header.profile == "dcl-dds"
    finally:
        os.close(fd)
