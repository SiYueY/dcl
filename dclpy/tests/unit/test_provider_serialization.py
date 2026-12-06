"""Provider-only API, transactional CDR validation and immutable view lifetime."""

import gc
import importlib

import pytest
from std_msgs_dclpy.msg import String

import dclpy


def test_retired_surfaces_are_absent():
    for name in (
        "RuntimeType",
        "TypeArchive",
        "DynamicValue",
        "GenericPublisher",
        "GenericSubscription",
        "ExtensionResourcePolicy",
        "ExtensionDiagnostics",
        "StatisticsSnapshot",
        "MetricKind",
    ):
        assert not hasattr(dclpy, name)
    for module in ("generic", "observability", "extensions"):
        with pytest.raises(ModuleNotFoundError):
            importlib.import_module("dclpy." + module)
    with pytest.raises(dclpy.NotFoundError):
        dclpy.resolve_interface("absent/msg/Type")


def test_provider_bundle_cdr_digest_and_raw_buffer_errors():
    info = dclpy.describe_interface("std_msgs/msg/String")
    assert info.schema_name == info.canonical_name and info.schema_encoding == "ros2idl"
    assert "IDL: std_msgs/msg/String\n" in info.schema_text
    with dclpy.Context(domain_id=184, runtime_mode=dclpy.RuntimeMode.DDS) as context:
        topic = dclpy.TopicIdentity("/provider", info.wire_type_name)
        sample = dclpy.serialize_message(
            String(data="typed CDR"), topic, context=context
        )
        assert isinstance(sample.payload, memoryview) and sample.payload.readonly
        assert (
            dclpy.deserialize_message(sample, String, context=context).data
            == "typed CDR"
        )
        assert (
            dclpy.deserialize_message(
                sample.payload,
                String,
                context=context,
                topic_identity=topic,
                recorded_schema_digest=info.schema_digest,
            ).data
            == "typed CDR"
        )
        with pytest.raises(dclpy.TypeMismatchError):
            dclpy.deserialize_message(
                sample.payload,
                String,
                context=context,
                topic_identity=topic,
                recorded_schema_digest="0" * 64,
            )
        with pytest.raises(dclpy.InvalidArgumentError):
            dclpy.deserialize_message(bytes(sample.payload), String, context=context)
        with pytest.raises(dclpy.InvalidArgumentError):
            context.make_owned_payload(memoryview(b"\x00\x01\x00\x00abcd")[::-1])
        payload = context.make_owned_payload(b"\x00\x01\x00\x00abcd")
        view = payload.data
        sample_view = sample.payload
        del payload, sample
        gc.collect()
        assert bytes(view) == b"\x00\x01\x00\x00abcd"
        with pytest.raises(TypeError):
            view[0] = 2
    gc.collect()
    assert bytes(view) == b"\x00\x01\x00\x00abcd"
    assert b"typed CDR" in bytes(sample_view)


def test_memoryview_aliases_hold_one_budget_charge_until_final_release():
    limits = dclpy.NativeResourceLimits()
    limits.max_serialized_bytes = 8
    limits.max_live_serialized_payload_bytes = 8
    with dclpy.Context(
        domain_id=185, runtime_mode=dclpy.RuntimeMode.DDS, native_limits=limits
    ) as context:
        payload = context.make_owned_payload(b"\x00\x01\x00\x00abcd")
        first, second = payload.data, payload.data
        del payload, first
        gc.collect()
        with pytest.raises(dclpy.ResourceExhaustedError):
            context.make_owned_payload(b"\x00\x01\x00\x00abcd")
        del second
        gc.collect()
        payload = context.make_owned_payload(b"\x00\x01\x00\x00abcd")
        assert bytes(payload.data) == b"\x00\x01\x00\x00abcd"


def test_provider_codec_rejects_truncation_and_trailing_bytes_and_accepts_big_endian():
    info = dclpy.describe_interface("std_msgs/msg/String")
    with dclpy.Context(domain_id=210, runtime_mode=dclpy.RuntimeMode.DDS) as context:
        topic = dclpy.TopicIdentity("/strict_cdr", info.wire_type_name)
        sample = dclpy.serialize_message(String(data="typed CDR"), topic, context=context)
        raw = bytes(sample.payload)

        def decode(data, digest=info.schema_digest):
            return dclpy.deserialize_message(
                data, String, context=context, topic_identity=topic,
                recorded_schema_digest=digest,
            )

        for size in range(len(raw)):
            with pytest.raises(dclpy.ProtocolFaultError):
                decode(raw[:size])
        for suffix in (b"\x00", b"\x01\x02\x03\x04"):
            with pytest.raises(dclpy.ProtocolFaultError):
                decode(raw + suffix)
        with pytest.raises(dclpy.UnsupportedError):
            decode(b"\xff\xff\x00\x00" + raw[4:])
        with pytest.raises(dclpy.UnsupportedError):
            decode(raw, None)
        text = "big endian UTF-8: \u4f60\u597d".encode() + b"\x00"
        big_endian = b"\x00\x00\x00\x00" + len(text).to_bytes(4, "big") + text
        assert decode(big_endian).data == text[:-1].decode()
        assert decode(raw).data == "typed CDR"


def test_retained_cdr_error_tracebacks_do_not_hold_private_snapshots_or_bindings():
    context = dclpy.Context(domain_id=216, runtime_mode=dclpy.RuntimeMode.DDS)
    info = dclpy.describe_interface("std_msgs/msg/String")
    topic = dclpy.TopicIdentity("/retained_error", info.wire_type_name)
    errors = []
    try:
        try:
            dclpy.serialize_message(
                String(data="retained traceback"),
                dclpy.TopicIdentity("/retained_error", "wrong_wire_name"), context=context,
            )
        except dclpy.TypeMismatchError as error:
            errors.append(error)
        assert context.resource_usage()["owned_payload_bytes"].current == 0
        try:
            dclpy.deserialize_message(
                b"\x00\x01\x00\x00", String, context=context, topic_identity=topic,
                recorded_schema_digest=info.schema_digest,
            )
        except dclpy.ProtocolFaultError as error:
            errors.append(error)
        assert len(errors) == 2
    finally:
        context.shutdown(timeout=5)
    assert context.shutdown_info().first_error is None
    assert errors[0].__traceback__ is not None and errors[1].__traceback__ is not None
