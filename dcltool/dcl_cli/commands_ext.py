"""Extended Generic / Introspection / Observability CLI commands (S3-10)."""
from __future__ import annotations

import base64
import math
import pathlib
import statistics
import time
from typing import Any

import dclpy
from dclpy.exceptions import (
    DclpyTimeoutError,
    InvalidArgumentError,
    NotFoundError,
    TypeMismatchError,
    UnsupportedError,
)

from .exit_codes import EXIT_OK
from .formatting import emit_ndjson, emit_result
from .payload import message_to_dict, parse_structured_text, populate_message
from .runtime import (
    SessionConfig,
    ToolSession,
    logical_to_wire_type,
    normalize_name,
    wire_to_logical_type,
)


def _find_topic_wire_types(snap: Any, topic: str) -> list[str]:
    t_info = next((t for t in snap.topics if t.topic_name == topic), None)
    if t_info is None:
        return []
    return sorted({ep.wire_type for ep in t_info.endpoints if ep.wire_type})


def _try_resolve_static_provider(type_or_wire: str) -> tuple[type, str] | None:
    logical = wire_to_logical_type(type_or_wire)
    try:
        info = dclpy.describe_interface(logical)
        cls = dclpy.resolve_interface(info.canonical_name)
        return cls, info.wire_type_name or logical_to_wire_type(info.canonical_name)
    except Exception:
        return None


def _load_runtime_type(
    session: ToolSession,
    topic: str,
    *,
    archive_path: str | None,
    timeout_sec: float,
) -> dclpy.RuntimeType:
    if archive_path:
        raw = pathlib.Path(archive_path).read_bytes()
        archive = dclpy.TypeArchive.from_bytes(raw)
        return session.context.import_type_archive(archive)
    try:
        return session.context.resolve_topic_type(topic, timeout_sec=timeout_sec)
    except TypeMismatchError as exc:
        snap = session.context.graph_snapshot()
        candidates = _find_topic_wire_types(snap, topic)
        raise TypeMismatchError(
            f"Ambiguous or conflicting runtime types on '{topic}': {candidates} ({exc})"
        ) from exc


def _build_dynamic_value(rt: dclpy.RuntimeType, data: Any) -> dclpy.DynamicValue:
    """Populate a DynamicValue via public DynamicValueBuilder + RuntimeType.members()."""
    builder = dclpy.DynamicValueBuilder.create(rt)
    if data is None or data == {}:
        return builder.build()
    if not isinstance(data, dict):
        raise InvalidArgumentError(
            f"Expected mapping for dynamic type '{rt.identity.wire_type_name}'"
        )
    members_by_name = {m.name: m for m in rt.members()}
    for key, val in data.items():
        if key not in members_by_name:
            raise InvalidArgumentError(
                f"Unknown member '{key}' on runtime type '{rt.identity.wire_type_name}'"
            )
        m = members_by_name[key]
        path = [dclpy.MemberPathElement.member(m.id)]
        _assign_dynamic_field(builder, path, m.kind, val)
    return builder.build()


def _assign_dynamic_field(
    builder: dclpy.DynamicValueBuilder,
    path: list[dclpy.MemberPathElement],
    kind: dclpy.DynamicKind,
    val: Any,
) -> None:
    if kind == dclpy.DynamicKind.BOOLEAN:
        if type(val) is not bool:
            raise InvalidArgumentError(f"Expected bool, got {type(val).__name__}")
        builder.set_bool(path, val)
    elif kind == dclpy.DynamicKind.SIGNED_INTEGER:
        if type(val) is not int:
            raise InvalidArgumentError(f"Expected int, got {type(val).__name__}")
        builder.set_int64(path, val)
    elif kind == dclpy.DynamicKind.UNSIGNED_INTEGER:
        if type(val) is not int or val < 0:
            raise InvalidArgumentError(f"Expected unsigned int, got {val!r}")
        builder.set_uint64(path, val)
    elif kind == dclpy.DynamicKind.FLOATING_POINT:
        if type(val) not in (int, float):
            raise InvalidArgumentError(f"Expected float, got {type(val).__name__}")
        builder.set_double(path, float(val))
    elif kind == dclpy.DynamicKind.STRING:
        if not isinstance(val, str):
            raise InvalidArgumentError(f"Expected str, got {type(val).__name__}")
        builder.set_string(path, val)
    elif kind == dclpy.DynamicKind.ENUM:
        if type(val) is not int:
            raise InvalidArgumentError(f"Expected enum int, got {type(val).__name__}")
        builder.set_int64(path, val)
    else:
        raise UnsupportedError(
            f"Generic CLI construction for member kind {kind.name} is unsupported"
        )


