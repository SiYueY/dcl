"""Provider-based typed CDR serialization."""

from __future__ import annotations

from typing import Any, Optional

from . import _dclpy as _native
from .exceptions import InvalidArgumentError, TypeMismatchError, UnsupportedError


def serialize_message(
    message: Any,
    topic_identity: _native.TopicIdentity,
    *,
    context: Any,
) -> _native.SerializedSample:
    """Serialize a typed DCLPY message into a DMW SerializedSample using public CDR bridge."""
    if context is None:
        raise InvalidArgumentError("context must be provided")
    context._check_open()
    if not isinstance(topic_identity, _native.TopicIdentity):
        raise TypeError("topic_identity must be a TopicIdentity")
    msg_type = type(message)
    binding = context._bindings.message(msg_type)
    snap = None
    try:
        snap = context._bindings.snapshot(msg_type, message)
        return _native._ctx_serialize_message(context._native, binding, topic_identity, snap)
    finally:
        # An application can retain a traceback indefinitely. Its frames must
        # not keep private snapshots or Provider handles past failed work.
        del snap, binding


def deserialize_message(
    sample: Any,
    message_type: type,
    *,
    context: Any,
    topic_identity: Optional[_native.TopicIdentity] = None,
    recorded_schema_digest: Optional[str] = None,
) -> Any:
    """Deserialize a SerializedSample or raw CDR bytes into a typed DCLPY message.

    When deserializing raw bytes/memoryview (static replay), recorded_schema_digest
    and topic_identity are mandatory and verified strictly against the provider digest.
    """
    if context is None:
        raise InvalidArgumentError("context must be provided")
    context._check_open()
    binding = context._bindings.message(message_type)
    try:
        if isinstance(sample, _native.SerializedSample):
            return _native._ctx_deserialize_sample(context._native, binding, sample)
        if isinstance(sample, (bytes, bytearray, memoryview)):
            if topic_identity is None or not isinstance(
                topic_identity, _native.TopicIdentity
            ):
                raise InvalidArgumentError(
                    "topic_identity is required when deserializing raw CDR bytes"
                )
            if recorded_schema_digest is not None and not isinstance(recorded_schema_digest, str):
                raise InvalidArgumentError(
                    "recorded_schema_digest must be a string"
                )
            if not recorded_schema_digest:
                raise UnsupportedError(
                    "recorded_schema_digest is required when deserializing raw CDR bytes"
                )
            if binding.schema_digest is None:
                raise UnsupportedError(
                    f"Provider for {message_type!r} has no verifiable schema_digest; "
                    "static replay cannot guess by type name"
                )
            if binding.schema_digest != recorded_schema_digest:
                raise TypeMismatchError(
                    f"Recorded schema_digest ({recorded_schema_digest}) does not match "
                    f"provider schema_digest ({binding.schema_digest})"
                )
            return _native._ctx_deserialize_bytes(
                context._native, binding, topic_identity, sample, recorded_schema_digest
            )
        raise TypeError("sample must be a SerializedSample or bytes-like CDR payload")
    finally:
        del binding

__all__ = [
    "CdrEndianness",
    "DataRepresentation",
    "OwnedPayload",
    "SerializedSample",
    "TopicIdentity",
    "TypeIdentifierValue",
    "TypeIdentity",
    "TypeIdentityLevel",
    "InterfaceInfo",
    "InterfaceKind",
    "describe_interface",
    "list_interfaces",
    "resolve_interface",
    "serialize_message",
    "deserialize_message",
]

from ._dclpy import (
    CdrEndianness,
    DataRepresentation,
    OwnedPayload,
    SerializedSample,
    TopicIdentity,
    TypeIdentifierValue,
    TypeIdentity,
    TypeIdentityLevel,
)
from .interfaces import (
    InterfaceInfo,
    InterfaceKind,
    describe_interface,
    list_interfaces,
    resolve_interface,
)
