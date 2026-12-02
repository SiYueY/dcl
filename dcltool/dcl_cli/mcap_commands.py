"""MCAP typed & raw CDR record/replay + G-MCAP keyed companion metadata (S3-11 & S3-12)."""
from __future__ import annotations

import hashlib
import json
import os
import pathlib
import queue
import re
import threading
import time
from dataclasses import dataclass
from typing import Any

import dclpy
from dclpy.exceptions import (
    InvalidArgumentError,
    MiddlewareError,
    NotFoundError,
    TypeMismatchError,
    UnsupportedError,
)

from .commands_ext import _find_topic_wire_types, _try_resolve_static_provider
from .exit_codes import EXIT_INTERRUPTED, EXIT_OK, EXIT_RUNTIME, EXIT_UNSUPPORTED, ToolFailure
from .formatting import emit_result
from .mcap_codec import (
    McapChannel,
    McapFileContents,
    McapFormatError,
    McapWriter,
    read_and_verify_mcap_fd,
    verify_path_identity_unchanged,
)
from .runtime import SessionConfig, ToolSession, normalize_name, qos_to_dict

_DCL_PROFILE = "dcl-dds"
_DCL_LIBRARY = "dcl-cli/1.0.0"
_ARCHIVE_FORMAT = "1.0"
_ARCHIVE_CODEC = "fastdds2-ddscdr-le"
_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
_HEX32_RE = re.compile(r"^[0-9a-f]{32}$")
_EVEN_HEX_RE = re.compile(r"^(?:[0-9a-f]{2})*$")


def _detect_cdr_representation(cdr_bytes: bytes) -> str:
    if len(cdr_bytes) >= 2:
        # CDR encapsulation header: byte[1] 0x00/0x01 = CDR/XCDR1, 0x06..0x0B = XCDR2
        enc_id = cdr_bytes[1]
        if enc_id in (0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B):
            return "XCDR2"
    return "XCDR1"


def _parse_kv_overrides(items: list[str] | None) -> dict[str, str]:
    out: dict[str, str] = {}
    for item in items or []:
        if "=" not in item:
            raise InvalidArgumentError(f"Expected TOPIC=VALUE override, got '{item}'")
        k, v = item.split("=", 1)
        out[normalize_name(k)] = v
    return out


def _qos_from_json(raw: str) -> dclpy.QoSProfile:
    try:
        doc = json.loads(raw)
    except Exception as exc:
        raise McapFormatError(f"Invalid dcl.qos_json: {exc}") from exc
    if not isinstance(doc, dict):
        raise McapFormatError("dcl.qos_json must be a JSON object")
    hist = doc.get("history", {})
    kind_s = str(hist.get("kind", "keep_last")).upper()
    depth = int(hist.get("depth", 10))
    rel_s = str(doc.get("reliability", "reliable")).upper()
    dur_s = str(doc.get("durability", "volatile")).upper()
    liv_s = str(doc.get("liveliness", {}).get("kind", "automatic")).upper()
    try:
        history = getattr(dclpy.qos.HistoryPolicy, kind_s)
        reliability = getattr(dclpy.qos.ReliabilityPolicy, rel_s)
        durability = getattr(dclpy.qos.DurabilityPolicy, dur_s)
        liveliness = getattr(dclpy.qos.LivelinessPolicy, liv_s)
    except AttributeError as exc:
        raise UnsupportedError(f"Unrepresentable QoS policy in recording: {exc}") from exc

    def _parse_dur(d: Any) -> dclpy.qos.QosDuration:
        if not isinstance(d, dict):
            return dclpy.qos.QosDuration.system_default()
        k = d.get("kind", "system_default")
        if k == "infinite":
            return dclpy.qos.QosDuration.infinite()
        if k == "finite":
            return dclpy.qos.QosDuration.finite(int(d["nanoseconds"]))
        return dclpy.qos.QosDuration.system_default()

    return dclpy.QoSProfile(
        depth=depth if history == dclpy.qos.HistoryPolicy.KEEP_LAST else 0,
        history=history,
        reliability=reliability,
        durability=durability,
        liveliness=liveliness,
        deadline=_parse_dur(doc.get("deadline")),
        lifespan=_parse_dur(doc.get("lifespan")),
        liveliness_lease_duration=_parse_dur(doc.get("liveliness", {}).get("lease_duration")),
        max_blocking_time=_parse_dur(doc.get("max_blocking_time")),
    )


@dataclass
class _TopicCaptureSpec:
    topic: str
    payload_kind: str  # "raw_cdr" | "typed_reencoded"
    wire_type: str
    keyed: bool
    qos: dclpy.QoSProfile
    runtime_type: dclpy.RuntimeType | None = None
    archive_bytes: bytes | None = None
    archive_sha256: str = ""
    schema_name: str = ""
    schema_encoding: str = ""
    schema_data: bytes = b""
    provider_cls: type | None = None
    provider_schema_sha256: str = ""
    effective_key_profile_ref: str | None = None


@dataclass
class _QueueRecord:
    kind: str  # "data" | "lifecycle"
    topic: str
    log_time_ns: int
    publish_time_ns: int
    payload: bytes
    representation: str
    # Atomic companion metadata for keyed Data (G-MCAP) — NEVER split across drop or rotation!
    companion_observation: dict[str, Any] | None = None
    lifecycle_payload: dict[str, Any] | None = None

    def byte_weight(self) -> int:
        w = len(self.payload) + 64
        if self.companion_observation is not None:
            w += 256
        if self.lifecycle_payload is not None:
            w += 256
        return w


