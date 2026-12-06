"""Public interface provider discovery and ROSIDL auto-resolution for DCLPY."""
from __future__ import annotations

from dataclasses import dataclass
from enum import Enum
import importlib
import importlib.metadata
import json
from pathlib import Path
import sys
from typing import Optional

from ._dclpy import _BindingRegistry
from .exceptions import InvalidArgumentError, NotFoundError, TypeMismatchError


class InterfaceKind(str, Enum):
    MESSAGE = "message"
    SERVICE = "service"
    ACTION = "action"


@dataclass(frozen=True)
class InterfaceInfo:
    canonical_name: str
    kind: InterfaceKind
    provider_id: str
    schema_digest: Optional[str] = None
    availability: str = "available"
    wire_type_name: Optional[str] = None
    schema_name: Optional[str] = None
    schema_encoding: Optional[str] = None
    schema_text: Optional[str] = None


def _iter_manifest_files() -> list[tuple[str, Path]]:
    """Locate provider manifests without importing provider Python modules."""
    found: list[tuple[str, Path]] = []
    seen_paths: set[Path] = set()

    # 1. Distribution entry-points group 'dclpy.interfaces' (metadata-only lookup).
    try:
        eps = importlib.metadata.entry_points()
        group_eps = eps.select(group="dclpy.interfaces") if hasattr(eps, "select") else eps.get("dclpy.interfaces", [])
        for ep in group_eps:
            dist = getattr(ep, "dist", None)
            if dist is not None:
                pkg_root = ep.value.split(":")[0].split(".")[0]
                candidate = dist.locate_file(f"{pkg_root}/manifest.json")
                p = Path(str(candidate))
                if p.is_file():
                    rp = p.resolve()
                    if rp not in seen_paths:
                        seen_paths.add(rp)
                        found.append((ep.name, rp))
    except Exception:
        pass

    # 2. Installed *_dclpy packages on sys.path (read manifest.json only, no import).
    for entry in sys.path:
        if not entry:
            continue
        base = Path(entry)
        if not base.is_dir():
            continue
        try:
            for pkg_dir in sorted(base.glob("*_dclpy")):
                manifest = pkg_dir / "manifest.json"
                if manifest.is_file():
                    rp = manifest.resolve()
                    if rp not in seen_paths:
                        seen_paths.add(rp)
                        found.append((pkg_dir.name, rp))
        except OSError:
            continue
    return found


def _load_manifest_index() -> dict[str, list[tuple[dict, dict]]]:
    """Return mapping canonical_name -> list of (manifest_doc, interface_entry)."""
    index: dict[str, list[tuple[dict, dict]]] = {}
    for _, manifest_path in _iter_manifest_files():
        try:
            doc = json.loads(manifest_path.read_text(encoding="utf-8"))
        except Exception:
            continue
        if doc.get("format_major") != 1:
            continue
        for item in doc.get("interfaces", ()):
            cname = item.get("canonical_name")
            if isinstance(cname, str) and cname:
                index.setdefault(cname, []).append((doc, item))
    return index


def _parse_kind(kind_str: str) -> InterfaceKind:
    try:
        return InterfaceKind(kind_str)
    except ValueError as exc:
        raise InvalidArgumentError(f"Unknown interface kind: {kind_str!r}") from exc


def list_interfaces(kind: Optional[InterfaceKind | str] = None) -> tuple[InterfaceInfo, ...]:
    """List installed DCLPY interface providers from manifests without importing providers."""
    filter_kind: Optional[InterfaceKind] = None
    if kind is not None:
        filter_kind = kind if isinstance(kind, InterfaceKind) else _parse_kind(str(kind))

    index = _load_manifest_index()
    out: list[InterfaceInfo] = []
    for cname in sorted(index.keys()):
        entries = index[cname]
        doc, item = entries[0]
        item_kind = _parse_kind(item["kind"])
        if filter_kind is not None and item_kind != filter_kind:
            continue
        availability = "conflict" if len(entries) > 1 else "available"
        out.append(InterfaceInfo(
            canonical_name=cname,
            kind=item_kind,
            provider_id=str(doc.get("provider_id", "")),
            schema_digest=item.get("schema_digest"),
            availability=availability,
            wire_type_name=item.get("wire_type_name"),
        ))
    return tuple(out)


