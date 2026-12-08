"""Provider-only MCAP recording and sequential typed replay."""

from __future__ import annotations

import math
import os
import queue
import re
import tempfile
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from dclpy.exceptions import (
    IncompatibleQosError,
    InvalidArgumentError,
    NotFoundError,
    TypeMismatchError,
    UnsupportedError,
)
from mcap.records import Channel, Message

import dclpy

from .commands_data import require_schema, resolve_topic_provider
from .exit_codes import EXIT_INTERRUPTED, EXIT_OK
from .formatting import emit_result
from .mcap_io import (
    McapFormatError,
    McapStream,
    McapUnsupportedError,
    ReadLimits,
    create_writer,
)
from .runtime import SessionConfig, ToolSession, normalize_name

_HEX64 = re.compile(r"[0-9a-f]{64}\Z")
_U64_MAX = (1 << 64) - 1


def cdr_representation(data: bytes) -> str:
    if len(data) < 4:
        raise McapFormatError("Truncated CDR encapsulation")
    identifier = int.from_bytes(data[:2], "big")
    if identifier in (0, 1, 2, 3):
        return "xcdr1"
    if identifier in (6, 7, 8, 9, 10, 11):
        return "xcdr2"
    raise McapFormatError("Unknown CDR encapsulation")


def _positive(value: float | int | None, name: str) -> None:
    if value is not None and (not math.isfinite(value) or value <= 0):
        raise InvalidArgumentError(f"{name} must be finite and positive")


def _overrides(items: list[str] | None) -> dict[str, str]:
    result: dict[str, str] = {}
    for item in items or ():
        if "=" not in item:
            raise InvalidArgumentError("Expected TOPIC=INTERFACE override")
        topic, name = item.split("=", 1)
        topic = normalize_name(topic)
        if topic in result or not name:
            raise InvalidArgumentError("Duplicate or empty Provider override")
        result[topic] = name
    return result


def _timestamp(value: int) -> int:
    if not 0 <= value <= _U64_MAX:
        raise McapFormatError(
            "Timestamp cannot be represented as MCAP epoch nanoseconds"
        )
    return value


@dataclass(frozen=True)
class _Record:
    topic: str
    payload: bytes
    log_time: int
    publish_time: int


class _Segments:
    """One writer owner; finalized files are atomically published without replacement."""

    def __init__(
        self,
        output: Path,
        specs: dict[str, Any],
        mode: str,
        max_bytes: int | None,
        max_duration: float | None,
    ) -> None:
        self.output, self.specs, self.mode = output, specs, mode
        self.max_bytes, self.max_duration = max_bytes, max_duration
        self.index = 0
        self.stream: Any = None
        self.writer: Any = None
        self.temp: Path | None = None
        self.paths: list[str] = []
        self.channels: dict[str, int] = {}
        self.count = 0
        self.started = 0.0

    def _target(self) -> Path:
        if not self.index:
            return self.output
        return self.output.with_name(
            f"{self.output.stem}.{self.index:04d}{self.output.suffix}"
        )

    def open(self) -> None:
        target = self._target()
        if target.exists():
            raise FileExistsError(f"Recording target already exists: {target}")
        handle = tempfile.NamedTemporaryFile(
            prefix=f".{target.name}.",
            suffix=".partial",
            dir=target.parent,
            delete=False,
        )
        self.stream, self.temp = handle, Path(handle.name)
        self.writer = create_writer(handle)
        self.channels = {}
        for topic, info in self.specs.items():
            name, encoding, text = require_schema(info)
            schema = self.writer.register_schema(name, encoding, text.encode("utf-8"))
            self.channels[topic] = self.writer.register_channel(
                topic,
                "cdr",
                schema,
                {
                    "dcl.mode": self.mode,
                    "dcl.wire_type": info.wire_type_name,
                    "dcl.canonical_name": info.canonical_name,
                    "dcl.provider_schema_sha256": info.schema_digest,
                    "dcl.representation": "xcdr1",
                    "dcl.payload_kind": "typed_reencoded",
                },
            )
        self.count, self.started = 0, time.monotonic()

    def add(self, record: _Record) -> None:
        if self.stream is None:
            self.open()
        rotate = self.count and (
            (self.max_bytes is not None and self.stream.tell() >= self.max_bytes)
            or (
                self.max_duration is not None
                and time.monotonic() - self.started >= self.max_duration
            )
        )
        if rotate:
            self.finish()
            self.index += 1
            self.open()
        data = bytes(record.payload)
        if cdr_representation(data) != "xcdr1":
            raise UnsupportedError("Only qualified XCDR1 Provider data can be recorded")
        self.writer.add_message(
            self.channels[record.topic], record.log_time, data, record.publish_time
        )
        self.count += 1

    def finish(self) -> None:
        if self.stream is None:
            self.open()
        self.writer.finish()
        self.stream.flush()
        os.fsync(self.stream.fileno())
        self.stream.close()
        target = self._target()
        os.link(self.temp, target)  # EEXIST is a hard failure; never replace user data.
        self.temp.unlink()
        self.paths.append(str(target))
        self.stream, self.writer, self.temp = None, None, None

    def close_partial(self) -> str | None:
        if self.stream is not None:
            self.stream.close()
            self.stream = None
        return str(self.temp) if self.temp else None