class _SegmentWriterOwner:
    """Single writer owner handling exclusive .partial, rotation, atomic no-replace publish, and G-MCAP."""

    def __init__(
        self,
        *,
        base_output: pathlib.Path,
        specs: dict[str, _TopicCaptureSpec],
        mode_name: str,
        domain_id: int,
        max_file_bytes: int | None,
        max_file_duration_sec: float | None,
        has_keyed: bool,
    ) -> None:
        self._base_output = base_output
        self._specs = specs
        self._mode_name = mode_name
        self._domain_id = domain_id
        self._max_file_bytes = max_file_bytes
        self._max_file_duration_sec = max_file_duration_sec
        self._has_keyed = has_keyed

        self._segment_idx = 0
        self._fh: Any = None
        self._writer: McapWriter | None = None
        self._partial_path: pathlib.Path | None = None
        self._final_path: pathlib.Path | None = None
        self._seg_start_mono = 0.0
        self._seg_start_epoch_ns = 0
        self._last_log_time_ns = 0
        self._clock_rollback_count = 0
        self._data_channel_ids: dict[str, int] = {}
        self._data_ordinals: dict[int, int] = {}
        self._companion_channel_id: int | None = None
        self._lifecycle_channel_id: int | None = None
        self._companion_seq = 0
        self._lifecycle_seq = 0
        self.published_files: list[str] = []
        self.written_data_records = 0
        self.written_lifecycle_records = 0
        self.error_count = 0

    def _segment_paths(self, index: int) -> tuple[pathlib.Path, pathlib.Path]:
        if index == 0 and self._max_file_bytes is None and self._max_file_duration_sec is None:
            final = self._base_output
        else:
            stem = self._base_output.stem
            suffix = self._base_output.suffix or ".mcap"
            final = self._base_output.with_name(f"{stem}_{index:04d}{suffix}")
        partial = final.with_name(final.name + ".partial")
        return partial, final

    def open_segment(self) -> None:
        partial, final = self._segment_paths(self._segment_idx)
        if final.exists():
            raise InvalidArgumentError(f"Destination MCAP file already exists (no-replace): {final}")
        partial.parent.mkdir(parents=True, exist_ok=True)
        try:
            fd = os.open(str(partial), os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o644)
        except FileExistsError as exc:
            raise MiddlewareError(f"Exclusive .partial already exists: {partial}") from exc
        self._fh = os.fdopen(fd, "wb")
        self._partial_path = partial
        self._final_path = final
        self._seg_start_mono = time.monotonic()
        self._seg_start_epoch_ns = time.time_ns()
        self._last_log_time_ns = 0
        self._data_channel_ids = {}
        self._data_ordinals = {}
        self._companion_seq = 0
        self._lifecycle_seq = 0

        w = McapWriter(self._fh, profile=_DCL_PROFILE, library=_DCL_LIBRARY)
        self._writer = w

        # Write schemas, channels, and TypeArchive attachments BEFORE any Message!
        written_archives: set[str] = set()
        for topic in sorted(self._specs.keys()):
            spec = self._specs[topic]
            if spec.schema_encoding and spec.schema_data:
                sid = w.register_schema(spec.schema_name, spec.schema_encoding, spec.schema_data)
            else:
                sid = 0
            meta = {
                "dcl.channel_kind": "data",
                "dcl.payload_kind": spec.payload_kind,
                "dcl.mode": self._mode_name,
                "dcl.wire_type": spec.wire_type,
                "dcl.keyed": "true" if spec.keyed else "false",
                "dcl.archive_sha256": spec.archive_sha256,
                "dcl.archive_format": _ARCHIVE_FORMAT if spec.archive_sha256 else "",
                "dcl.archive_codec": _ARCHIVE_CODEC if spec.archive_sha256 else "",
                "dcl.provider_schema_sha256": spec.provider_schema_sha256,
                "dcl.representation": "XCDR1",
                "dcl.qos_json": json.dumps(qos_to_dict(spec.qos), sort_keys=True),
            }
            cid = w.register_channel(topic, "cdr", sid, meta)
            self._data_channel_ids[topic] = cid
            self._data_ordinals[cid] = 0

            if spec.archive_bytes and spec.archive_sha256 not in written_archives:
                now_ns = time.time_ns()
                w.add_attachment(
                    log_time=now_ns,
                    create_time=now_ns,
                    name=f"dcl/type/{spec.archive_sha256}.dclt",
                    media_type="application/octet-stream",
                    data=spec.archive_bytes,
                )
                written_archives.add(spec.archive_sha256)

        if self._has_keyed:
            self._companion_channel_id = w.register_channel(
                "/_dcl/keyed_data_observation",
                "json",
                0,
                {
                    "dcl.channel_kind": "keyed_data_observation",
                    "dcl.observation_version": "1",
                    "dcl.mode": self._mode_name,
                },
            )
        else:
            self._companion_channel_id = None

        self._lifecycle_channel_id = w.register_channel(
            "/_dcl/lifecycle",
            "json",
            0,
            {
                "dcl.channel_kind": "lifecycle",
                "dcl.mode": self._mode_name,
            },
        )

    def _clamp_log_time(self, raw_ns: int) -> int:
        if raw_ns < self._last_log_time_ns:
            self._clock_rollback_count += 1
            return self._last_log_time_ns
        self._last_log_time_ns = raw_ns
        return raw_ns

    def _should_rotate(self) -> bool:
        if self._writer is None:
            return False
        if self._max_file_bytes is not None and self._writer.bytes_written >= self._max_file_bytes:
            return True
        if (
            self._max_file_duration_sec is not None
            and (time.monotonic() - self._seg_start_mono) >= self._max_file_duration_sec
        ):
            return True
        return False

    def write_record(self, rec: _QueueRecord, *, dropped_so_far: int) -> None:
        if self._writer is None:
            self.open_segment()
        # Rotate ONLY at complete (Data + companion observation) boundary!
        if self.written_data_records > 0 and self._should_rotate():
            self.finalize_segment(dropped_records=dropped_so_far)
            self._segment_idx += 1
            self.open_segment()

        assert self._writer is not None
        log_ns = self._clamp_log_time(rec.log_time_ns)
        pub_ns = rec.publish_time_ns if rec.publish_time_ns >= 0 else log_ns

        if rec.kind == "data":
            cid = self._data_channel_ids[rec.topic]
            ordinal = self._data_ordinals[cid]
            self._data_ordinals[cid] = ordinal + 1
            self._writer.add_message(
                channel_id=cid,
                sequence=ordinal & 0xFFFFFFFF,
                log_time=log_ns,
                publish_time=pub_ns,
                data=rec.payload,
            )
            self.written_data_records += 1

            spec = self._specs[rec.topic]
            if spec.keyed:
                assert self._companion_channel_id is not None
                obs = dict(rec.companion_observation or {})
                obs["schema_version"] = 1
                obs["data_channel_id"] = cid
                obs["data_ordinal"] = str(ordinal)
                obs.setdefault("native_instance_handle_valid", False)
                obs.setdefault("native_instance_handle", None)
                obs.setdefault("key_hash_valid", False)
                obs.setdefault("key_hash", None)
                obs.setdefault("full_key_valid", False)
                obs.setdefault("canonical_key_bytes", None)
                obs.setdefault("effective_key_profile_ref", spec.effective_key_profile_ref)
                obs_bytes = json.dumps(obs, sort_keys=True, separators=(",", ":")).encode("utf-8")
                self._companion_seq += 1
                self._writer.add_message(
                    channel_id=self._companion_channel_id,
                    sequence=self._companion_seq,
                    log_time=log_ns,
                    publish_time=log_ns,
                    data=obs_bytes,
                )
        elif rec.kind == "lifecycle":
            assert self._lifecycle_channel_id is not None
            cid = self._data_channel_ids.get(rec.topic, 0)
            body = dict(rec.lifecycle_payload or {})
            body["channel_id"] = cid
            body_bytes = json.dumps(body, sort_keys=True, separators=(",", ":")).encode("utf-8")
            self._lifecycle_seq += 1
            self._writer.add_message(
                channel_id=self._lifecycle_channel_id,
                sequence=self._lifecycle_seq,
                log_time=log_ns,
                publish_time=pub_ns,
                data=body_bytes,
            )
            self.written_lifecycle_records += 1

    def finalize_segment(self, *, dropped_records: int) -> None:
        if self._writer is None or self._fh is None or self._partial_path is None or self._final_path is None:
            return
        try:
            self._writer.add_metadata(
                "dcl.recording",
                {
                    "format": "1",
                    "source_revision": "1.0.0",
                    "mode": self._mode_name,
                    "domain": str(self._domain_id),
                    "start_time_ns": str(self._seg_start_epoch_ns),
                    "dropped_records": str(dropped_records),
                    "error_count": str(self.error_count),
                    "clock_rollback_count": str(self._clock_rollback_count),
                },
            )
            self._writer.finish()
            self._fh.flush()
            os.fsync(self._fh.fileno())
            self._fh.close()
            self._fh = None
            self._writer = None
            # Atomic no-replace publish
            try:
                os.link(str(self._partial_path), str(self._final_path))
            except FileExistsError as exc:
                raise MiddlewareError(
                    f"Destination already exists at publish time (preserving .partial): {self._final_path}"
                ) from exc
            os.unlink(str(self._partial_path))
            try:
                dir_fd = os.open(str(self._final_path.parent), os.O_RDONLY)
                try:
                    os.fsync(dir_fd)
                finally:
                    os.close(dir_fd)
            except OSError as exc:
                raise MiddlewareError(
                    f"Directory fsync failed after publish (durability uncertain): {exc}"
                ) from exc
            self.published_files.append(str(self._final_path))
        except BaseException:
            # Preserve .partial on failure!
            if self._fh is not None:
                try:
                    self._fh.close()
                except Exception:
                    pass
                self._fh = None
            self._writer = None
            raise