def describe_interface(canonical_name: str) -> InterfaceInfo:
    """Describe one interface by canonical name (e.g. 'std_msgs/msg/String')."""
    if not isinstance(canonical_name, str) or not canonical_name:
        raise InvalidArgumentError("canonical_name must be a non-empty string")
    index = _load_manifest_index()
    entries = index.get(canonical_name)
    if not entries:
        raise NotFoundError(f"Interface provider not installed: {canonical_name}")
    if len(entries) > 1:
        providers = [str(d.get("provider_id", "?")) for d, _ in entries]
        raise TypeMismatchError(
            f"Duplicate interface providers for {canonical_name}: {', '.join(providers)}"
        )
    doc, item = entries[0]
    cls = resolve_interface(canonical_name)
    bundle = tuple(item.get(key) for key in ("schema_name", "schema_encoding", "schema_text"))
    embedded = getattr(cls, "__dclpy_schema_bundle__", None)
    if any(value is not None for value in bundle):
        if (not all(isinstance(value, str) and value for value in bundle)
                or embedded is None or tuple(embedded) != bundle):
            raise TypeMismatchError("Provider manifest schema bundle disagrees with compiled Provider")
    elif embedded is not None:
        raise TypeMismatchError("Provider manifest omits the compiled schema bundle")
    return InterfaceInfo(
        canonical_name=canonical_name, kind=_parse_kind(item["kind"]),
        provider_id=str(doc.get("provider_id", "")), schema_digest=item.get("schema_digest"),
        availability="available", wire_type_name=item.get("wire_type_name"),
        schema_name=bundle[0], schema_encoding=bundle[1], schema_text=bundle[2],
    )


def resolve_interface(canonical_name: str) -> type:
    """Resolve and validate the unique provider Python class for canonical_name."""
    if not isinstance(canonical_name, str) or not canonical_name:
        raise InvalidArgumentError("canonical_name must be a non-empty string")
    index = _load_manifest_index()
    entries = index.get(canonical_name)
    if not entries:
        raise NotFoundError(f"Interface provider not installed: {canonical_name}")
    if len(entries) > 1:
        providers = [str(d.get("provider_id", "?")) for d, _ in entries]
        raise TypeMismatchError(
            f"Duplicate interface providers for {canonical_name}: {', '.join(providers)}"
        )
    _, item = entries[0]
    mod_name = item["module"]
    cls_name = item["class_name"]
    expected_digest = item.get("schema_digest")
    kind = _parse_kind(item["kind"])

    module = importlib.import_module(mod_name)
    cls = getattr(module, cls_name)

    registry = _BindingRegistry()
    try:
        if kind is InterfaceKind.MESSAGE:
            handle = registry.message(cls)
            actual_digest = handle.schema_digest
            if item.get("wire_type_name") != handle.wire_type_name:
                raise TypeMismatchError("Provider manifest wire type disagrees with compiled descriptor")
            del handle
        elif kind is InterfaceKind.SERVICE:
            handle = registry.service(cls)
            actual_digest = handle.schema_digest
            del handle
        else:
            actual_digest = registry.action_schema_digest(cls)
    finally:
        registry.clear()

    if expected_digest is not None and actual_digest != expected_digest:
        raise TypeMismatchError(
            f"Provider manifest schema_digest ({expected_digest}) disagrees with "
            f"compiled descriptor digest ({actual_digest}) for {canonical_name}"
        )
    return cls


def resolve_rosidl_type(py_type: type) -> type:
    """Auto-resolve a ROS 2 rosidl_generator_py type to its DCLPY provider type if needed."""
    if any(hasattr(py_type, attr) for attr in (
        "__dclpy_message_binding__",
        "__dclpy_service_binding__",
        "__dclpy_action_binding__",
    )):
        return py_type
    mod = getattr(py_type, "__module__", "")
    name = getattr(py_type, "__name__", "")
    parts = mod.split(".")
    if len(parts) >= 2 and parts[1] in ("msg", "srv", "action"):
        return resolve_interface(f"{parts[0]}/{parts[1]}/{name}")
    raise TypeMismatchError(f"Type {py_type!r} is neither a DCLPY provider nor a known ROSIDL type")


__all__ = [
    "InterfaceKind",
    "InterfaceInfo",
    "list_interfaces",
    "describe_interface",
    "resolve_interface",
    "resolve_rosidl_type",
]
