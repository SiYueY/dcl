"""Observe the actual Provider ABI factory without changing SDK/native code."""
import ctypes

import pytest
from std_msgs_dclpy.msg import String

from dclpy import Context
from dclpy import _dclpy as native


class Header(ctypes.Structure):
    _fields_ = [("abi_version", ctypes.c_uint32), ("struct_size", ctypes.c_uint32),
                ("compatibility_id", ctypes.c_void_p)]


class MessageBinding(ctypes.Structure):
    _fields_ = [("header", Header)] + [(name, ctypes.c_void_p) for name in (
        "python_qualified_name", "message_type", "is_instance", "sample_ptr",
        "create_instance", "clone_sample", "destroy_sample", "measure_sample", "schema_digest")]


def test_validated_binding_cache_does_not_construct_samples_but_rejects_foreign_class():
    original_capsule = String.__dclpy_message_binding__
    capsule_name = b"dclpy.MessageBindingV1"
    pointer = ctypes.pythonapi.PyCapsule_GetPointer
    pointer.argtypes, pointer.restype = [ctypes.py_object, ctypes.c_char_p], ctypes.c_void_p
    create_capsule = ctypes.pythonapi.PyCapsule_New
    create_capsule.argtypes, create_capsule.restype = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_void_p], ctypes.py_object
    assert ctypes.sizeof(MessageBinding) == native._message_binding_struct_size()
    # Copy a valid descriptor. Its original immutable Provider data/functions
    # stay untouched; the copy and this GIL-held observer outlive registry clear.
    descriptor = MessageBinding.from_buffer_copy(
        ctypes.string_at(pointer(original_capsule, capsule_name), ctypes.sizeof(MessageBinding)))
    factory_type = ctypes.PYFUNCTYPE(ctypes.c_void_p)
    original_factory = factory_type(descriptor.create_instance)
    calls = []

    @factory_type
    def factory():
        calls.append(True)
        return original_factory()  # The original returns one new PyObject reference.

    descriptor.create_instance = ctypes.cast(factory, ctypes.c_void_p).value
    observed_capsule = create_capsule(ctypes.addressof(descriptor), capsule_name, None)
    String.__dclpy_message_binding__ = observed_capsule
    context = None
    snapshot = None
    try:
        context = Context(domain_id=190)
        context._bindings.message(String)
        assert len(calls) == 1
        value = String(data="validated")
        assert context._bindings.measure(String, value) > 0
        assert len(calls) == 1, "A cached Provider lookup must not call its sample factory"
        snapshot = context._bindings.snapshot(String, value)
        materialized = snapshot.materialize()
        snapshot = None
        assert materialized.data == "validated"
        assert len(calls) == 2  # Materialization intentionally constructs the output value.

        class Foreign:
            __dclpy_message_binding__ = observed_capsule

        with pytest.raises(ImportError, match="factory adapter"):
            context._bindings.message(Foreign)
        assert len(calls) == 3  # A different class still requires actual factory validation.
        context._bindings.clear()
        context._bindings.message(String)
        assert len(calls) == 4  # Clear ends this registry's validation ownership.
        assert context.resource_usage()["owned_payload_bytes"].current == 0
    finally:
        snapshot = None
        try:
            if context is not None:
                context.shutdown(timeout=5)
        finally:
            String.__dclpy_message_binding__ = original_capsule
