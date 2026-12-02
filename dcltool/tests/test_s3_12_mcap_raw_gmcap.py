"""S3-12 / G-MCAP acceptance tests: raw CDR bit-exact unknown-type replay + keyed companion metadata."""
from __future__ import annotations

import hashlib
import json
import os
import pathlib
import threading
import time

import pytest

import dclpy
from dclpy import (
    Context,
    DynamicValueBuilder,
    MemberPathElement,
    Node,
    QoSProfile,
    RuntimeMode,
    SingleThreadedExecutor,
    TopicIdentity,
    TypeArchive,
)

from dcl_cli.main import main as cli_main
from dcl_cli.mcap_codec import McapWriter, read_and_verify_mcap_fd, verify_path_identity_unchanged
from dcl_cli.runtime import qos_to_dict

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


def test_raw_cdr_unknown_type_bit_exact_record_and_cold_replay_and_raw_only_gate(capsys, tmp_path):
    assert FIXTURE_ARCHIVE.is_file()
    raw_arch = FIXTURE_ARCHIVE.read_bytes()
    arch_sha = hashlib.sha256(raw_arch).hexdigest()

    # 1. --raw-only MUST fail with exit 8 (Unsupported) when no RuntimeType is available
    code, _, _ = _run(
        [
            "--domain-id",
            "224",
            "--mode",
            "dds",
            "--discover-timeout",
            "0.05",
            "--timeout",
            "0.15",
            "record",
            "/no_runtime_type_topic",
            "--type",
            "/no_runtime_type_topic=std_msgs/msg/String",
            "--raw-only",
            "--output",
            str(tmp_path / "should_not_exist.mcap"),
        ],
        capsys,
    )
    assert code == 8
    assert not (tmp_path / "should_not_exist.mcap").exists()

    # 2. Live unknown-type generic publisher -> `dcl record --raw-only --keyed-topic` with rotation
    dom = 225
    ctx = Context(domain_id=dom, runtime_mode=RuntimeMode.DDS)
    node = Node("s312_gen_pub", context=ctx)
    exec_pub = SingleThreadedExecutor(ctx)
    exec_pub.add_node(node)
    rt = ctx.import_type_archive(TypeArchive.from_bytes(raw_arch))
    tid = TopicIdentity("/s312_unknown", rt.identity.wire_type_name)

    expected_payloads: list[bytes] = []
    for k in range(1, 5):
        b = DynamicValueBuilder.create(rt)
        b.set_bool([MemberPathElement.member(0)], (k % 2) == 0)
        b.set_string([MemberPathElement.member(5)], f"raw_exact_{k}")
        sample = rt.encode(tid, b.build())
        expected_payloads.append(bytes(sample.payload))

    gpub = node.create_generic_publisher("/s312_unknown", rt, QoSProfile(depth=32))
    stop_ev = threading.Event()
    idx_box = [0]

    def pump():
        while not stop_ev.is_set():
            payload = expected_payloads[idx_box[0] % len(expected_payloads)]
            idx_box[0] += 1
            owned = ctx.make_owned_payload(payload)
            gpub.publish(rt.make_data_sample(tid, owned))
            exec_pub.spin_once(0.01)
            time.sleep(0.02)

    t = threading.Thread(target=pump, daemon=True)
    t.start()
    try:
        out_mcap = tmp_path / "raw_keyed.mcap"
        profile_ref = "dcl-key-profile:v1:qualified-test"
        code, out, err = _run(
            [
                "--domain-id",
                str(dom),
                "--mode",
                "dds",
                "--discover-timeout",
                "0.25",
                "--output",
                "json",
                "record",
                "/s312_unknown",
                "--archive",
                f"/s312_unknown={FIXTURE_ARCHIVE}",
                "--raw-only",
                "--keyed-topic",
                "/s312_unknown",
                "--key-profile-ref",
                profile_ref,
                "--count",
                "6",
                "--max-file-bytes",
                "1600",
                "--output",
                str(out_mcap),
            ],
            capsys,
        )
        assert code == 0, err
        rec_doc = json.loads(out)
        assert rec_doc["written_data_records"] == 6
        assert rec_doc["topics"]["/s312_unknown"]["payload_kind"] == "raw_cdr"
        assert rec_doc["topics"]["/s312_unknown"]["keyed"] is True
        assert rec_doc["topics"]["/s312_unknown"]["archive_sha256"] == arch_sha
        files = rec_doc["files"]
        assert len(files) >= 2
    finally:
        stop_ev.set()
        exec_pub.request_shutdown()
        t.join(timeout=5.0)
        exec_pub.shutdown(timeout=5.0)
        gpub.close()
        node.close()
        ctx.shutdown(timeout=5.0)

    # Verify companion channel & zero-based per-segment ordinals in every rotated file
    recorded_raw_sequence: list[bytes] = []
    for f in files:
        fd = os.open(f, os.O_RDONLY)
        try:
            parsed = read_and_verify_mcap_fd(fd, f)
            data_ch = next(c for c in parsed.channels.values() if c.metadata.get("dcl.channel_kind") == "data")
            comp_ch = next(c for c in parsed.channels.values() if c.metadata.get("dcl.channel_kind") == "keyed_data_observation")
            assert data_ch.metadata["dcl.keyed"] == "true"
            assert comp_ch.metadata["dcl.observation_version"] == "1"
            # Verify strict Data + Companion interleaving and ordinal reset to 0 per segment
            expected_ord = 0
            i = 0
            while i < len(parsed.messages):
                m_data = parsed.messages[i]
                m_comp = parsed.messages[i + 1]
                assert m_data.channel_id == data_ch.id
                assert m_comp.channel_id == comp_ch.id
                obs = json.loads(m_comp.data.decode("utf-8"))
                assert obs["schema_version"] == 1
                assert obs["data_channel_id"] == data_ch.id
                assert obs["data_ordinal"] == str(expected_ord)
                assert obs["effective_key_profile_ref"] == profile_ref
                recorded_raw_sequence.append(m_data.data)
                expected_ord += 1
                i += 2
        finally:
            os.close(fd)

    # 3. Unapproved key profile MUST be rejected with exit 8 (Unsupported)!
    code, _, _ = _run(
        [
            "--domain-id",
            "226",
            "--mode",
            "dds",
            "--output",
            "json",
            "replay",
            *files,
            "--allow-keyed-profile",
            "other-incompatible-profile",
        ],
        capsys,
    )
    assert code == 8

    # 4. Cold unknown-type replay into clean subscriber -> BIT-EXACT raw CDR equality!
    rdom = 226
    rctx = Context(domain_id=rdom, runtime_mode=RuntimeMode.DDS)
    rnode = Node("s312_cold_sub", context=rctx)
    rexec = SingleThreadedExecutor(rctx)
    rexec.add_node(rnode)
    rrt = rctx.import_type_archive(TypeArchive.from_bytes(raw_arch))
    got_raw: list[bytes] = []
    got_tags: list[str] = []

    def on_cold_raw(sample: dclpy.SerializedSample) -> None:
        got_raw.append(bytes(sample.payload))
        dv = sample.decode(rrt)
        got_tags.append(dv.member("tag").as_string())

    rsub = rnode.create_generic_subscription("/s312_unknown", rrt, on_cold_raw, QoSProfile(depth=32))
    rstop = threading.Event()

    def rspin():
        while not rstop.is_set():
            rexec.spin_once(0.01)

    rt_thread = threading.Thread(target=rspin, daemon=True)
    rt_thread.start()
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
                "--allow-keyed-profile",
                profile_ref,
            ],
            capsys,
        )
        assert code == 0, err
        assert json.loads(out)["sent_data_records"] == 6
        deadline = time.monotonic() + 2.0
        while len(got_raw) < 6 and time.monotonic() < deadline:
            time.sleep(0.02)
        assert got_raw == recorded_raw_sequence  # BIT-EXACT raw CDR equality!
        assert all(tag.startswith("raw_exact_") for tag in got_tags)
    finally:
        rstop.set()
        rexec.request_shutdown()
        rt_thread.join(timeout=5.0)
        rexec.shutdown(timeout=5.0)
        rsub.close()
        rnode.close()
        rctx.shutdown(timeout=5.0)