def cmd_record(cfg: SessionConfig, args: Any) -> int:
    for name in (
        "duration",
        "count",
        "max_file_bytes",
        "max_file_duration",
        "queue_samples",
        "queue_bytes",
    ):
        _positive(getattr(args, name), name)
    output = Path(args.output_path).absolute()
    if not output.parent.is_dir():
        raise InvalidArgumentError("Recording parent directory does not exist")
    if output.exists():
        raise FileExistsError(f"Recording target already exists: {output}")
    topics = list(dict.fromkeys(normalize_name(topic) for topic in args.topics))
    overrides = _overrides(args.type_override)
    if set(overrides) - set(topics):
        raise InvalidArgumentError("Provider override refers to an unselected topic")
    stats = dict(
        received=0,
        enqueued=0,
        written=0,
        dropped=0,
        failed=0,
        reader_time_fallbacks=0,
        source_time_fallbacks=0,
    )
    pending: queue.Queue[_Record | None] = queue.Queue(maxsize=args.queue_samples)
    lock = threading.Lock()
    state: dict[str, Any] = {
        "bytes": 0,
        "error": None,
        "accepting": True,
        "partial_path": None,
    }
    interrupted = False
    with ToolSession(cfg) as session:
        specs: dict[str, Any] = {}
        classes: dict[str, type] = {}
        for topic in topics:
            classes[topic], specs[topic] = resolve_topic_provider(
                session, topic, overrides.get(topic)
            )
            require_schema(specs[topic])
            if not _HEX64.fullmatch(specs[topic].schema_digest):
                raise UnsupportedError(
                    "Provider digest is not canonical DCLSCHEMA1 SHA-256"
                )
        segments = _Segments(
            output,
            specs,
            cfg.runtime_mode.name.lower(),
            args.max_file_bytes,
            args.max_file_duration,
        )

        def writer_owner() -> None:
            terminal_seen = False
            try:
                segments.open()
                while True:
                    record = pending.get()
                    if record is None:
                        terminal_seen = True
                        break
                    try:
                        if state["error"] is None:
                            segments.add(record)
                            stats["written"] += 1
                        else:
                            stats["failed"] += 1
                    except Exception as exc:
                        with lock:
                            state["error"] = state["error"] or exc
                        stats["failed"] += 1
                    finally:
                        with lock:
                            state["bytes"] -= len(record.payload)
                        record = None
                if state["error"] is None:
                    segments.finish()
            except Exception as exc:
                with lock:
                    state["error"] = state["error"] or exc
                # Keep draining after an open/finalize failure so teardown can
                # always enqueue the terminal marker without a blocked producer.
                while not terminal_seen:
                    record = pending.get()
                    if record is None:
                        terminal_seen = True
                        break
                    with lock:
                        state["bytes"] -= len(record.payload)
                    stats["failed"] += 1
                    record = None
            finally:
                state["partial_path"] = str(segments.temp) if segments.temp else None
                try:
                    state["partial_path"] = segments.close_partial()
                except Exception as exc:
                    with lock:
                        state["error"] = state["error"] or exc

        worker = threading.Thread(target=writer_owner, name="dcl-mcap-writer")
        worker.start()
        subscriptions: list[Any] = []

        def make_callback(topic: str) -> Any:
            identity = dclpy.TopicIdentity(topic, specs[topic].wire_type_name)

            def callback(message: Any, info: Any) -> None:
                observed_wall = time.time_ns()
                with lock:
                    if not state["accepting"] or state["error"] is not None:
                        return
                    if args.count is not None and stats["enqueued"] >= args.count:
                        return
                    stats["received"] += 1
                try:
                    sample = dclpy.serialize_message(
                        message, identity, context=session.context
                    )
                    size = len(sample.payload)
                    reader = (
                        int(info.reader_timestamp)
                        if info.reader_timestamp_valid
                        else observed_wall
                    )
                    source = (
                        int(info.writer_timestamp)
                        if info.writer_timestamp_valid
                        else reader
                    )
                    log_time, publish_time = _timestamp(reader), _timestamp(source)
                    with lock:
                        if state["bytes"] + size > args.queue_bytes or pending.full():
                            stats["dropped"] += 1
                            return
                        # Reserve application-owned queue bytes before copying.
                        # This is distinct physical storage from DMW backing.
                        state["bytes"] += size
                    try:
                        data = bytes(sample.payload)
                        record = _Record(topic, data, log_time, publish_time)
                    except Exception:
                        with lock:
                            state["bytes"] -= size
                        raise
                    with lock:
                        try:
                            pending.put_nowait(record)
                        except queue.Full:
                            state["bytes"] -= size
                            stats["dropped"] += 1
                            return
                        stats[
                            "reader_time_fallbacks"
                        ] += not info.reader_timestamp_valid
                        stats[
                            "source_time_fallbacks"
                        ] += not info.writer_timestamp_valid
                        stats["enqueued"] += 1
                except Exception as exc:
                    with lock:
                        stats["failed"] += 1
                        state["error"] = state["error"] or exc

            return callback

        try:
            qos = dclpy.Qos.keep_last(64)
            if args.transient_local:
                qos.set_durability(dclpy.DurabilityKind.TRANSIENT_LOCAL)
            for topic in topics:
                subscriptions.append(
                    session.node.create_subscription(
                        classes[topic],
                        topic,
                        make_callback(topic),
                        qos,
                        with_message_info=True,
                    )
                )
            deadline = (
                time.monotonic() + args.duration if args.duration is not None else None
            )
            while state["error"] is None and not session.interrupted:
                if args.count is not None and stats["enqueued"] >= args.count:
                    break
                if deadline is not None and time.monotonic() >= deadline:
                    break
                session.executor.spin_once(
                    min(0.05, max(0.0, deadline - time.monotonic()))
                    if deadline
                    else 0.05
                )
            interrupted = session.interrupted
        except KeyboardInterrupt:
            interrupted = True
        except Exception as exc:
            state["error"] = state["error"] or exc
        finally:
            with lock:
                state["accepting"] = False
            for subscription in subscriptions:
                try:
                    subscription.close()
                except Exception as exc:
                    state["error"] = state["error"] or exc
            pending.put(None)
            worker.join()
        emit_result(
            {
                **stats,
                "payload_kind": "typed_reencoded",
                "files": segments.paths,
                "complete": state["error"] is None,
                "partial": state["error"] is not None,
                "partial_file": state["partial_path"],
                "interrupted": interrupted,
                "first_error": str(state["error"]) if state["error"] else None,
                "timestamp_fallback_scope": "enqueued",
            },
            output_format=cfg.output_format,
        )
        if state["error"] is not None:
            raise state["error"]
    return EXIT_INTERRUPTED if interrupted else EXIT_OK