def cmd_topic_idl(cfg: SessionConfig, args: Any) -> int:
    topic = normalize_name(args.topic)
    archive_path = getattr(args, "archive", None)
    with ToolSession(cfg) as session:
        if not archive_path:
            session.discover_graph()
        rt = _load_runtime_type(
            session, topic, archive_path=archive_path, timeout_sec=cfg.timeout_sec
        )
        schema = rt.schema(dclpy.SchemaFormat.OMG_IDL)
        data = {
            "topic": topic,
            "wire_type_name": rt.identity.wire_type_name,
            "type_identity_level": rt.identity.level.name,
            "format": schema.format.name,
            "idl": schema.text,
        }
        emit_result(
            data,
            output_format=cfg.output_format,
            text_renderer=lambda d: d["idl"],
        )
    return EXIT_OK


def cmd_topic_keys(cfg: SessionConfig, args: Any) -> int:
    topic = normalize_name(args.topic)
    archive_path = getattr(args, "archive", None)
    with ToolSession(cfg) as session:
        if not archive_path:
            session.discover_graph()
        rt = _load_runtime_type(
            session, topic, archive_path=archive_path, timeout_sec=cfg.timeout_sec
        )
        key_members = rt.key_members()
        data = {
            "topic": topic,
            "wire_type_name": rt.identity.wire_type_name,
            "keyed": len(key_members) > 0,
            "key_members": [
                {"id": int(m.id), "name": m.name, "kind": m.kind.name}
                for m in key_members
            ],
        }
        emit_result(data, output_format=cfg.output_format)
    return EXIT_OK


def _resolve_topic_endpoint_path(
    session: ToolSession,
    topic: str,
    *,
    explicit_type: str | None,
    archive_path: str | None,
    prefer_generic: bool,
    timeout_sec: float,
) -> tuple[str, Any, str]:
    """Return ('typed', msg_cls, wire_type) or ('generic', runtime_type, wire_type)."""
    if archive_path:
        rt = _load_runtime_type(session, topic, archive_path=archive_path, timeout_sec=timeout_sec)
        return "generic", rt, rt.identity.wire_type_name

    if explicit_type and not prefer_generic:
        static = _try_resolve_static_provider(explicit_type)
        if static is not None:
            return "typed", static[0], static[1]

    snap = session.discover_graph()
    wire_types = _find_topic_wire_types(snap, topic)
    if len(wire_types) > 1:
        raise TypeMismatchError(
            f"Multiple wire types discovered on '{topic}': {wire_types}"
        )

    if not prefer_generic:
        candidate = explicit_type or (wire_types[0] if wire_types else None)
        if candidate is not None:
            static = _try_resolve_static_provider(candidate)
            if static is not None:
                return "typed", static[0], static[1]

    # Generic fallback via RuntimeType
    rt = _load_runtime_type(session, topic, archive_path=None, timeout_sec=timeout_sec)
    return "generic", rt, rt.identity.wire_type_name