def _extract_companion_observation(
    sample: dclpy.SerializedSample,
    spec: _TopicCaptureSpec,
) -> dict[str, Any]:
    """Extract G-MCAP companion observation strictly from public SerializedSample / RuntimeType APIs."""
    info = sample.info
    inst = sample.instance
    raw_handle = bytes(info.instance_handle) if info.instance_handle is not None else b""
    handle_valid = len(raw_handle) == 16 and any(b != 0 for b in raw_handle)
    handle_hex = raw_handle.hex() if handle_valid else None

    key_hash_valid = bool(inst.has_key_hash)
    key_hash_hex = bytes(inst.key_hash.bytes).hex() if key_hash_valid else None

    full_key_valid = bool(inst.has_key and key_hash_valid)
    canonical_key_hex = bytes(inst.key.canonical_key_bytes).hex() if full_key_valid else None

    # If RuntimeType can extract the full key from the Data payload publicly, populate it
    if not full_key_valid and spec.runtime_type is not None and spec.keyed:
        try:
            gkey = spec.runtime_type.extract_instance_key(sample)
            if gkey.valid:
                kh = bytes(gkey.key_hash.bytes)
                cb = bytes(gkey.canonical_key_bytes)
                key_hash_valid = len(kh) == 16
                key_hash_hex = kh.hex() if key_hash_valid else None
                full_key_valid = key_hash_valid and len(cb) > 0
                canonical_key_hex = cb.hex() if full_key_valid else None
        except Exception:
            pass

    return {
        "native_instance_handle_valid": handle_valid,
        "native_instance_handle": handle_hex,
        "key_hash_valid": key_hash_valid,
        "key_hash": key_hash_hex,
        "full_key_valid": full_key_valid,
        "canonical_key_bytes": canonical_key_hex,
        "effective_key_profile_ref": spec.effective_key_profile_ref,
    }


