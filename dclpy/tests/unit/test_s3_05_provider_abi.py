"""S3-05 acceptance tests: Provider ABI, old ABI rejection, measure_sample, schema_digest, ROSIDL discovery."""
from __future__ import annotations

import ctypes
import re
import sys
import pytest

import dclpy
from dclpy import _dclpy
from dclpy.exceptions import NotFoundError
from dclpy.interfaces import InterfaceKind


def _make_capsule(ptr: int, name: bytes):
    PyCapsule_New = ctypes.pythonapi.PyCapsule_New
    PyCapsule_New.restype = ctypes.py_object
    PyCapsule_New.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_void_p]
    return PyCapsule_New(ctypes.c_void_p(ptr), name, None)


class _OldMessageBindingHeader(ctypes.Structure):
    """Simulates a pre-S3-05 provider missing measure_sample & schema_digest."""
    _fields_ = [
        ("abi_version", ctypes.c_uint32),
        ("struct_size", ctypes.c_uint32),
        ("compatibility_id", ctypes.c_char_p),
        ("python_qualified_name", ctypes.c_char_p),
        ("message_type", ctypes.c_void_p),
        ("is_instance", ctypes.c_void_p),
        ("sample_ptr", ctypes.c_void_p),
        ("create_instance", ctypes.c_void_p),
        ("clone_sample", ctypes.c_void_p),
        ("destroy_sample", ctypes.c_void_p),
    ]


class _FullMessageBindingStruct(ctypes.Structure):
    """Full V1 layout used to test null measure_sample rejection."""
    _fields_ = _OldMessageBindingHeader._fields_ + [
        ("measure_sample", ctypes.c_void_p),
        ("schema_digest", ctypes.c_char_p),
    ]


def test_list_and_describe_interfaces_without_importing_providers():
    # Ensure std_msgs_dclpy is NOT imported just by calling list_interfaces / describe_interface.
    before = "std_msgs_dclpy" in sys.modules
    all_ifaces = dclpy.list_interfaces()
    assert len(all_ifaces) > 0
    names = {i.canonical_name for i in all_ifaces}
    assert "std_msgs/msg/String" in names
    assert "example_interfaces/srv/AddTwoInts" in names
    assert "example_interfaces/action/Fibonacci" in names

    msgs_only = dclpy.list_interfaces(InterfaceKind.MESSAGE)
    assert all(i.kind is InterfaceKind.MESSAGE for i in msgs_only)
    assert any(i.canonical_name == "std_msgs/msg/String" for i in msgs_only)

    info = dclpy.describe_interface("std_msgs/msg/String")
    assert info.canonical_name == "std_msgs/msg/String"
    assert info.kind is InterfaceKind.MESSAGE
    assert info.provider_id == "std_msgs_dclpy"
    assert info.schema_digest is not None
    assert re.fullmatch(r"[0-9a-f]{64}", info.schema_digest)

    if not before:
        assert "std_msgs_dclpy" not in sys.modules

    with pytest.raises(NotFoundError):
        dclpy.describe_interface("nonexistent_pkg/msg/Missing")


def test_resolve_interface_validates_abi_measure_and_schema_digest():
    String = dclpy.resolve_interface("std_msgs/msg/String")
    AddTwoInts = dclpy.resolve_interface("example_interfaces/srv/AddTwoInts")
    Fibonacci = dclpy.resolve_interface("example_interfaces/action/Fibonacci")

    reg = _dclpy._BindingRegistry()
    try:
        mb = reg.message(String)
        assert mb.wire_type_name == "std_msgs::msg::dds_::String_"
        assert mb.schema_digest == dclpy.describe_interface("std_msgs/msg/String").schema_digest
        del mb

        msg = String(data="hello_s3_05")
        snap = reg.snapshot(String, msg)
        measured = snap.measure()
        assert measured >= 4 + 4 + len("hello_s3_05") + 1
        assert snap.materialize().data == "hello_s3_05"
        del snap

        sb = reg.service(AddTwoInts)
        assert sb.schema_digest == dclpy.describe_interface("example_interfaces/srv/AddTwoInts").schema_digest
        del sb

        act_digest = reg.action_schema_digest(Fibonacci)
        assert act_digest == dclpy.describe_interface("example_interfaces/action/Fibonacci").schema_digest
    finally:
        reg.clear()