def cmd_topic_echo(cfg: SessionConfig, args: Any) -> int:
    topic = normalize_name(args.topic)
    count = getattr(args, "count", None)
    duration = getattr(args, "duration", None)
    explicit_type = getattr(args, "type", None)
    archive_path = getattr(args, "archive", None)
    raw_mode = bool(getattr(args, "raw", False))

    if count is not None and count <= 0:
        raise InvalidArgumentError("--count must be positive")
    if duration is not None and duration <= 0.0:
        raise InvalidArgumentError("--duration must be positive")

    qos = dclpy.QoSProfile(
        depth=10,
        reliability=dclpy.qos.ReliabilityPolicy.RELIABLE,
        durability=dclpy.qos.DurabilityPolicy.TRANSIENT_LOCAL
        if getattr(args, "transient_local", False)
        else dclpy.qos.DurabilityPolicy.VOLATILE,
    )

    with ToolSession(cfg) as session:
        path_kind, target_type, wire_type = _resolve_topic_endpoint_path(
            session,
            topic,
            explicit_type=explicit_type,
            archive_path=archive_path,
            prefer_generic=raw_mode,
            timeout_sec=cfg.timeout_sec,
        )
        received = 0
        sub: Any = None

        def emit_sample(payload_obj: Any, *, raw_bytes: bytes | None = None) -> None:
            nonlocal received
            received += 1
            rec: dict[str, Any] = {
                "topic": topic,
                "mode": path_kind,
                "wire_type": wire_type,
                "received_ns": time.time_ns(),
                "sequence": received,
            }
            if raw_mode and raw_bytes is not None:
                rec["raw_cdr_base64"] = base64.b64encode(raw_bytes).decode("ascii")
                rec["byte_length"] = len(raw_bytes)
            else:
                rec["data"] = payload_obj
            if cfg.output_format == "json":
                emit_ndjson(rec)
            else:
                emit_result(rec, output_format="text")

        try:
            if path_kind == "typed":
                def on_typed(msg: Any) -> None:
                    if count is not None and received >= count:
                        return
                    emit_sample(message_to_dict(msg))

                sub = session.node.create_subscription(target_type, topic, on_typed, qos)
            else:
                rt: dclpy.RuntimeType = target_type

                def on_generic(sample: dclpy.SerializedSample) -> None:
                    if count is not None and received >= count:
                        return
                    raw_b = bytes(sample.payload)
                    if raw_mode:
                        emit_sample(None, raw_bytes=raw_b)
                    else:
                        dv = sample.decode(rt)
                        emit_sample(message_to_dict(dv))

                sub = session.node.create_generic_subscription(topic, rt, on_generic, qos)

            deadline_sec = duration if duration is not None else cfg.timeout_sec
            deadline = time.monotonic() + deadline_sec
            while not session.interrupted:
                if count is not None and received >= count:
                    break
                rem = deadline - time.monotonic()
                if rem <= 0.0:
                    if count is not None and received < count and duration is None:
                        raise DclpyTimeoutError(
                            f"Timed out waiting for {count} samples on '{topic}' (got {received})"
                        )
                    break
                session.executor.spin_once(min(0.05, rem))
            if session.interrupted:
                raise KeyboardInterrupt("Interrupted by user")
        finally:
            if sub is not None:
                sub.close()
    return EXIT_OK


def cmd_topic_pub(cfg: SessionConfig, args: Any) -> int:
    topic = normalize_name(args.topic)
    iface = args.type
    parsed = parse_structured_text(args.value)
    times = 1 if getattr(args, "once", False) else int(getattr(args, "times", 1))
    rate_hz = float(getattr(args, "rate", 1.0))
    archive_path = getattr(args, "archive", None)
    if times <= 0:
        raise InvalidArgumentError("--times must be positive")
    if rate_hz <= 0.0 or not math.isfinite(rate_hz):
        raise InvalidArgumentError("--rate must be finite and positive")

    qos = dclpy.QoSProfile(
        depth=10,
        reliability=dclpy.qos.ReliabilityPolicy.RELIABLE,
        durability=dclpy.qos.DurabilityPolicy.TRANSIENT_LOCAL
        if getattr(args, "transient_local", False)
        else dclpy.qos.DurabilityPolicy.VOLATILE,
    )

    with ToolSession(cfg) as session:
        static = None if archive_path else _try_resolve_static_provider(iface)
        pub: Any = None
        published = 0
        period = 1.0 / rate_hz
        try:
            if static is not None:
                msg_cls, wire_type = static
                msg = populate_message(msg_cls, parsed)
                pub = session.node.create_publisher(msg_cls, topic, qos)
                mode = "typed"
                if cfg.discover_sec > 0.0:
                    session.spin_for(min(0.2, cfg.discover_sec))
                for i in range(times):
                    if session.interrupted:
                        raise KeyboardInterrupt("Interrupted by user")
                    pub.publish(msg)
                    published += 1
                    if i + 1 < times:
                        session.spin_for(period)
            else:
                rt = _load_runtime_type(
                    session, topic, archive_path=archive_path, timeout_sec=cfg.timeout_sec
                )
                wire_type = rt.identity.wire_type_name
                dv = _build_dynamic_value(rt, parsed)
                sample = rt.encode(dclpy.TopicIdentity(topic, wire_type), dv)
                pub = session.node.create_generic_publisher(topic, rt, qos)
                mode = "generic"
                if cfg.discover_sec > 0.0:
                    session.spin_for(min(0.2, cfg.discover_sec))
                for i in range(times):
                    if session.interrupted:
                        raise KeyboardInterrupt("Interrupted by user")
                    pub.publish(sample)
                    published += 1
                    if i + 1 < times:
                        session.spin_for(period)

            emit_result(
                {
                    "topic": topic,
                    "mode": mode,
                    "wire_type": wire_type,
                    "published_count": published,
                },
                output_format=cfg.output_format,
            )
        finally:
            if pub is not None:
                pub.close()
    return EXIT_OK


