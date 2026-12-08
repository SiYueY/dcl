"""Real Provider record/replay, rotation, timestamps, mode and partial failures."""

import json
import signal
import subprocess
import sys
import threading
import time
from contextlib import contextmanager
from pathlib import Path

from dcl_cli.main import main
from dcl_cli.mcap_io import McapStream
from mcap.reader import NonSeekingReader
from std_msgs_dclpy.msg import String

import dclpy


@contextmanager
def peer(domain):
    context = dclpy.Context(domain_id=domain, runtime_mode=dclpy.RuntimeMode.DDS)
    node = context.create_node(
        "provider_peer", enable_parameter_services=False, enable_parameter_events=False
    )
    executor = dclpy.SingleThreadedExecutor(context)
    executor.add_node(node)
    publisher = node.create_publisher(String, "/recorded", dclpy.Qos.keep_last(64))
    stop = threading.Event()
    sending = threading.Event()
    sending.set()
    received = []
    subscription = node.create_subscription(
        String,
        "/recorded",
        lambda msg: received.append(msg.data),
        dclpy.Qos.keep_last(64),
    )
    errors = []

    def run():
        index = 0
        while not stop.is_set():
            if sending.is_set():
                index += 1
                try:
                    publisher.publish(String(data=f"payload-{index}"))
                except Exception as exc:
                    errors.append(str(exc))
                    return
            executor.spin_once(0.01)
            stop.wait(0.01)  # Publisher workload period, not a discovery barrier.

    thread = threading.Thread(target=run)
    thread.start()
    try:
        yield context, node, received, sending
    finally:
        stop.set()
        thread.join()
        subscription.close()
        publisher.close()
        node.close()
        executor.shutdown()
        context.shutdown()
        assert not errors, errors


def run_cli(arguments, capsys):
    code = main(arguments)
    captured = capsys.readouterr()
    return code, captured.out, captured.err


def test_live_record_rotation_replay_no_replace_and_late_crc_failure(tmp_path, capsys):
    base = [
        "--domain-id",
        "186",
        "--mode",
        "dds",
        "--output",
        "json",
        "--discover-timeout",
        "0.5",
    ]
    with peer(186) as (_, _, received, sending):
        output = tmp_path / "capture.mcap"
        command = base + [
            "record",
            "/recorded",
            "--output",
            str(output),
            "--type",
            "/recorded=std_msgs/msg/String",
            "--count",
            "6",
            "--duration",
            "3",
            "--max-file-bytes",
            "1",
        ]
        code, out, err = run_cli(command, capsys)
        assert code == 0, err
        result = json.loads(out)
        assert result["received"] >= 6 and result["enqueued"] == result["written"] == 6
        assert result["complete"] and not result["partial"] and result["failed"] == 0
        files = [Path(path) for path in result["files"]]
        assert len(files) == 6
        recorded = []
        for path in files:
            with path.open("rb") as file:
                stream = McapStream(file)
                list(stream.records())
                assert stream.integrity["data_crc"] == "validated_by_sdk"
            with path.open("rb") as file:
                messages = list(
                    NonSeekingReader(file, validate_crcs=True).iter_messages()
                )
                assert len(messages) == 1
                schema, channel, message = messages[0]
                assert (
                    schema.encoding == "ros2idl"
                    and channel.metadata["dcl.payload_kind"] == "typed_reencoded"
                )
                assert channel.metadata["dcl.mode"] == "dds"
                assert message.log_time > 0 and message.publish_time > 0
                recorded.append(message.data)
        original = output.read_bytes()
        code, _, _ = run_cli(command, capsys)
        assert code != 0 and output.read_bytes() == original
        sending.clear()
        received.clear()
        code, out, err = run_cli(
            base + ["replay", *[str(path) for path in files], "--rate", "1000"], capsys
        )
        assert code == 0, err
        result = json.loads(out)
        assert result["published"] == 6 and result["complete"] and not result["partial"]
        deadline = time.monotonic() + 2
        while len(received) < 6 and time.monotonic() < deadline:
            time.sleep(0.01)
        assert len(received) >= 6
        # Later data CRC failure is reported after successfully published data.
        damaged = bytearray(files[0].read_bytes())
        position = damaged.index(recorded[0])
        damaged[position + 8] ^= (
            1  # Change a String character, preserve CDR length/shape.
        )
        corrupt = tmp_path / "late-crc.mcap"
        corrupt.write_bytes(damaged)
        code, out, err = run_cli(base + ["replay", str(corrupt)], capsys)
        assert code != 0 and "crc validation failed" in err
        result = json.loads(out)
        assert result["published"] == 1 and result["partial"] and not result["complete"]
        # Mode is checked before creating a selected publisher.
        code, out, _ = run_cli(
            [
                "--domain-id",
                "186",
                "--mode",
                "ros2",
                "--output",
                "json",
                "replay",
                str(files[0]),
            ],
            capsys,
        )
        assert code == 5 and json.loads(out)["published"] == 0