def cmd_record(cfg: SessionConfig, args: Any) -> int:
    topics = [normalize_name(t) for t in args.topics]
    if not topics:
        raise InvalidArgumentError("At least one topic is required for record")
    output_path = pathlib.Path(args.output_path)
    duration = getattr(args, "duration", None)
    max_file_bytes = getattr(args, "max_file_bytes", None)
    max_file_duration = getattr(args, "max_file_duration", None)
    raw_only = bool(getattr(args, "raw_only", False))
    max_records = int(getattr(args, "queue_records", 1024))
    max_bytes = int(getattr(args, "queue_bytes", 128 * 1024 * 1024))
    count_limit = getattr(args, "count", None)
    type_overrides = _parse_kv_overrides(getattr(args, "type_override", None))
    archive_overrides = _parse_kv_overrides(getattr(args, "archive_override", None))
    keyed_overrides = {normalize_name(t) for t in (getattr(args, "keyed_topic", None) or [])}
    key_profile_ref = getattr(args, "key_profile_ref", None)

    if duration is not None and duration <= 0.0:
        raise InvalidArgumentError("--duration must be positive")
    if max_file_bytes is not None and max_file_bytes <= 0:
        raise InvalidArgumentError("--max-file-bytes must be positive")
    if max_file_duration is not None and max_file_duration <= 0.0:
        raise InvalidArgumentError("--max-file-duration must be positive")
    if max_records <= 0 or max_bytes <= 0:
        raise InvalidArgumentError("Queue limits must be positive")

    qos = dclpy.QoSProfile(
        depth=64,
        reliability=dclpy.qos.ReliabilityPolicy.RELIABLE,
        durability=dclpy.qos.DurabilityPolicy.TRANSIENT_LOCAL
        if getattr(args, "transient_local", False)
        else dclpy.qos.DurabilityPolicy.VOLATILE,
    )

    with ToolSession(cfg) as session:
        snap = session.discover_graph()
        specs: dict[str, _TopicCaptureSpec] = {}

        for topic in topics:
            arch_path = archive_overrides.get(topic)
            explicit_t = type_overrides.get(topic)

            rt: dclpy.RuntimeType | None = None
            if arch_path:
                archive = dclpy.TypeArchive.from_bytes(pathlib.Path(arch_path).read_bytes())
                rt = session.context.import_type_archive(archive)
            elif not explicit_t:
                try:
                    rt = session.context.resolve_topic_type(
                        topic, timeout_sec=min(0.5, cfg.timeout_sec)
                    )
                except Exception:
                    rt = None

            if rt is not None:
                arch_bytes = rt.export_archive().to_bytes()
                arch_sha = hashlib.sha256(arch_bytes).hexdigest()
                try:
                    idl_text = rt.schema(dclpy.SchemaFormat.OMG_IDL).text
                except Exception:
                    idl_text = ""
                is_keyed = (len(rt.key_members()) > 0) or (topic in keyed_overrides)
                specs[topic] = _TopicCaptureSpec(
                    topic=topic,
                    payload_kind="raw_cdr",
                    wire_type=rt.identity.wire_type_name,
                    keyed=is_keyed,
                    qos=qos,
                    runtime_type=rt,
                    archive_bytes=arch_bytes,
                    archive_sha256=arch_sha,
                    schema_name=rt.identity.wire_type_name,
                    schema_encoding="omgidl" if idl_text else "",
                    schema_data=idl_text.encode("utf-8") if idl_text else b"",
                    effective_key_profile_ref=(
                        key_profile_ref or f"dcl-key-profile:v1:{arch_sha[:16]}"
                    )
                    if is_keyed
                    else None,
                )
            else:
                if raw_only:
                    raise UnsupportedError(
                        f"raw-only capture requested for '{topic}', but no qualified RuntimeType is available"
                    )
                wire_candidates = _find_topic_wire_types(snap, topic)
                cand = explicit_t or (wire_candidates[0] if len(wire_candidates) == 1 else None)
                if cand is None:
                    raise NotFoundError(
                        f"Cannot resolve type for '{topic}' (no RuntimeType and no unique static provider)"
                    )
                static = _try_resolve_static_provider(cand)
                if static is None:
                    raise NotFoundError(f"Static provider not installed for '{cand}'")
                msg_cls, wire_type = static
                logical_name = explicit_t or cand
                info = dclpy.describe_interface(
                    logical_name if "/" in logical_name else cand
                ) if "/" in logical_name else None
                if info is None:
                    # Find by wire type name
                    info = next(
                        (i for i in dclpy.list_interfaces() if i.wire_type_name == wire_type),
                        None,
                    )
                if info is None or not info.schema_digest:
                    raise UnsupportedError(
                        f"Static provider for '{wire_type}' has no verifiable schema_digest"
                    )
                specs[topic] = _TopicCaptureSpec(
                    topic=topic,
                    payload_kind="typed_reencoded",
                    wire_type=wire_type,
                    keyed=False,
                    qos=qos,
                    provider_cls=msg_cls,
                    provider_schema_sha256=info.schema_digest,
                )

        has_keyed = any(s.keyed for s in specs.values())
        q_lock = threading.Lock()
        rec_queue: queue.Queue[_QueueRecord | None] = queue.Queue()
        queued_records = 0
        queued_bytes = 0
        dropped_records = 0
        admitted_records = 0
        accepting = True

        def enqueue(rec: _QueueRecord) -> None:
            nonlocal queued_records, queued_bytes, dropped_records, admitted_records
            w = rec.byte_weight()
            with q_lock:
                if not accepting:
                    return
                if count_limit is not None and admitted_records >= count_limit:
                    return
                if queued_records + 1 > max_records or queued_bytes + w > max_bytes:
                    dropped_records += 1
                    return
                queued_records += 1
                queued_bytes += w
                admitted_records += 1
            rec_queue.put(rec)

        writer_owner = _SegmentWriterOwner(
            base_output=output_path,
            specs=specs,
            mode_name=cfg.runtime_mode.name,
            domain_id=cfg.domain_id,
            max_file_bytes=max_file_bytes,
            max_file_duration_sec=max_file_duration,
            has_keyed=has_keyed,
        )
        writer_owner.open_segment()
        writer_error: list[BaseException] = []

        def writer_loop() -> None:
            nonlocal queued_records, queued_bytes
            try:
                while True:
                    item = rec_queue.get()
                    if item is None:
                        break
                    w = item.byte_weight()
                    with q_lock:
                        queued_records -= 1
                        queued_bytes -= w
                        cur_drops = dropped_records
                    writer_owner.write_record(item, dropped_so_far=cur_drops)
            except BaseException as exc:
                writer_error.append(exc)

        writer_thread = threading.Thread(target=writer_loop, name="dcl-mcap-writer", daemon=True)
        writer_thread.start()

        subs: list[Any] = []
        try:
            for topic, spec in specs.items():
                if spec.payload_kind == "raw_cdr":
                    assert spec.runtime_type is not None

                    def make_gen_cb(t: str, sp: _TopicCaptureSpec):
                        def _cb(sample: dclpy.SerializedSample) -> None:
                            now_ns = time.time_ns()
                            kind = sample.kind
                            if kind != dclpy.SampleKind.DATA:
                                inst = sample.instance
                                kh_v = bool(inst.has_key_hash)
                                fk_v = bool(inst.has_key and kh_v)
                                enqueue(
                                    _QueueRecord(
                                        kind="lifecycle",
                                        topic=t,
                                        log_time_ns=now_ns,
                                        publish_time_ns=now_ns,
                                        payload=b"",
                                        representation="XCDR1",
                                        lifecycle_payload={
                                            "kind": kind.name.lower(),
                                            "key_hash_valid": kh_v,
                                            "key_hash": bytes(inst.key_hash.bytes).hex() if kh_v else None,
                                            "full_key_valid": fk_v,
                                            "canonical_key_bytes": bytes(inst.key.canonical_key_bytes).hex() if fk_v else None,
                                        },
                                    )
                                )
                                return
                            raw = bytes(sample.payload)
                            pub_ns = (
                                int(sample.info.source_timestamp.nanoseconds)
                                if getattr(sample.info, "source_timestamp", None) is not None
                                and int(sample.info.source_timestamp.nanoseconds) >= 0
                                else now_ns
                            )
                            comp = _extract_companion_observation(sample, sp) if sp.keyed else None
                            enqueue(
                                _QueueRecord(
                                    kind="data",
                                    topic=t,
                                    log_time_ns=now_ns,
                                    publish_time_ns=pub_ns,
                                    payload=raw,
                                    representation=_detect_cdr_representation(raw),
                                    companion_observation=comp,
                                )
                            )

                        return _cb

                    subs.append(
                        session.node.create_generic_subscription(
                            topic, spec.runtime_type, make_gen_cb(topic, spec), qos
                        )
                    )
                else:
                    assert spec.provider_cls is not None
                    tid = dclpy.TopicIdentity(topic, spec.wire_type)

                    def make_typed_cb(t: str, topic_id: dclpy.TopicIdentity):
                        def _cb(msg: Any) -> None:
                            now_ns = time.time_ns()
                            ser = dclpy.serialize_message(msg, topic_id, context=session.context)
                            raw = bytes(ser.payload)
                            enqueue(
                                _QueueRecord(
                                    kind="data",
                                    topic=t,
                                    log_time_ns=now_ns,
                                    publish_time_ns=now_ns,
                                    payload=raw,
                                    representation=_detect_cdr_representation(raw),
                                )
                            )

                        return _cb

                    subs.append(
                        session.node.create_subscription(
                            spec.provider_cls, topic, make_typed_cb(topic, tid), qos
                        )
                    )

            deadline = None if duration is None else (time.monotonic() + float(duration))
            while not session.interrupted and not writer_error:
                with q_lock:
                    if count_limit is not None and admitted_records >= count_limit:
                        break
                if deadline is not None:
                    rem = deadline - time.monotonic()
                    if rem <= 0.0:
                        break
                    session.executor.spin_once(min(0.02, rem))
                else:
                    session.executor.spin_once(0.02)
        finally:
            with q_lock:
                accepting = False
            for s in subs:
                try:
                    s.close()
                except Exception:
                    pass
            rec_queue.put(None)
            writer_thread.join(timeout=10.0)

        if writer_error:
            raise writer_error[0]

        writer_owner.finalize_segment(dropped_records=dropped_records)

        summary = {
            "files": writer_owner.published_files,
            "mode": cfg.runtime_mode.name,
            "topics": {
                t: {
                    "payload_kind": sp.payload_kind,
                    "wire_type": sp.wire_type,
                    "keyed": sp.keyed,
                    "archive_sha256": sp.archive_sha256 or None,
                    "provider_schema_sha256": sp.provider_schema_sha256 or None,
                }
                for t, sp in sorted(specs.items())
            },
            "written_data_records": writer_owner.written_data_records,
            "written_lifecycle_records": writer_owner.written_lifecycle_records,
            "dropped_records": dropped_records,
            "interrupted": bool(session.interrupted),
        }
        emit_result(summary, output_format=cfg.output_format)

        if session.interrupted:
            return EXIT_INTERRUPTED
        if dropped_records > 0:
            raise ToolFailure(
                exit_code=EXIT_RUNTIME,
                category="QueueOverflow",
                operation="record",
                target=str(output_path),
                diagnostic=f"Bounded recording queue dropped {dropped_records} records",
            )
    return EXIT_OK


