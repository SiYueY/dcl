"""Provider-based topic data access and local arrival measurements."""

from __future__ import annotations

import base64
import math
import statistics
import time
from typing import Any

from dclpy.exceptions import (
    DclpyTimeoutError,
    InvalidArgumentError,
    NotFoundError,
    TypeMismatchError,
    UnsupportedError,
)

import dclpy

from .exit_codes import EXIT_OK
from .formatting import emit_ndjson, emit_result
from .payload import message_to_dict, parse_structured_text, populate_message
from .runtime import SessionConfig, ToolSession, normalize_name, wire_to_logical_type


def _find_topic_wire_types(snapshot: Any, topic: str) -> list[str]:
    item = next((item for item in snapshot.topics if item.topic_name == topic), None)
    return (
        sorted({ep.wire_type for ep in item.endpoints if ep.wire_type}) if item else []
    )


def resolve_topic_provider(
    session: ToolSession, topic: str, explicit_type: str | None = None
) -> tuple[type, Any]:
    candidates = _find_topic_wire_types(session.discover_graph(), topic)
    if len(candidates) > 1:
        raise TypeMismatchError(f"Conflicting wire types on '{topic}': {candidates}")
    candidate = explicit_type or (candidates[0] if candidates else None)
    if candidate is None:
        raise NotFoundError(f"No discovered type or explicit Provider for '{topic}'")
    info = dclpy.describe_interface(wire_to_logical_type(candidate))
    cls = dclpy.resolve_interface(info.canonical_name)
    if info.kind != dclpy.InterfaceKind.MESSAGE:
        raise TypeMismatchError("Topic data access requires a Message Provider")
    if not info.wire_type_name:
        raise UnsupportedError("Provider does not declare its wire type")
    if candidates and info.wire_type_name != candidates[0]:
        raise TypeMismatchError("Provider wire type conflicts with discovered endpoint")
    return cls, info


def require_schema(info: Any) -> tuple[str, str, str]:
    fields = (info.schema_name, info.schema_encoding, info.schema_text)
    if not info.schema_digest or not all(
        isinstance(value, str) and value for value in fields
    ):
        raise UnsupportedError(
            f"Provider '{info.canonical_name}' has no verified schema bundle/digest"
        )
    if info.schema_encoding not in {"ros2idl", "ros2msg", "omgidl"}:
        raise UnsupportedError(
            "Provider schema encoding is outside the qualified registry encodings"
        )
    if len(info.schema_text.encode("utf-8")) > 1048576:
        raise UnsupportedError("Provider schema exceeds the 1 MiB Tool limit")
    return fields


def _bounds(count: int | None, duration: float | None) -> None:
    if count is not None and count <= 0:
        raise InvalidArgumentError("--count must be positive")
    if duration is not None and (not math.isfinite(duration) or duration <= 0):
        raise InvalidArgumentError("--duration must be finite and positive")


def _receive(
    session: ToolSession, done: Any, duration: float, require_complete: bool = False
) -> None:
    deadline = time.monotonic() + duration
    while not done() and not session.interrupted:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            if require_complete:
                raise DclpyTimeoutError("Timed out waiting for requested sample count")
            return
        session.executor.spin_once(min(0.05, remaining))
    if session.interrupted:
        raise KeyboardInterrupt("Interrupted by user")


def cmd_topic_idl(cfg: SessionConfig, args: Any) -> int:
    topic = normalize_name(args.topic)
    with ToolSession(cfg) as session:
        _, info = resolve_topic_provider(session, topic, getattr(args, "type", None))
        name, encoding, text = require_schema(info)
        emit_result(
            {
                "topic": topic,
                "wire_type_name": info.wire_type_name,
                "schema_name": name,
                "format": encoding,
                "idl": text,
            },
            output_format=cfg.output_format,
            text_renderer=lambda data: data["idl"],
        )
    return EXIT_OK


def cmd_topic_echo(cfg: SessionConfig, args: Any) -> int:
    topic = normalize_name(args.topic)
    count, duration = args.count, args.duration
    _bounds(count, duration)
    with ToolSession(cfg) as session:
        cls, info = resolve_topic_provider(session, topic, args.type)
        identity = dclpy.TopicIdentity(topic, info.wire_type_name)
        received = 0

        def callback(message: Any, metadata: Any) -> None:
            nonlocal received
            if count is not None and received >= count:
                return
            received += 1
            result = {
                "topic": topic,
                "sequence": received,
                "payload_kind": "typed_reencoded",
            }
            if args.raw:
                sample = dclpy.serialize_message(
                    message, identity, context=session.context
                )
                result["cdr_base64"] = base64.b64encode(bytes(sample.payload)).decode(
                    "ascii"
                )
            else:
                result["data"] = message_to_dict(message)
            result["source_timestamp_valid"] = bool(metadata.writer_timestamp_valid)
            if cfg.output_format == "json":
                emit_ndjson(result)
            else:
                emit_result(result, output_format="text")

        qos = dclpy.Qos.keep_last(10)
        if args.transient_local:
            qos.set_durability(dclpy.DurabilityKind.TRANSIENT_LOCAL)
        subscription = session.node.create_subscription(
            cls, topic, callback, qos, with_message_info=True
        )
        try:
            _receive(
                session,
                lambda: count is not None and received >= count,
                duration if duration is not None else cfg.timeout_sec,
                require_complete=count is not None and duration is None,
            )
        finally:
            subscription.close()
    return EXIT_OK