def test_no_provider_and_retired_cli_surfaces_fail_explicitly(tmp_path, capsys):
    for args in (
        ["topic", "keys", "/x"],
        ["topic", "latency", "/x"],
        ["topic", "loss", "/x"],
        ["node", "stats", "/x"],
        ["topic", "echo", "/x", "--archive", "missing"],
        ["--enable-statistics", "node", "list"],
    ):
        code, _, _ = run_cli(args, capsys)
        assert code == 2
    code, _, err = run_cli(
        [
            "--domain-id",
            "187",
            "--mode",
            "dds",
            "--discover-timeout",
            "0.01",
            "record",
            "/x",
            "--type",
            "/x=absent/msg/Type",
            "--output",
            str(tmp_path / "missing.mcap"),
            "--duration",
            "0.1",
        ],
        capsys,
    )
    assert code == 3 and "provider" in err.lower()
    assert not (tmp_path / "missing.mcap").exists()


def test_sigint_finishes_a_complete_recording_with_exit_7(tmp_path):
    output = tmp_path / "interrupt.mcap"
    process = subprocess.Popen(
        [
            sys.executable,
            "-m",
            "dcl_cli",
            "--domain-id",
            "188",
            "--mode",
            "dds",
            "--discover-timeout",
            "0.01",
            "--output",
            "json",
            "record",
            "/empty",
            "--type",
            "/empty=std_msgs/msg/String",
            "--output",
            str(output),
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        deadline = time.monotonic() + 5
        while (
            time.monotonic() < deadline
            and not list(tmp_path.glob("*.partial"))
            and process.poll() is None
        ):
            time.sleep(0.01)
        assert process.poll() is None and list(tmp_path.glob("*.partial"))
        process.send_signal(signal.SIGINT)
        stdout, stderr = process.communicate(timeout=5)
        assert process.returncode == 7, stderr
        result = json.loads(stdout)
        assert result["interrupted"] and result["complete"] and not result["partial"]
        with output.open("rb") as file:
            stream = McapStream(file)
            list(stream.records())
            assert stream.integrity["complete"]
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()


def make_provider_file(path, *, metadata_changes=None, schema_text=None, samples=None):
    from dcl_cli.mcap_io import create_writer

    info = dclpy.describe_interface("std_msgs/msg/String")
    metadata = {
        "dcl.mode": "dds",
        "dcl.wire_type": info.wire_type_name,
        "dcl.canonical_name": info.canonical_name,
        "dcl.provider_schema_sha256": info.schema_digest,
        "dcl.representation": "xcdr1",
        "dcl.payload_kind": "typed_reencoded",
    }
    metadata.update(metadata_changes or {})
    if samples is None:
        with dclpy.Context(
            domain_id=189, runtime_mode=dclpy.RuntimeMode.DDS
        ) as context:
            sample = dclpy.serialize_message(
                String(data="identity"),
                dclpy.TopicIdentity("/identity", info.wire_type_name),
                context=context,
            )
            samples = [bytes(sample.payload)]
    with path.open("wb") as file:
        writer = create_writer(file)
        schema = writer.register_schema(
            info.schema_name,
            info.schema_encoding,
            (schema_text if schema_text is not None else info.schema_text).encode(),
        )
        channel = writer.register_channel("/identity", "cdr", schema, metadata)
        for index, data in enumerate(samples):
            writer.add_message(channel, 100 + index, data, 90 + index)
        writer.finish()
    return samples[0]


def test_provider_identity_schema_and_representation_mismatches(tmp_path, capsys):
    cases = [
        ({"dcl.mode": "ros2"}, None, 5),
        ({"dcl.wire_type": "wrong"}, None, 5),
        ({"dcl.provider_schema_sha256": "0" * 64}, None, 5),
        ({}, "different source", 5),
        ({"dcl.representation": "xcdr2"}, None, 8),
        ({"dcl.payload_kind": "unknown"}, None, 8),
        ({"dcl.canonical_name": "missing/msg/Type"}, None, 3),
        ({"dcl.mode": ""}, None, 6),
    ]
    for index, (changes, text, expected) in enumerate(cases):
        path = tmp_path / f"mismatch-{index}.mcap"
        make_provider_file(path, metadata_changes=changes, schema_text=text)
        code, out, err = run_cli(
            [
                "--domain-id",
                "189",
                "--mode",
                "dds",
                "--output",
                "json",
                "replay",
                str(path),
            ],
            capsys,
        )
        assert code == expected, err
        assert json.loads(out)["published"] == 0


def test_late_bad_cdr_partial_replay_and_input_change(tmp_path, capsys, monkeypatch):
    path = tmp_path / "late-cdr.mcap"
    first = make_provider_file(tmp_path / "valid.mcap")
    make_provider_file(path, samples=[first, b"\xff\xff\x00\x00"])
    code, out, err = run_cli(
        [
            "--domain-id",
            "189",
            "--mode",
            "dds",
            "--discover-timeout",
            "0.01",
            "--output",
            "json",
            "replay",
            str(path),
        ],
        capsys,
    )
    assert code != 0
    result = json.loads(out)
    assert result["published"] == 1 and result["partial"] and not result["complete"]
    # A file changed after metadata planning must not be published from.
    from dcl_cli import mcap_commands

    original = mcap_commands.McapStream.records
    mutated = False

    def changing(self):
        nonlocal mutated
        yield from original(self)
        if not self.validate_crcs and not mutated:
            mutated = True
            with (tmp_path / "valid.mcap").open("ab") as file:
                file.write(b"trailing change")

    monkeypatch.setattr(mcap_commands.McapStream, "records", changing)
    code, out, err = run_cli(
        [
            "--domain-id",
            "189",
            "--mode",
            "dds",
            "--output",
            "json",
            "replay",
            str(tmp_path / "valid.mcap"),
        ],
        capsys,
    )
    assert code != 0 and json.loads(out)["published"] == 0 and "changed" in err


def test_queue_byte_saturation_counts_drops_and_writer_failure_retains_partial(
    tmp_path, capsys, monkeypatch
):
    from dcl_cli import mcap_commands

    base = [
        "--domain-id",
        "190",
        "--mode",
        "dds",
        "--discover-timeout",
        "0.25",
        "--output",
        "json",
    ]
    with peer(190):
        output = tmp_path / "bounded.mcap"
        args = base + [
            "record",
            "/recorded",
            "--type",
            "/recorded=std_msgs/msg/String",
            "--output",
            str(output),
            "--duration",
            "0.25",
            "--queue-bytes",
            "1",
        ]
        code, out, err = run_cli(args, capsys)
        assert code == 0, err
        result = json.loads(out)
        assert result["received"] > 0 and result["dropped"] == result["received"]
        assert result["enqueued"] == result["written"] == result["failed"] == 0

        def failure(self, record):
            raise OSError("injected writer failure")

        monkeypatch.setattr(mcap_commands._Segments, "add", failure)
        output = tmp_path / "failed.mcap"
        code, out, err = run_cli(
            base
            + [
                "record",
                "/recorded",
                "--type",
                "/recorded=std_msgs/msg/String",
                "--output",
                str(output),
                "--duration",
                "1",
            ],
            capsys,
        )
        assert code == 6 and "injected writer failure" in err
        result = json.loads(out)
        assert result["partial"] and not result["complete"] and result["failed"] > 0
        assert not output.exists() and Path(result["partial_file"]).is_file()


def test_replay_qos_defaults_and_explicit_overrides(tmp_path, capsys):
    path = tmp_path / "qos-replay.mcap"
    make_provider_file(path)
    base = [
        "--domain-id",
        "191",
        "--mode",
        "dds",
        "--discover-timeout",
        "0.05",
        "--output",
        "json",
    ]
    code, out, err = run_cli(
        base + ["replay", str(path), "--transient-local", "--best-effort", "--depth", "12"],
        capsys,
    )
    assert code == 0, err
    doc = json.loads(out)
    assert doc["published"] == 1 and doc["complete"]
    eq = doc["effective_qos"]["/identity"]
    assert eq["durability"] == "TRANSIENT_LOCAL"
    assert eq["reliability"] == "BEST_EFFORT"
    assert eq["depth"] == 12

    code_bad, _, err_bad = run_cli(base + ["replay", str(path), "--depth", "0"], capsys)
    assert code_bad == 2 and "depth" in err_bad.lower()