def _validate_companion_json(
    raw: bytes,
    *,
    expected_channel_id: int,
    expected_ordinal: int,
) -> dict[str, Any]:
    try:
        doc = json.loads(raw.decode("utf-8"))
    except Exception as exc:
        raise McapFormatError(f"Invalid G-MCAP companion JSON: {exc}") from exc
    if not isinstance(doc, dict):
        raise McapFormatError("Companion observation must be a JSON object")
    if doc.get("schema_version") != 1:
        raise McapFormatError(f"Unsupported companion schema_version: {doc.get('schema_version')!r}")
    if doc.get("data_channel_id") != expected_channel_id:
        raise McapFormatError(
            f"Companion data_channel_id mismatch: expected {expected_channel_id}, got {doc.get('data_channel_id')!r}"
        )
    if doc.get("data_ordinal") != str(expected_ordinal):
        raise McapFormatError(
            f"Companion data_ordinal mismatch: expected '{expected_ordinal}', got {doc.get('data_ordinal')!r}"
        )

    nh_valid = doc.get("native_instance_handle_valid")
    nh = doc.get("native_instance_handle")
    if type(nh_valid) is not bool:
        raise McapFormatError("native_instance_handle_valid must be bool")
    if nh_valid:
        if not isinstance(nh, str) or not _HEX32_RE.match(nh):
            raise McapFormatError("Invalid native_instance_handle hex (must be 32 lowercase hex)")
    elif nh is not None:
        raise McapFormatError("native_instance_handle must be null when invalid")

    kh_valid = doc.get("key_hash_valid")
    kh = doc.get("key_hash")
    if type(kh_valid) is not bool:
        raise McapFormatError("key_hash_valid must be bool")
    if kh_valid:
        if not isinstance(kh, str) or not _HEX32_RE.match(kh):
            raise McapFormatError("Invalid key_hash hex (must be 32 lowercase hex)")
    elif kh is not None:
        raise McapFormatError("key_hash must be null when invalid")

    fk_valid = doc.get("full_key_valid")
    ck = doc.get("canonical_key_bytes")
    if type(fk_valid) is not bool:
        raise McapFormatError("full_key_valid must be bool")
    if fk_valid:
        if not kh_valid:
            raise McapFormatError("full_key_valid=true requires key_hash_valid=true")
        if not isinstance(ck, str) or not ck or not _EVEN_HEX_RE.match(ck):
            raise McapFormatError("Invalid canonical_key_bytes hex")
    elif ck is not None:
        raise McapFormatError("canonical_key_bytes must be null when full_key_valid=false")

    return doc