def _collect_local_topic_samples(
    cfg: SessionConfig,
    topic: str,
    *,
    count: int | None,
    duration: float | None,
    archive_path: str | None,
    explicit_type: str | None,
) -> tuple[str, str, list[tuple[float, int]]]:
    """Collect (monotonic_timestamp_sec, serialized_byte_size) pairs via public APIs."""
    qos = dclpy.QoSProfile(depth=64)
    samples: list[tuple[float, int]] = []
    with ToolSession(cfg) as session:
        path_kind, target_type, wire_type = _resolve_topic_endpoint_path(
            session,
            topic,
            explicit_type=explicit_type,
            archive_path=archive_path,
            prefer_generic=False,
            timeout_sec=cfg.timeout_sec,
        )
        tid = dclpy.TopicIdentity(topic, wire_type)
        sub: Any = None
        try:
            if path_kind == "generic":
                def on_gen(sample: dclpy.SerializedSample) -> None:
                    samples.append((time.monotonic(), len(sample.payload)))

                sub = session.node.create_generic_subscription(topic, target_type, on_gen, qos)
            else:
                def on_typed(msg: Any) -> None:
                    ser = dclpy.serialize_message(msg, tid, context=session.context)
                    samples.append((time.monotonic(), len(ser.payload)))

                sub = session.node.create_subscription(target_type, topic, on_typed, qos)

            deadline = time.monotonic() + (duration if duration is not None else cfg.timeout_sec)
            while not session.interrupted:
                if count is not None and len(samples) >= count:
                    break
                rem = deadline - time.monotonic()
                if rem <= 0.0:
                    break
                session.executor.spin_once(min(0.02, rem))
            if session.interrupted:
                raise KeyboardInterrupt("Interrupted by user")
        finally:
            if sub is not None:
                sub.close()
    return path_kind, wire_type, samples


def cmd_topic_hz(cfg: SessionConfig, args: Any) -> int:
    topic = normalize_name(args.topic)
    count = getattr(args, "count", None)
    duration = getattr(args, "duration", None)
    archive_path = getattr(args, "archive", None)
    explicit_type = getattr(args, "type", None)

    path_kind, wire_type, samples = _collect_local_topic_samples(
        cfg,
        topic,
        count=count,
        duration=duration,
        archive_path=archive_path,
        explicit_type=explicit_type,
    )
    if len(samples) < 2:
        raise DclpyTimeoutError(
            f"Need at least 2 samples to measure rate on '{topic}' (got {len(samples)})"
        )
    deltas = [samples[i][0] - samples[i - 1][0] for i in range(1, len(samples))]
    mean_dt = statistics.fmean(deltas)
    rate_hz = (1.0 / mean_dt) if mean_dt > 0.0 else 0.0
    data = {
        "topic": topic,
        "mode": path_kind,
        "wire_type": wire_type,
        "sample_count": len(samples),
        "average_rate_hz": rate_hz,
        "min_delta_sec": min(deltas),
        "max_delta_sec": max(deltas),
        "std_dev_sec": statistics.pstdev(deltas) if len(deltas) > 1 else 0.0,
    }
    emit_result(data, output_format=cfg.output_format)
    return EXIT_OK