def _verify_channel(
    stream: McapStream, channel: Channel, mode: str
) -> tuple[type, Any]:
    required = (
        "dcl.mode",
        "dcl.wire_type",
        "dcl.canonical_name",
        "dcl.provider_schema_sha256",
        "dcl.representation",
        "dcl.payload_kind",
    )
    metadata = channel.metadata
    if any(not metadata.get(key) for key in required):
        raise McapFormatError("Channel lacks required Provider identity metadata")
    if channel.topic != normalize_name(channel.topic):
        raise McapFormatError("Channel topic must be a canonical logical name")
    if metadata["dcl.mode"] != mode:
        raise TypeMismatchError(
            "Replay RuntimeMode conflicts with selected recording channel"
        )
    if (
        metadata["dcl.representation"] != "xcdr1"
        or metadata["dcl.payload_kind"] != "typed_reencoded"
    ):
        raise UnsupportedError(
            "Unsupported payload kind or unqualified CDR representation"
        )
    info = dclpy.describe_interface(metadata["dcl.canonical_name"])
    cls = dclpy.resolve_interface(info.canonical_name)
    name, encoding, text = require_schema(info)
    schema = stream.schemas[channel.schema_id]
    if (
        info.kind != dclpy.InterfaceKind.MESSAGE
        or info.wire_type_name != metadata["dcl.wire_type"]
        or not _HEX64.fullmatch(metadata["dcl.provider_schema_sha256"])
        or info.schema_digest != metadata["dcl.provider_schema_sha256"]
        or (schema.name, schema.encoding, schema.data)
        != (name, encoding, text.encode("utf-8"))
    ):
        raise TypeMismatchError(
            "Recorded wire name, digest or Schema conflicts with installed Provider"
        )
    return cls, info