def cmd_topic_pub(cfg: SessionConfig, args: Any) -> int:
    topic = normalize_name(args.topic)
    times = 1 if args.once else args.times
    if times <= 0 or not math.isfinite(args.rate) or args.rate <= 0:
        raise InvalidArgumentError("--times and --rate must be positive and finite")
    with ToolSession(cfg) as session:
        cls, info = resolve_topic_provider(session, topic, args.type)
        message = populate_message(cls, parse_structured_text(args.value))
        qos = dclpy.Qos.keep_last(10)
        if args.transient_local:
            qos.set_durability(dclpy.DurabilityKind.TRANSIENT_LOCAL)
        publisher = session.node.create_publisher(cls, topic, qos)
        try:
            deadline = time.monotonic() + cfg.timeout_sec
            while (
                publisher.matched_subscriber_count() == 0
                and time.monotonic() < deadline
            ):
                session.executor.spin_once(
                    min(0.05, max(0.0, deadline - time.monotonic()))
                )
                if session.interrupted:
                    raise KeyboardInterrupt()
            started = time.monotonic()
            for index in range(times):
                while time.monotonic() < started + index / args.rate:
                    session.executor.spin_once(
                        min(0.05, started + index / args.rate - time.monotonic())
                    )
                    if session.interrupted:
                        raise KeyboardInterrupt()
                publisher.publish(message)
            emit_result(
                {"topic": topic, "wire_type": info.wire_type_name, "published": times},
                output_format=cfg.output_format,
            )
        finally:
            publisher.close()
    return EXIT_OK


def _collect_local_topic_samples(
    cfg: SessionConfig, args: Any
) -> tuple[str, list[tuple[float, int]]]:
    topic = normalize_name(args.topic)
    _bounds(args.count, args.duration)
    samples: list[tuple[float, int]] = []
    with ToolSession(cfg) as session:
        cls, info = resolve_topic_provider(session, topic, args.type)
        identity = dclpy.TopicIdentity(topic, info.wire_type_name)

        def callback(message: Any, metadata: Any) -> None:
            del metadata
            received = time.monotonic()
            if args.count is not None and len(samples) >= args.count:
                return
            sample = dclpy.serialize_message(message, identity, context=session.context)
            samples.append((received, len(sample.payload)))

        subscription = session.node.create_subscription(
            cls, topic, callback, dclpy.Qos.keep_last(64), with_message_info=True
        )
        try:
            _receive(
                session,
                lambda: args.count is not None and len(samples) >= args.count,
                args.duration if args.duration is not None else cfg.timeout_sec,
            )
        finally:
            subscription.close()
    return info.wire_type_name, samples


def _measurement(cfg: SessionConfig, args: Any, bandwidth: bool) -> int:
    wire, samples = _collect_local_topic_samples(cfg, args)
    if len(samples) < 2 or samples[-1][0] <= samples[0][0]:
        raise DclpyTimeoutError(
            "Need at least two arrivals with a positive steady interval"
        )
    elapsed = samples[-1][0] - samples[0][0]
    data = {
        "topic": normalize_name(args.topic),
        "wire_type": wire,
        "payload_kind": "typed_reencoded",
        "sample_count": len(samples),
        "elapsed_sec": elapsed,
    }
    if bandwidth:
        # The first arrival starts the observation window; only later bytes
        # belong to the interval in the denominator.
        sizes = [sample[1] for sample in samples[1:]]
        data.update(
            total_bytes=sum(sizes),
            bytes_per_sec=sum(sizes) / elapsed,
            mean_bytes=statistics.fmean(sizes),
            min_bytes=min(sizes),
            max_bytes=max(sizes),
        )
    else:
        deltas = [b[0] - a[0] for a, b in zip(samples, samples[1:])]
        data.update(
            average_rate_hz=(len(samples) - 1) / elapsed,
            min_delta_sec=min(deltas),
            max_delta_sec=max(deltas),
            std_dev_sec=statistics.pstdev(deltas),
        )
    emit_result(data, output_format=cfg.output_format)
    return EXIT_OK


def cmd_topic_hz(cfg: SessionConfig, args: Any) -> int:
    return _measurement(cfg, args, False)


def cmd_topic_bw(cfg: SessionConfig, args: Any) -> int:
    return _measurement(cfg, args, True)