def test_old_abi_and_missing_measure_sample_rejected():
    compat = _dclpy._interface_compatibility_id().encode("utf-8")
    qname = b"fake_old_pkg.msg.Old"

    # 1. Old ABI struct_size (< sizeof(DclpyMessageBindingV1)) MUST be rejected!
    old_struct = _OldMessageBindingHeader()
    old_struct.abi_version = 1
    old_struct.struct_size = ctypes.sizeof(_OldMessageBindingHeader)
    assert old_struct.struct_size < _dclpy._message_binding_struct_size()
    old_struct.compatibility_id = compat
    old_struct.python_qualified_name = qname

    class FakeOldMsg:
        __dclpy_message_binding__ = _make_capsule(
            ctypes.addressof(old_struct), b"dclpy.MessageBindingV1"
        )

    reg = _dclpy._BindingRegistry()
    with pytest.raises(ImportError, match="Incompatible DCLPY interface binding ABI"):
        reg.message(FakeOldMsg)

    # 2. Full struct_size but null measure_sample MUST be rejected!
    null_measure = _FullMessageBindingStruct()
    null_measure.abi_version = 1
    null_measure.struct_size = _dclpy._message_binding_struct_size()
    null_measure.compatibility_id = compat
    null_measure.python_qualified_name = qname
    null_measure.message_type = 0x1
    null_measure.is_instance = 0x1
    null_measure.sample_ptr = 0x1
    null_measure.create_instance = 0x1
    null_measure.clone_sample = 0x1
    null_measure.destroy_sample = 0x1
    null_measure.measure_sample = 0  # NULL!

    class FakeNullMeasureMsg:
        __dclpy_message_binding__ = _make_capsule(
            ctypes.addressof(null_measure), b"dclpy.MessageBindingV1"
        )

    with pytest.raises(ImportError, match="Incomplete message descriptor"):
        reg.message(FakeNullMeasureMsg)

    # 3. Wrong compatibility_id MUST be rejected!
    bad_compat = _FullMessageBindingStruct()
    bad_compat.abi_version = 1
    bad_compat.struct_size = _dclpy._message_binding_struct_size()
    bad_compat.compatibility_id = b"cp399-incompatible"
    bad_compat.python_qualified_name = qname

    class FakeBadCompatMsg:
        __dclpy_message_binding__ = _make_capsule(
            ctypes.addressof(bad_compat), b"dclpy.MessageBindingV1"
        )

    with pytest.raises(ImportError, match="Incompatible DCLPY interface binding ABI"):
        reg.message(FakeBadCompatMsg)


def test_canonical_interface_resolution_and_revoked_legacy_api_boundary():
    resolved = dclpy.resolve_interface("std_msgs/msg/String")
    assert hasattr(resolved, "__dclpy_message_binding__")

    with pytest.raises(NotFoundError):
        dclpy.resolve_interface("nonexistent_pkg/msg/Unknown")

    # Revoked legacy compatibility shims must not exist on public modules or classes
    for legacy_name in (
        "QoSProfile",
        "ReliabilityPolicy",
        "DurabilityPolicy",
        "LivelinessPolicy",
        "ParameterServices",
        "Time",
        "ExecutorState",
        "resolve_rosidl_type",
    ):
        assert not hasattr(dclpy, legacy_name), f"Revoked legacy symbol still exposed: dclpy.{legacy_name}"

    import dclpy.qos as qos_mod
    for legacy_qos in (
        "QoSProfile",
        "ReliabilityPolicy",
        "DurabilityPolicy",
        "LivelinessPolicy",
        "qos_profile_parameters",
        "qos_profile_parameter_events",
        "qos_profile_action_status_default",
        "qos_profile_system_default",
    ):
        assert not hasattr(qos_mod, legacy_qos), f"Revoked legacy QoS symbol still exposed: {legacy_qos}"
    for legacy_attr in ("KEEP_LAST", "KEEP_ALL", "SYSTEM_DEFAULT", "UNKNOWN"):
        assert not hasattr(dclpy.HistoryPolicy, legacy_attr)

    assert not hasattr(dclpy.Publisher, "get_actual_qos")
    assert not hasattr(dclpy.Subscription, "get_actual_qos")
    assert not hasattr(dclpy.Node, "destroy_node")
    assert not hasattr(dclpy.interfaces, "resolve_rosidl_type")
    with pytest.raises(TypeError):
        dclpy.Parameter("legacy", 1, type_=dclpy.ParameterType.INTEGER)
    with pytest.raises(TypeError):
        dclpy.check_qos_compatibility(10, dclpy.Qos.keep_last(10))