def _replay_qos(cfg: SessionConfig, args: Any) -> dclpy.Qos:
    depth = getattr(args, "depth", None)
    if depth is not None and (type(depth) is not int or depth <= 0):
        raise InvalidArgumentError("--depth must be a positive integer")
    qos = (
        dclpy.Qos.ros2_default()
        if cfg.runtime_mode == dclpy.RuntimeMode.ROS2
        else dclpy.Qos.system_default()
    )
    if depth is not None:
        qos.set_history(dclpy.HistoryPolicy(dclpy.HistoryKind.KEEP_LAST, depth))
    if getattr(args, "transient_local", False):
        qos.set_durability(dclpy.DurabilityKind.TRANSIENT_LOCAL)
    if getattr(args, "best_effort", False):
        qos.set_reliability(dclpy.ReliabilityKind.BEST_EFFORT)
    return qos


def _verify_effective_qos(actual: dclpy.Qos, args: Any) -> dict[str, Any]:
    if (
        getattr(args, "transient_local", False)
        and actual.durability() != dclpy.DurabilityKind.TRANSIENT_LOCAL
    ):
        raise IncompatibleQosError("Effective replay QoS did not honor TRANSIENT_LOCAL")
    if (
        getattr(args, "best_effort", False)
        and actual.reliability() != dclpy.ReliabilityKind.BEST_EFFORT
    ):
        raise IncompatibleQosError("Effective replay QoS did not honor BEST_EFFORT")
    depth = getattr(args, "depth", None)
    if depth is not None and (
        actual.history().kind != dclpy.HistoryKind.KEEP_LAST
        or actual.history().depth != depth
    ):
        raise IncompatibleQosError("Effective replay QoS did not honor KEEP_LAST depth")
    return {
        "history": actual.history().kind.name,
        "depth": int(actual.history().depth),
        "reliability": actual.reliability().name,
        "durability": actual.durability().name,
    }