def _write_synthetic_gmcap(
    path: pathlib.Path,
    *,
    raw_arch: bytes,
    sample_bytes: bytes,
    records: list[tuple[str, Any]],
) -> None:
    arch_sha = hashlib.sha256(raw_arch).hexdigest()
    with path.open("wb") as fh:
        w = McapWriter(fh, profile="dcl-dds", library="dcl-test/1.0")
        data_cid = w.register_channel(
            "/gmcap_test",
            "cdr",
            0,
            {
                "dcl.channel_kind": "data",
                "dcl.payload_kind": "raw_cdr",
                "dcl.mode": "DDS",
                "dcl.wire_type": "DclArchOuter",
                "dcl.keyed": "true",
                "dcl.archive_sha256": arch_sha,
                "dcl.archive_format": "1.0",
                "dcl.archive_codec": "fastdds2-ddscdr-le",
                "dcl.provider_schema_sha256": "",
                "dcl.representation": "XCDR1",
                "dcl.qos_json": json.dumps(qos_to_dict(QoSProfile(depth=10)), sort_keys=True),
            },
        )
        comp_cid = w.register_channel(
            "/_dcl/keyed_data_observation",
            "json",
            0,
            {
                "dcl.channel_kind": "keyed_data_observation",
                "dcl.observation_version": "1",
                "dcl.mode": "DDS",
            },
        )
        life_cid = w.register_channel(
            "/_dcl/lifecycle",
            "json",
            0,
            {"dcl.channel_kind": "lifecycle", "dcl.mode": "DDS"},
        )
        w.add_attachment(
            log_time=1,
            create_time=1,
            name=f"dcl/type/{arch_sha}.dclt",
            media_type="application/octet-stream",
            data=raw_arch,
        )
        t = 1_000_000_000
        for seq, (kind, payload) in enumerate(records, start=1):
            t += 1_000_000
            if kind == "data":
                w.add_message(channel_id=data_cid, sequence=seq, log_time=t, publish_time=t, data=sample_bytes)
            elif kind == "comp":
                obj = dict(payload)
                obj.setdefault("data_channel_id", data_cid)
                w.add_message(
                    channel_id=comp_cid,
                    sequence=seq,
                    log_time=t,
                    publish_time=t,
                    data=json.dumps(obj).encode("utf-8"),
                )
            elif kind == "lifecycle":
                w.add_message(
                    channel_id=life_cid,
                    sequence=seq,
                    log_time=t,
                    publish_time=t,
                    data=json.dumps(payload).encode("utf-8"),
                )
        w.finish()