def cmd_topic_bw(cfg: SessionConfig, args: Any) -> int:
    topic = normalize_name(args.topic)
    count = getattr(args, "count", None)
    duration = getattr(args, "duration", None)
    archive_path = getattr(args, "archive", None)
    explicit_type = getattr(args, "type", None)

    path_kind, wire_type, samples = _collect_local_topic_samples(
        cfg,
        topic,
        count=count,
        duration=duration,
        archive_path=archive_path,
        explicit_type=explicit_type,
    )
    if len(samples) < 2:
        raise DclpyTimeoutError(
            f"Need at least 2 samples to measure bandwidth on '{topic}' (got {len(samples)})"
        )
    elapsed = samples[-1][0] - samples[0][0]
    sizes = [s[1] for s in samples]
    total_bytes = sum(sizes)
    bps = (total_bytes / elapsed) if elapsed > 0.0 else 0.0
    data = {
        "topic": topic,
        "mode": path_kind,
        "wire_type": wire_type,
        "sample_count": len(samples),
        "elapsed_sec": elapsed,
        "total_bytes": total_bytes,
        "bytes_per_sec": bps,
        "mean_bytes": statistics.fmean(sizes),
        "min_bytes": min(sizes),
        "max_bytes": max(sizes),
    }
    emit_result(data, output_format=cfg.output_format)
    return EXIT_OK


def _format_metric_snapshot(snap: dclpy.StatisticsSnapshot) -> dict[str, Any]:
    samples_out = []
    unit_name = None
    for s in snap.raw_samples:
        unit_name = s.value.unit.name
        val = (
            s.value.as_float64()
            if s.value.kind == dclpy.MetricValueKind.FLOAT64
            else int(s.value.as_uint64())
        )
        samples_out.append(
            {
                "observed_at_ns": int(s.observed_at.nanoseconds),
                "unit": unit_name,
                "value": val,
            }
        )
    return {
        "kind": snap.kind.name,
        "availability": snap.availability.name,
        "unit": unit_name,
        "diagnostic": snap.diagnostic,
        "sample_count": len(samples_out),
        "samples": samples_out,
    }


def _query_metric_for_targets(
    session: ToolSession,
    kind: dclpy.MetricKind,
    targets: list[dclpy.MetricTarget],
) -> dict[str, Any]:
    if not session.config.enable_statistics:
        # Still probe public metric_targets to distinguish UNSUPPORTED vs NOT_ENABLED honestly
        try:
            session.context.metric_targets(kind)
        except UnsupportedError as exc:
            return {
                "kind": kind.name,
                "availability": dclpy.MetricAvailability.UNSUPPORTED.name,
                "unit": None,
                "diagnostic": str(exc),
                "sample_count": 0,
                "samples": [],
            }
        return {
            "kind": kind.name,
            "availability": dclpy.MetricAvailability.NOT_ENABLED.name,
            "unit": None,
            "diagnostic": "Statistics collection is not enabled (pass --enable-statistics)",
            "sample_count": 0,
            "samples": [],
        }

    if not targets:
        try:
            avail_targets = session.context.metric_targets(kind)
        except UnsupportedError as exc:
            return {
                "kind": kind.name,
                "availability": dclpy.MetricAvailability.UNSUPPORTED.name,
                "unit": None,
                "diagnostic": str(exc),
                "sample_count": 0,
                "samples": [],
            }
        return {
            "kind": kind.name,
            "availability": dclpy.MetricAvailability.INSUFFICIENT_DATA.name,
            "unit": None,
            "diagnostic": f"No matching discovered endpoints for target ({len(avail_targets)} global targets)",
            "sample_count": 0,
            "samples": [],
        }

    best: dict[str, Any] | None = None
    for t in targets:
        q = dclpy.MetricQuery()
        q.kind = kind
        q.target = t
        try:
            snap = session.context.query_statistics(q)
        except InvalidArgumentError:
            continue
        except UnsupportedError as exc:
            return {
                "kind": kind.name,
                "availability": dclpy.MetricAvailability.UNSUPPORTED.name,
                "unit": None,
                "diagnostic": str(exc),
                "sample_count": 0,
                "samples": [],
            }
        rec = _format_metric_snapshot(snap)
        if best is None or rec["availability"] == "AVAILABLE":
            best = rec
            if rec["availability"] == "AVAILABLE":
                break
    if best is None:
        return {
            "kind": kind.name,
            "availability": dclpy.MetricAvailability.INSUFFICIENT_DATA.name,
            "unit": None,
            "diagnostic": "No compatible metric target for requested MetricKind",
            "sample_count": 0,
            "samples": [],
        }
    return best