def cmd_replay(cfg: SessionConfig, args: Any) -> int:
    _positive(args.rate, "rate")
    _positive(args.duration, "duration")
    if not math.isfinite(args.start_offset) or args.start_offset < 0:
        raise InvalidArgumentError("start-offset must be finite and non-negative")
    replay_qos = _replay_qos(cfg, args)
    limits = ReadLimits(file_bytes=args.max_input_file_bytes)
    filters = {normalize_name(topic) for topic in args.topic or ()}
    published = 0
    incomplete = False
    integrity: list[dict[str, Any]] = []
    effective_qos: dict[str, dict[str, Any]] = {}
    with ToolSession(cfg) as session:
        try:
            for filename in args.files:
                with open(filename, "rb") as file:
                    original = os.fstat(file.fileno())
                    preflight = McapStream(file, limits, validate_crcs=False)
                    selected: dict[int, tuple[Channel, type, Any]] = {}
                    # Metadata planning is streaming and bounded, not a payload
                    # cache. All selected modes/Providers are checked before
                    # the first endpoint is created; CRCs are checked on replay.
                    for record in preflight.records():
                        if isinstance(record, Channel) and (
                            not filters or record.topic in filters
                        ):
                            cls, info = _verify_channel(
                                preflight, record, cfg.runtime_mode.name.lower()
                            )
                            selected[record.id] = (record, cls, info)
                    if not selected:
                        raise NotFoundError(
                            "No selected Provider channels in recording"
                        )
                    current = os.fstat(file.fileno())
                    if (current.st_size, current.st_mtime_ns, current.st_ino) != (
                        original.st_size,
                        original.st_mtime_ns,
                        original.st_ino,
                    ):
                        raise McapFormatError("MCAP changed during metadata planning")
                    file.seek(0)
                    stream = McapStream(file, limits)
                    publishers: dict[int, Any] = {}
                    first_log: int | None = None
                    previous_log: int | None = None
                    target = time.monotonic()
                    try:
                        for channel_id, (channel, cls, _) in selected.items():
                            pub = session.node.create_publisher(
                                cls, channel.topic, replay_qos
                            )
                            publishers[channel_id] = pub
                            effective_qos[channel.topic] = _verify_effective_qos(
                                pub.actual_qos(), args
                            )
                        ready_deadline = time.monotonic() + cfg.discover_sec
                        while publishers and any(
                            pub.matched_subscriber_count() == 0
                            for pub in publishers.values()
                        ):
                            remaining = ready_deadline - time.monotonic()
                            if remaining <= 0:
                                break
                            session.executor.spin_once(min(0.05, remaining))
                            if session.interrupted:
                                raise KeyboardInterrupt()
                        for record in stream.records():
                            if (
                                not isinstance(record, Message)
                                or record.channel_id not in selected
                            ):
                                continue
                            channel, cls, info = selected[record.channel_id]
                            if stream.channels[record.channel_id] != channel:
                                raise McapFormatError(
                                    "Channel changed between planning and replay"
                                )
                            if first_log is None:
                                first_log = record.log_time
                            elapsed = (record.log_time - first_log) / 1e9
                            if elapsed < args.start_offset:
                                continue
                            if (
                                args.duration is not None
                                and elapsed > args.start_offset + args.duration
                            ):
                                incomplete = True
                                break
                            if (
                                cdr_representation(record.data)
                                != channel.metadata["dcl.representation"]
                            ):
                                raise TypeMismatchError(
                                    "CDR encapsulation disagrees with Channel"
                                )
                            message = dclpy.deserialize_message(
                                record.data,
                                cls,
                                context=session.context,
                                topic_identity=dclpy.TopicIdentity(
                                    channel.topic, info.wire_type_name
                                ),
                                recorded_schema_digest=info.schema_digest,
                            )
                            if previous_log is not None:
                                target += (
                                    max(0, record.log_time - previous_log)
                                    / 1e9
                                    / args.rate
                                )
                            previous_log = record.log_time
                            while time.monotonic() < target:
                                session.executor.spin_once(
                                    min(0.05, max(0.0, target - time.monotonic()))
                                )
                                if session.interrupted:
                                    raise KeyboardInterrupt()
                            if session.interrupted:
                                raise KeyboardInterrupt()
                            publishers[record.channel_id].publish(message)
                            published += 1
                        integrity.append(dict(stream.integrity))
                        current = os.fstat(file.fileno())
                        if (current.st_size, current.st_mtime_ns) != (
                            original.st_size,
                            original.st_mtime_ns,
                        ):
                            raise McapFormatError("MCAP changed while replaying")
                    finally:
                        for publisher in publishers.values():
                            publisher.close()
                if incomplete:
                    break
        except BaseException as exc:
            emit_result(
                {
                    "published": published,
                    "failed": 1,
                    "partial": published > 0,
                    "complete": False,
                    "first_error": str(exc),
                    "integrity": integrity,
                },
                output_format=cfg.output_format,
            )
            if isinstance(exc, McapUnsupportedError):
                raise UnsupportedError(str(exc)) from exc
            raise
    emit_result(
        {
            "published": published,
            "failed": 0,
            "partial": incomplete,
            "complete": not incomplete,
            "integrity": integrity,
            "effective_qos": effective_qos,
            "domain_id": cfg.domain_id,
            "runtime_mode": cfg.runtime_mode.name,
        },
        output_format=cfg.output_format,
    )
    return EXIT_OK
