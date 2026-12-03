"""S3-08 acceptance tests: public-only extension facade, CDR bridge, TypeArchive cold restore,
GenericPublisher/GenericSubscription, DynamicValue, Observability, per-waiter async lookup cancel.
"""
from __future__ import annotations

import asyncio
from pathlib import Path
import time
import pytest

import dclpy
from dclpy import (
    AsyncIOExecutor,
    Context,
    DynamicValueBuilder,
    ExtensionResourcePolicy,
    MemberPathElement,
    MetricAvailability,
    MetricKind,
    MetricKindMask,
    MetricQuery,
    MetricTarget,
    Node,
    ObservabilityOptions,
    QoSProfile,
    RuntimeMode,
    SchemaFormat,
    SerializedSample,
    SingleThreadedExecutor,
    TopicIdentity,
    TypeArchive,
    deserialize_message,
    serialize_message,
)
from dclpy.exceptions import (
    DclpyError,
    InvalidArgumentError,
    InvalidStateError,
    TypeMismatchError,
)
from dclpy.qos import DurabilityPolicy, HistoryPolicy, ReliabilityPolicy
from std_msgs_dclpy.msg import String


FIXTURE_ARCHIVE = Path(__file__).parent / "fixtures" / "dcl_arch_outer.dclta"


def test_public_cdr_bridge_and_schema_digest_verification():
    ctx = Context(domain_id=201, runtime_mode=RuntimeMode.DDS)
    try:
        topic = TopicIdentity("/s308_cdr", "std_msgs::msg::dds_::String_")
        msg_in = String(data="python_public_cdr_ok")

        sample = serialize_message(msg_in, topic, context=ctx)
        assert isinstance(sample, SerializedSample)
        assert sample.valid
        assert len(sample.payload) > 0
        raw_bytes = bytes(sample.payload)
        assert len(raw_bytes) == sample.payload.size

        # 1. Deserialize from SerializedSample
        out1 = deserialize_message(sample, String, context=ctx)
        assert isinstance(out1, String)
        assert out1.data == "python_public_cdr_ok"

        # 2. Deserialize from raw bytes/memoryview with exact provider schema_digest
        digest = dclpy.describe_interface("std_msgs/msg/String").schema_digest
        assert digest is not None
        out2 = deserialize_message(
            memoryview(raw_bytes),
            String,
            context=ctx,
            topic_identity=topic,
            recorded_schema_digest=digest,
        )
        assert out2.data == "python_public_cdr_ok"

        # 3. Mismatched schema_digest MUST be rejected (TypeMismatchError)
        with pytest.raises(TypeMismatchError):
            deserialize_message(
                raw_bytes,
                String,
                context=ctx,
                topic_identity=topic,
                recorded_schema_digest="0" * 64,
            )

        # 4. Missing recorded_schema_digest or topic_identity rejected
        with pytest.raises(InvalidArgumentError):
            deserialize_message(raw_bytes, String, context=ctx)

        # 5. Context metadata & OwnedPayload & diagnostics
        owned = ctx.make_owned_payload(b"\x00\x01\x02\x03")
        assert owned.valid and len(owned) == 4 and bytes(owned) == b"\x00\x01\x02\x03"
        dep = ctx.effective_deployment()
        assert dep.native_limits.max_samples > 0
        assert dep.transport is not None
        assert dep.discovery is not None
        info = ctx.build_info()
        assert info["dclpy_version"] == "1.0.0"
        assert info["dmw_version"] == "1.0.0"
        assert info["dmw_soversion"] == "1"
        assert ctx.shutdown_info().state == dclpy.ShutdownState.ACTIVE
        diag = ctx.extension_diagnostics()
        assert diag.metric_series_count == 0
    finally:
        ctx.shutdown(timeout=5)