def _topic_metric_targets(snap: Any, topic: str) -> list[dclpy.MetricTarget]:
    t_info = next((t for t in snap.topics if t.topic_name == topic), None)
    if t_info is None:
        return []
    targets: list[dclpy.MetricTarget] = []
    writers = [ep.endpoint_gid for ep in t_info.endpoints if ep.kind == dclpy.EndpointKind.PUBLISHER]
    readers = [ep.endpoint_gid for ep in t_info.endpoints if ep.kind == dclpy.EndpointKind.SUBSCRIBER]
    for w in writers:
        for r in readers:
            targets.append(dclpy.MetricTarget.endpoint_pair(w, r))
    for w in writers:
        targets.append(dclpy.MetricTarget.writer(w))
    for r in readers:
        targets.append(dclpy.MetricTarget.reader(r))
    return targets


def _node_metric_targets(snap: Any, node_name: str) -> list[dclpy.MetricTarget]:
    targets: list[dclpy.MetricTarget] = []
    seen_pgids: set[bytes] = set()
    for t in snap.topics:
        for ep in t.endpoints:
            if not ep.node_name:
                continue
            fqn = (
                f"/{ep.node_name}"
                if ep.node_namespace in ("", "/")
                else f"{ep.node_namespace.rstrip('/')}/{ep.node_name}"
            )
            if fqn == node_name:
                pgid = ep.participant_gid
                key = bytes(pgid.data) if hasattr(pgid, "data") else repr(pgid).encode()
                if key not in seen_pgids:
                    seen_pgids.add(key)
                    targets.append(dclpy.MetricTarget.participant(pgid))
    return targets


def cmd_topic_latency(cfg: SessionConfig, args: Any) -> int:
    topic = normalize_name(args.topic)
    with ToolSession(cfg) as session:
        snap = session.discover_graph(wait_sec=min(0.2, cfg.discover_sec))
        targets = _topic_metric_targets(snap, topic)
        hist = _query_metric_for_targets(session, dclpy.MetricKind.HISTORY_LATENCY, targets)
        net = _query_metric_for_targets(session, dclpy.MetricKind.NETWORK_LATENCY, targets)
        data = {
            "topic": topic,
            "statistics_enabled": bool(cfg.enable_statistics),
            "matched_target_count": len(targets),
            "history_latency": hist,
            "network_latency": net,
        }
        emit_result(data, output_format=cfg.output_format)
    return EXIT_OK


def cmd_topic_loss(cfg: SessionConfig, args: Any) -> int:
    topic = normalize_name(args.topic)
    with ToolSession(cfg) as session:
        snap = session.discover_graph(wait_sec=min(0.2, cfg.discover_sec))
        targets = _topic_metric_targets(snap, topic)
        pkts = _query_metric_for_targets(session, dclpy.MetricKind.RTPS_PACKETS_LOST, targets)
        bts = _query_metric_for_targets(session, dclpy.MetricKind.RTPS_BYTES_LOST, targets)
        resent = _query_metric_for_targets(session, dclpy.MetricKind.RESENT_DATA, targets)
        data = {
            "topic": topic,
            "statistics_enabled": bool(cfg.enable_statistics),
            "matched_target_count": len(targets),
            "rtps_packets_lost": pkts,
            "rtps_bytes_lost": bts,
            "resent_data": resent,
        }
        emit_result(data, output_format=cfg.output_format)
    return EXIT_OK


def cmd_node_stats(cfg: SessionConfig, args: Any) -> int:
    target_node = normalize_name(args.node)
    with ToolSession(cfg) as session:
        snap = session.discover_graph(wait_sec=min(0.2, cfg.discover_sec))
        targets = _node_metric_targets(snap, target_node)
        metrics = {}
        for kind in (
            dclpy.MetricKind.DATA_COUNT,
            dclpy.MetricKind.RTPS_PACKETS_SENT,
            dclpy.MetricKind.RTPS_BYTES_SENT,
            dclpy.MetricKind.RTPS_PACKETS_LOST,
            dclpy.MetricKind.PUBLICATION_THROUGHPUT,
            dclpy.MetricKind.SUBSCRIPTION_THROUGHPUT,
        ):
            metrics[kind.name.lower()] = _query_metric_for_targets(session, kind, targets)
        data = {
            "node": target_node,
            "statistics_enabled": bool(cfg.enable_statistics),
            "matched_target_count": len(targets),
            "metrics": metrics,
        }
        emit_result(data, output_format=cfg.output_format)
    return EXIT_OK
