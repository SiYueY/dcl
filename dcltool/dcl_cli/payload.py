"""Structured YAML/JSON input conversion and message serialization per DCL Tool §5."""
from __future__ import annotations

import base64
from typing import Any

import yaml

from dclpy.exceptions import InvalidArgumentError


def parse_structured_text(text: str) -> Any:
    if text is None:
        return {}
    stripped = text.strip()
    if not stripped:
        return {}
    try:
        return yaml.safe_load(stripped)
    except yaml.YAMLError as exc:
        raise InvalidArgumentError(f"Invalid YAML/JSON payload: {exc}") from exc


def _message_field_names(msg: Any) -> list[str]:
    slots = getattr(type(msg), "__slots__", None)
    if slots:
        return [s.lstrip("_") for s in slots if not s.startswith("__")]
    if hasattr(msg, "get_fields_and_field_types"):
        return list(msg.get_fields_and_field_types().keys())
    names = []
    for name in dir(type(msg)):
        if name.startswith("_"):
            continue
        attr = getattr(type(msg), name, None)
        if isinstance(attr, property):
            names.append(name)
    return names


def populate_message(msg_cls: type, data: Any) -> Any:
    """Populate a typed DCLPY message instance from parsed YAML/JSON mapping."""
    instance = msg_cls()
    if data is None:
        return instance
    if not isinstance(data, dict):
        raise InvalidArgumentError(
            f"Expected mapping for {msg_cls.__name__}, got {type(data).__name__}"
        )
    valid_fields = set(_message_field_names(instance))
    for key, val in data.items():
        if not isinstance(key, str) or key not in valid_fields:
            raise InvalidArgumentError(
                f"Unknown field '{key}' for message type {msg_cls.__name__}"
            )
        current = getattr(instance, key)
        try:
            if isinstance(val, dict):
                if isinstance(current, (int, float, bool, str, bytes, bytearray, list)):
                    raise InvalidArgumentError(
                        f"Field '{key}' does not accept a nested mapping"
                    )
                nested = populate_message(type(current), val)
                setattr(instance, key, nested)
            elif isinstance(val, list):
                if not isinstance(current, (list, bytes, bytearray)) and not hasattr(
                    current, "__iter__"
                ):
                    raise InvalidArgumentError(f"Field '{key}' does not accept a sequence")
                # Check if element type is a nested message by inspecting default element if fixed or attempting assignment
                converted = _convert_sequence(instance, key, current, val)
                setattr(instance, key, converted)
            else:
                setattr(instance, key, val)
        except (InvalidArgumentError, ValueError, TypeError, OverflowError) as exc:
            raise InvalidArgumentError(
                f"Invalid value for field '{key}' on {msg_cls.__name__}: {exc}"
            ) from exc
    return instance


def _convert_sequence(instance: Any, key: str, current: Any, values: list[Any]) -> Any:
    if not values:
        return []
    # Fixed-size arrays of nested messages have non-empty `current` with message instances.
    if len(current) > 0 and isinstance(values[0], dict):
        elem_cls = type(current[0])
        return [populate_message(elem_cls, item) for item in values]
    # Sequence of nested messages: check if provider exposes field type metadata.
    if isinstance(values[0], dict):
        # Try to resolve via message class annotations or fail explicitly.
        elem_cls = _guess_sequence_element_type(type(instance), key)
        if elem_cls is not None:
            return [populate_message(elem_cls, item) for item in values]
    return values


def _guess_sequence_element_type(msg_cls: type, key: str) -> type | None:
    ann = getattr(msg_cls, "__annotations__", {})
    tp = ann.get(key)
    args = getattr(tp, "__args__", ())
    if args and isinstance(args[0], type):
        return args[0]
    return None


def message_to_dict(msg: Any) -> Any:
    """Convert a typed DCLPY message (or nested value) into deterministic JSON-safe data."""
    if msg is None or isinstance(msg, (bool, int, float, str)):
        return msg
    if isinstance(msg, (bytes, bytearray, memoryview)):
        raw = bytes(msg)
        return {
            "encoding": "base64",
            "length": len(raw),
            "data": base64.b64encode(raw).decode("ascii"),
        }
    if isinstance(msg, (list, tuple)):
        return [message_to_dict(item) for item in msg]
    if hasattr(msg, "to_python") and callable(msg.to_python):
        return _json_safe(msg.to_python())
    names = _message_field_names(msg)
    if names:
        return {name: message_to_dict(getattr(msg, name)) for name in names}
    return _json_safe(msg)


def _json_safe(value: Any) -> Any:
    if value is None or isinstance(value, (bool, int, float, str)):
        return value
    if isinstance(value, (bytes, bytearray, memoryview)):
        raw = bytes(value)
        return {
            "encoding": "base64",
            "length": len(raw),
            "data": base64.b64encode(raw).decode("ascii"),
        }
    if isinstance(value, dict):
        return {str(k): _json_safe(v) for k, v in value.items()}
    if isinstance(value, (list, tuple)):
        return [_json_safe(v) for v in value]
    return str(value)