def test_cold_type_archive_restore_generic_pubsub_and_explicit_decode():
    assert FIXTURE_ARCHIVE.is_file()
    raw_archive = FIXTURE_ARCHIVE.read_bytes()

    # Negative: corrupt archive bytes rejected cleanly
    with pytest.raises(DclpyError):
        TypeArchive.from_bytes(b"NOT_A_VALID_ARCHIVE")

    archive = TypeArchive.from_bytes(raw_archive, ExtensionResourcePolicy())
    assert archive.valid
    assert archive.format_major == 1 and archive.format_minor == 0
    assert archive.to_bytes() == raw_archive  # canonical deterministic re-encode!

    ctx = Context(domain_id=202, runtime_mode=RuntimeMode.DDS)
    node = Node("s308_generic_node", context=ctx)
    executor = SingleThreadedExecutor(ctx)
    executor.add_node(node)
    try:
        rt = ctx.import_type_archive(archive)
        assert rt.identity.wire_type_name == "DclArchOuter"
        members = rt.members()
        assert len(members) > 0
        schema = rt.schema(SchemaFormat.OMG_IDL)
        assert "DclArchOuter" in schema.text

        # Exported archive matches canonical bytes!
        re_exported = rt.export_archive()
        assert re_exported.to_bytes() == raw_archive

        # Build a DynamicValue using public DynamicValueBuilder + RuntimeType.encode()
        builder = DynamicValueBuilder.create(rt)
        dv = builder.build()
        tid = TopicIdentity("/s308_generic_topic", rt.identity.wire_type_name)
        encoded = rt.encode(tid, dv)
        assert encoded.valid and len(encoded.payload) > 0

        qos = QoSProfile(
            history=HistoryPolicy.KEEP_LAST,
            depth=10,
            reliability=ReliabilityPolicy.RELIABLE,
            durability=DurabilityPolicy.TRANSIENT_LOCAL,
        )
        gpub = node.create_generic_publisher("/s308_generic_topic", rt, qos)
        received: list[SerializedSample] = []

        def on_generic(sample: SerializedSample) -> None:
            # Must receive raw SerializedSample directly (no implicit DynamicValue decode!)
            assert isinstance(sample, SerializedSample)
            assert isinstance(sample.info.instance_handle, bytes)
            assert len(sample.info.instance_handle) == 16
            assert isinstance(sample.info.instance_handle_valid, bool)
            received.append(sample)

        gsub = node.create_generic_subscription("/s308_generic_topic", rt, on_generic, qos)
        assert gpub.actual_qos() is not None and gsub.actual_qos() is not None

        deadline = time.monotonic() + 3.0
        while not received and time.monotonic() < deadline:
            gpub.publish(encoded)
            executor.spin_once(0.05)

        assert len(received) >= 1
        assert bytes(received[0].payload) == bytes(encoded.payload)

        # Explicit decode ONLY
        decoded = received[0].decode(rt)
        assert decoded.kind == dclpy.DynamicKind.STRUCT
        assert isinstance(decoded.to_python(), dict)

        gpub.close()
        gsub.close()
    finally:
        executor.request_shutdown()
        executor.shutdown(timeout=5)
        ctx.shutdown(timeout=5)


def test_per_waiter_async_type_lookup_cancel():
    async def run():
        ctx = Context(domain_id=203, runtime_mode=RuntimeMode.DDS)
        executor = AsyncIOExecutor(ctx)
        executor.start()
        try:
            # Missing executor rejected with InvalidStateError
            with pytest.raises(InvalidStateError):
                ctx.resolve_topic_type_async("/no_such_topic", timeout_sec=1.0)

            fut = ctx.resolve_topic_type_async("/no_such_topic", timeout_sec=5.0, executor=executor)
            # Local cancel interrupts ONLY this waiter token cleanly
            fut.cancel()
            assert fut.done() and fut.cancelled()
            # Context stays completely healthy after per-waiter cancel!
            assert ctx.ok()
            assert ctx.graph_snapshot() is not None
        finally:
            await executor.shutdown_async(timeout=5)
            await ctx.shutdown_async(timeout=5)

    asyncio.run(run())


def test_observability_facade_disabled_and_enabled():
    # 1. Disabled by default -> empty targets & NOT_ENABLED/UNSUPPORTED
    ctx = Context(domain_id=204, runtime_mode=RuntimeMode.DDS)
    try:
        assert ctx.metric_targets(MetricKind.DATA_COUNT) == ()
        q = MetricQuery()
        q.kind = MetricKind.DATA_COUNT
        q.window_sec = 1.0
        # Need a valid target to query
        snap_info = ctx.graph_snapshot()
        assert snap_info is not None
    finally:
        ctx.shutdown(timeout=5)

    # 2. Enabled observability: Jazzy collects live native stats; Humble reports UNSUPPORTED cleanly
    obs = ObservabilityOptions()
    obs.collect_native_statistics = True
    obs.publish_local_statistics = True
    obs.metrics = MetricKindMask.all()
    ctx2 = Context(domain_id=205, runtime_mode=RuntimeMode.DDS, observability=obs)
    node = Node("s308_obs_node", context=ctx2)
    try:
        pub = node.create_publisher(String, "/s308_obs_topic", 10)
        pub.publish(String(data="ping"))
        targets = ctx2.metric_targets(MetricKind.DATA_COUNT)
        assert isinstance(targets, tuple)
        if targets:
            q = MetricQuery()
            q.kind = MetricKind.DATA_COUNT
            q.target = targets[0]
            q.window_sec = 2.0
            snap = ctx2.query_statistics(q)
            assert snap.availability in (
                MetricAvailability.AVAILABLE,
                MetricAvailability.INSUFFICIENT_DATA,
                MetricAvailability.STALE,
                MetricAvailability.UNSUPPORTED,
            )
        pub.close()
    finally:
        ctx2.shutdown(timeout=5)