def _preflight_segment(
    path_str: str,
    *,
    expected_mode: str,
    topic_filter: set[str] | None,
    allowed_key_profiles: set[str] | None,
) -> tuple[McapFileContents, dict[int, bytes], list[dict[str, Any]]]:
    """Strictly verify one MCAP segment by pinned fd before creating any writer."""
    if path_str.endswith(".partial"):
        raise McapFormatError(f"Refusing to replay unfinished .partial file: {path_str}")
    fd = os.open(path_str, os.O_RDONLY)
    try:
        contents = read_and_verify_mcap_fd(fd, path_str)
    finally:
        os.close(fd)

    if contents.header.profile != _DCL_PROFILE:
        raise McapFormatError(
            f"Unsupported MCAP profile '{contents.header.profile}' (expected '{_DCL_PROFILE}')"
        )

    # Index & verify TypeArchive attachments
    archives_by_sha: dict[str, bytes] = {}
    for att in contents.attachments:
        if att.name.startswith("dcl/type/") and att.name.endswith(".dclt"):
            sha = att.name[len("dcl/type/") : -len(".dclt")]
            if not _HEX64_RE.match(sha):
                raise McapFormatError(f"Invalid archive attachment name: {att.name}")
            computed = hashlib.sha256(att.data).hexdigest()
            if computed != sha:
                raise McapFormatError(
                    f"TypeArchive attachment SHA-256 mismatch for {att.name} (computed {computed})"
                )
            if sha in archives_by_sha and archives_by_sha[sha] != att.data:
                raise McapFormatError(f"Conflicting duplicate archive attachment for {sha}")
            archives_by_sha[sha] = att.data

    # Validate channels
    companion_cids: set[int] = set()
    lifecycle_cids: set[int] = set()
    keyed_data_cids: set[int] = set()
    data_cids: set[int] = set()
    channel_archives: dict[int, bytes] = {}

    for cid, ch in contents.channels.items():
        ckind = ch.metadata.get("dcl.channel_kind")
        if ckind == "keyed_data_observation":
            if ch.metadata.get("dcl.observation_version") != "1" or ch.message_encoding != "json":
                raise McapFormatError(f"Invalid companion channel {cid} metadata/encoding")
            companion_cids.add(cid)
            continue
        if ckind == "lifecycle":
            lifecycle_cids.add(cid)
            continue
        if ckind != "data":
            raise McapFormatError(f"Missing or unknown dcl.channel_kind on channel {cid}: {ckind!r}")

        if topic_filter is not None and ch.topic not in topic_filter:
            continue

        ch_mode = ch.metadata.get("dcl.mode", "")
        if ch_mode != expected_mode:
            raise TypeMismatchError(
                f"Channel '{ch.topic}' recorded in mode '{ch_mode}', incompatible with Context mode '{expected_mode}'"
            )

        keyed_flag = ch.metadata.get("dcl.keyed")
        if keyed_flag not in ("true", "false"):
            raise McapFormatError(
                f"Channel '{ch.topic}' missing valid dcl.keyed ('true'|'false'), got {keyed_flag!r}"
            )
        if keyed_flag == "true":
            keyed_data_cids.add(cid)
        data_cids.add(cid)

        pkind = ch.metadata.get("dcl.payload_kind")
        arch_sha = ch.metadata.get("dcl.archive_sha256", "")
        arch_fmt = ch.metadata.get("dcl.archive_format", "")
        arch_codec = ch.metadata.get("dcl.archive_codec", "")

        if pkind == "raw_cdr":
            if not _HEX64_RE.match(arch_sha) or arch_fmt != _ARCHIVE_FORMAT or arch_codec != _ARCHIVE_CODEC:
                raise McapFormatError(
                    f"raw_cdr channel '{ch.topic}' missing valid archive metadata"
                )
            if arch_sha not in archives_by_sha:
                raise McapFormatError(
                    f"raw_cdr channel '{ch.topic}' references missing archive {arch_sha}"
                )
            channel_archives[cid] = archives_by_sha[arch_sha]
        elif pkind == "typed_reencoded":
            if arch_sha or arch_fmt or arch_codec:
                raise McapFormatError(
                    f"typed_reencoded channel '{ch.topic}' must not claim TypeArchive metadata"
                )
            psha = ch.metadata.get("dcl.provider_schema_sha256", "")
            if not _HEX64_RE.match(psha):
                raise McapFormatError(
                    f"typed_reencoded channel '{ch.topic}' missing valid dcl.provider_schema_sha256"
                )
        else:
            raise McapFormatError(f"Unknown dcl.payload_kind '{pkind}' on channel '{ch.topic}'")

        # Validate QoS JSON upfront
        _qos_from_json(ch.metadata.get("dcl.qos_json", "{}"))

    # Strict physical-order scan for G-MCAP companion correlation & lifecycle accounting
    ordinals: dict[int, int] = {cid: 0 for cid in contents.channels}
    pending_keyed: tuple[int, int] | None = None
    lifecycle_events: list[dict[str, Any]] = []

    for msg in contents.messages:
        cid = msg.channel_id
        if cid not in contents.channels:
            raise McapFormatError(f"Message references unknown channel_id {cid}")
        ch = contents.channels[cid]
        ckind = ch.metadata.get("dcl.channel_kind")

        if pending_keyed is not None:
            exp_cid, exp_ord = pending_keyed
            if ckind != "keyed_data_observation":
                raise McapFormatError(
                    f"Missing G-MCAP companion observation immediately after keyed Data "
                    f"(channel {exp_cid}, ordinal {exp_ord})"
                )
            obs = _validate_companion_json(
                msg.data, expected_channel_id=exp_cid, expected_ordinal=exp_ord
            )
            # Verify effective key profile compatibility for selected keyed channels
            if exp_cid in keyed_data_cids:
                prof_ref = obs.get("effective_key_profile_ref")
                if not prof_ref:
                    raise UnsupportedError(
                        f"Keyed channel {exp_cid} lacks verified effective_key_profile_ref"
                    )
                if allowed_key_profiles is not None and prof_ref not in allowed_key_profiles:
                    raise UnsupportedError(
                        f"Keyed profile '{prof_ref}' not compatible with approved replay profiles"
                    )
            pending_keyed = None
            continue

        if ckind == "keyed_data_observation":
            raise McapFormatError(
                "Orphan or duplicate G-MCAP companion observation without preceding keyed Data"
            )
        if ckind == "lifecycle":
            try:
                ev = json.loads(msg.data.decode("utf-8"))
            except Exception as exc:
                raise McapFormatError(f"Invalid lifecycle record JSON: {exc}") from exc
            lifecycle_events.append(ev)
            continue
        if ckind == "data":
            ord_now = ordinals[cid]
            ordinals[cid] = ord_now + 1
            if ch.metadata.get("dcl.keyed") == "true":
                pending_keyed = (cid, ord_now)

    if pending_keyed is not None:
        exp_cid, exp_ord = pending_keyed
        raise McapFormatError(
            f"Truncated G-MCAP pair at end of segment: missing companion for channel {exp_cid}, ordinal {exp_ord}"
        )

    return contents, channel_archives, lifecycle_events