def test_gmcap_strict_negative_matrix_toctou_and_lifecycle_skip(capsys, tmp_path):
    raw_arch = FIXTURE_ARCHIVE.read_bytes()
    # Generate one valid CDR payload for DclArchOuter
    ctx = Context(domain_id=227, runtime_mode=RuntimeMode.DDS)
    try:
        rt = ctx.import_type_archive(TypeArchive.from_bytes(raw_arch))
        sample_bytes = bytes(
            rt.encode(TopicIdentity("/gmcap_test", "DclArchOuter"), DynamicValueBuilder.create(rt).build()).payload
        )
    finally:
        ctx.shutdown(timeout=5.0)

    def valid_obs(ordinal: str, **overrides):
        base = {
            "schema_version": 1,
            "data_ordinal": ordinal,
            "native_instance_handle_valid": False,
            "native_instance_handle": None,
            "key_hash_valid": True,
            "key_hash": "ab" * 16,
            "full_key_valid": False,
            "canonical_key_bytes": None,
            "effective_key_profile_ref": "prof-v1",
        }
        base.update(overrides)
        return base

    # 1. Missing companion after keyed Data -> REJECTED (exit 6)
    f_missing = tmp_path / "missing_comp.mcap"
    _write_synthetic_gmcap(f_missing, raw_arch=raw_arch, sample_bytes=sample_bytes, records=[("data", None)])
    code, _, _ = _run(["--domain-id", "227", "--mode", "dds", "replay", str(f_missing)], capsys)
    assert code == 6

    # 2. Duplicate companion -> REJECTED (exit 6)
    f_dup = tmp_path / "dup_comp.mcap"
    _write_synthetic_gmcap(
        f_dup,
        raw_arch=raw_arch,
        sample_bytes=sample_bytes,
        records=[("data", None), ("comp", valid_obs("0")), ("comp", valid_obs("0"))],
    )
    code, _, _ = _run(["--domain-id", "227", "--mode", "dds", "replay", str(f_dup)], capsys)
    assert code == 6

    # 3. Orphan companion without preceding Data -> REJECTED (exit 6)
    f_orphan = tmp_path / "orphan_comp.mcap"
    _write_synthetic_gmcap(
        f_orphan,
        raw_arch=raw_arch,
        sample_bytes=sample_bytes,
        records=[("comp", valid_obs("0"))],
    )
    code, _, _ = _run(["--domain-id", "227", "--mode", "dds", "replay", str(f_orphan)], capsys)
    assert code == 6

    # 4. Out-of-order / skipped ordinal -> REJECTED (exit 6)
    f_ord = tmp_path / "bad_ord.mcap"
    _write_synthetic_gmcap(
        f_ord,
        raw_arch=raw_arch,
        sample_bytes=sample_bytes,
        records=[("data", None), ("comp", valid_obs("0")), ("data", None), ("comp", valid_obs("2"))],
    )
    code, _, _ = _run(["--domain-id", "227", "--mode", "dds", "replay", str(f_ord)], capsys)
    assert code == 6

    # 5. full_key_valid=True without key_hash_valid=True -> REJECTED (exit 6)
    f_badfk = tmp_path / "bad_fk.mcap"
    _write_synthetic_gmcap(
        f_badfk,
        raw_arch=raw_arch,
        sample_bytes=sample_bytes,
        records=[
            ("data", None),
            (
                "comp",
                valid_obs(
                    "0",
                    key_hash_valid=False,
                    key_hash=None,
                    full_key_valid=True,
                    canonical_key_bytes="0102",
                ),
            ),
        ],
    )
    code, _, _ = _run(["--domain-id", "227", "--mode", "dds", "replay", str(f_badfk)], capsys)
    assert code == 6

    # 6. Lifecycle (Dispose) record: Data sent, lifecycle skipped + reported + exit 8 (Unsupported)!
    f_life = tmp_path / "with_lifecycle.mcap"
    _write_synthetic_gmcap(
        f_life,
        raw_arch=raw_arch,
        sample_bytes=sample_bytes,
        records=[
            ("data", None),
            ("comp", valid_obs("0")),
            (
                "lifecycle",
                {
                    "channel_id": 1,
                    "kind": "dispose",
                    "key_hash_valid": True,
                    "key_hash": "ab" * 16,
                    "full_key_valid": False,
                    "canonical_key_bytes": None,
                },
            ),
        ],
    )
    code, out, _ = _run(
        [
            "--domain-id",
            "227",
            "--mode",
            "dds",
            "--discover-timeout",
            "0.05",
            "--output",
            "json",
            "replay",
            str(f_life),
            "--allow-keyed-profile",
            "prof-v1",
        ],
        capsys,
    )
    assert code == 8
    rep_doc = json.loads(out)
    assert rep_doc["sent_data_records"] == 1
    assert rep_doc["skipped_lifecycle_records"] == 1
    assert rep_doc["lifecycle_events"][0]["kind"] == "dispose"

    # 7. TOCTOU path replacement detection
    fd = os.open(str(f_life), os.O_RDONLY)
    try:
        parsed = read_and_verify_mcap_fd(fd, str(f_life))
    finally:
        os.close(fd)
    verify_path_identity_unchanged(str(f_life), parsed.file_identity)
    # Replace path atomically with a new inode
    replacement = tmp_path / "replaced.mcap"
    replacement.write_bytes(f_life.read_bytes())
    os.replace(str(replacement), str(f_life))
    with pytest.raises(Exception, match="TOCTOU"):
        verify_path_identity_unchanged(str(f_life), parsed.file_identity)