def cmd_replay(cfg: SessionConfig, args: Any) -> int:
    files = list(args.files)
    if not files:
        raise InvalidArgumentError("At least one MCAP file is required for replay")
    rate = float(getattr(args, "rate", 1.0))
    start_offset = float(getattr(args, "start_offset", 0.0))
    duration = getattr(args, "duration", None)
    topic_filter = (
        {normalize_name(t) for t in args.topic}
        if getattr(args, "topic", None)
        else None
    )
    allowed_key_profiles = (
        set(args.allow_keyed_profile)
        if getattr(args, "allow_keyed_profile", None)
        else None
    )

    if not (rate > 0.0 and rate != float("inf")):
        raise InvalidArgumentError("--rate must be finite and positive")
    if start_offset < 0.0:
        raise InvalidArgumentError("--start-offset must be non-negative")
    if duration is not None and duration <= 0.0:
        raise InvalidArgumentError("--duration must be positive")

    # 1. FULL PREFLIGHT across ALL segments BEFORE creating any DDS writer!
    segments: list[tuple[McapFileContents, dict[int, bytes], list[dict[str, Any]]]] = []
    all_lifecycle_events: list[dict[str, Any]] = []
    for fpath in files:
        seg = _preflight_segment(
            fpath,
            expected_mode=cfg.runtime_mode.name,
            topic_filter=topic_filter,
            allowed_key_profiles=allowed_key_profiles,
        )
        segments.append(seg)
        all_lifecycle_events.extend(seg[2])

    with ToolSession(cfg) as session:
        # 2. Prepare publishers transactionally (rollback all if any channel fails!)
        publishers: dict[tuple[int, int], tuple[str, Any, Any, dclpy.TopicIdentity, str]] = {}
        created_pubs: list[Any] = []
        try:
            for seg_idx, (contents, channel_archives, _) in enumerate(segments):
                for cid, ch in contents.channels.items():
                    if ch.metadata.get("dcl.channel_kind") != "data":
                        continue
                    if topic_filter is not None and ch.topic not in topic_filter:
                        continue
                    qos = _qos_from_json(ch.metadata["dcl.qos_json"])
                    pkind = ch.metadata["dcl.payload_kind"]
                    wire_type = ch.metadata["dcl.wire_type"]
                    tid = dclpy.TopicIdentity(ch.topic, wire_type)

                    if pkind == "raw_cdr":
                        arch = dclpy.TypeArchive.from_bytes(channel_archives[cid])
                        rt = session.context.import_type_archive(arch)
                        if rt.identity.wire_type_name != wire_type:
                            raise TypeMismatchError(
                                f"Archive wire type '{rt.identity.wire_type_name}' != channel '{wire_type}'"
                            )
                        pub = session.node.create_generic_publisher(ch.topic, rt, qos)
                        created_pubs.append(pub)
                        publishers[(seg_idx, cid)] = ("raw_cdr", pub, rt, tid, "")
                    else:
                        psha = ch.metadata["dcl.provider_schema_sha256"]
                        static = _try_resolve_static_provider(wire_type)
                        if static is None:
                            raise NotFoundError(
                                f"Static provider required for typed_reencoded channel '{ch.topic}' ({wire_type})"
                            )
                        msg_cls, _ = static
                        info = next(
                            (i for i in dclpy.list_interfaces() if i.wire_type_name == wire_type),
                            None,
                        )
                        if info is None or info.schema_digest != psha:
                            raise TypeMismatchError(
                                f"Provider schema_digest mismatch for '{ch.topic}': "
                                f"recorded={psha}, local={info.schema_digest if info else None}"
                            )
                        pub = session.node.create_publisher(msg_cls, ch.topic, qos)
                        created_pubs.append(pub)
                        publishers[(seg_idx, cid)] = ("typed_reencoded", pub, msg_cls, tid, psha)

            # 3. Verify TOCTOU file identity right before starting replay!
            for contents, _, _ in segments:
                verify_path_identity_unchanged(contents.path, contents.file_identity)

            # Give peers a brief discovery window if requested
            if cfg.discover_sec > 0.0:
                session.spin_for(min(0.2, cfg.discover_sec))

            # 4. Merge Data messages across segments by (log_time, seg_idx, record_idx)
            merged: list[tuple[int, int, int, Any]] = []
            for seg_idx, (contents, _, _) in enumerate(segments):
                for rec_idx, msg in enumerate(contents.messages):
                    if (seg_idx, msg.channel_id) in publishers:
                        merged.append((msg.log_time, seg_idx, rec_idx, msg))
            merged.sort(key=lambda item: (item[0], item[1], item[2]))

            sent_count = 0
            if merged:
                first_log_ns = merged[0][0]
                offset_ns = int(start_offset * 1e9)
                dur_ns = None if duration is None else int(duration * 1e9)
                steady_start = time.monotonic()

                for log_ns, seg_idx, _, msg in merged:
                    if session.interrupted:
                        break
                    rel_ns = log_ns - first_log_ns
                    if rel_ns < offset_ns:
                        continue
                    if dur_ns is not None and (rel_ns - offset_ns) > dur_ns:
                        break
                    # Absolute steady schedule; late samples sent immediately without resetting baseline
                    target_mono = steady_start + ((rel_ns - offset_ns) / 1e9) / rate
                    now_mono = time.monotonic()
                    if target_mono > now_mono:
                        session.spin_for(target_mono - now_mono)
                    if session.interrupted:
                        break

                    # Re-check TOCTOU identity if needed on segment boundary
                    verify_path_identity_unchanged(
                        segments[seg_idx][0].path, segments[seg_idx][0].file_identity
                    )

                    pkind, pub, type_obj, tid, psha = publishers[(seg_idx, msg.channel_id)]
                    if pkind == "raw_cdr":
                        owned = session.context.make_owned_payload(msg.data)
                        sample = type_obj.make_data_sample(tid, owned)
                        pub.publish(sample)
                    else:
                        typed_msg = dclpy.deserialize_message(
                            msg.data,
                            type_obj,
                            context=session.context,
                            topic_identity=tid,
                            recorded_schema_digest=psha,
                        )
                        pub.publish(typed_msg)
                    sent_count += 1
        finally:
            for pub in created_pubs:
                try:
                    pub.close()
                except Exception:
                    pass

        result_doc = {
            "files": files,
            "mode": cfg.runtime_mode.name,
            "sent_data_records": sent_count,
            "skipped_lifecycle_records": len(all_lifecycle_events),
            "lifecycle_events": all_lifecycle_events,
            "interrupted": bool(session.interrupted),
        }
        emit_result(result_doc, output_format=cfg.output_format)

        if session.interrupted:
            return EXIT_INTERRUPTED
        if all_lifecycle_events:
            raise ToolFailure(
                exit_code=EXIT_UNSUPPORTED,
                category="UnsupportedLifecycleReplay",
                operation="replay",
                target=",".join(files),
                diagnostic=(
                    f"Skipped {len(all_lifecycle_events)} lifecycle (dispose/unregister) record(s); "
                    "V1 GenericPublisher does not replay lifecycle operations"
                ),
            )
    return EXIT_OK
