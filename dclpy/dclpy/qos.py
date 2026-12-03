"""Middleware-neutral QoS policies, presets, and compatibility checking."""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any

from . import _dclpy as _native
from .exceptions import InvalidArgumentError

HistoryKind = _native.HistoryPolicy
ReliabilityKind = _native.ReliabilityPolicy
DurabilityKind = _native.DurabilityPolicy
LivelinessKind = _native.LivelinessPolicy
QosDurationKind = _native.QosDurationKind
QosDuration = _native.QosDuration
QosCompatibility = _native.QosCompatibility
QosCompatibilityResult = _native.QosCompatibilityResult

# Legacy aliases kept for backward compatibility
ReliabilityPolicy = ReliabilityKind
DurabilityPolicy = DurabilityKind
LivelinessPolicy = LivelinessKind


@dataclass(frozen=True)
class HistoryPolicy:
    kind: HistoryKind
    depth: int

    # Legacy enum-style attribute aliases so code referencing HistoryPolicy.KEEP_LAST works
    SYSTEM_DEFAULT = HistoryKind.SYSTEM_DEFAULT
    KEEP_LAST = HistoryKind.KEEP_LAST
    KEEP_ALL = HistoryKind.KEEP_ALL
    UNKNOWN = HistoryKind.UNKNOWN


class Qos:
    """Canonical mutable/copyable QoS value matching the frozen DCLPY contract."""

    def __init__(self, _native_qos: _native._Qos | None = None) -> None:
        self._native = _native_qos if _native_qos is not None else _native._Qos()

    @staticmethod
    def keep_last(depth: int) -> Qos:
        if type(depth) is not int or depth <= 0:
            raise InvalidArgumentError("KEEP_LAST requires a positive integer depth")
        return Qos(_native._Qos.keep_last(depth))

    @staticmethod
    def system_default() -> Qos:
        return Qos(_native._Qos.system_default())

    @staticmethod
    def ros2_default() -> Qos:
        return Qos(_native._Qos.ros2_default())

    @staticmethod
    def ros2_services_default() -> Qos:
        return Qos(_native._Qos.services_default())

    @staticmethod
    def ros2_sensor_data() -> Qos:
        return Qos(_native._Qos.sensor_data())

    @staticmethod
    def ros2_parameters() -> Qos:
        return Qos(_native._Qos.parameters())

    @staticmethod
    def ros2_parameter_events() -> Qos:
        return Qos(_native._Qos.parameter_events())

    @staticmethod
    def ros2_action_status_default() -> Qos:
        return Qos(_native._Qos.action_status())

    def history(self) -> HistoryPolicy:
        return HistoryPolicy(self._native.history, self._native.depth)

    def reliability(self) -> ReliabilityKind:
        return self._native.reliability

    def durability(self) -> DurabilityKind:
        return self._native.durability

    def liveliness(self) -> LivelinessKind:
        return self._native.liveliness

    def deadline(self) -> QosDuration:
        return self._native.deadline

    def lifespan(self) -> QosDuration:
        return self._native.lifespan

    def liveliness_lease_duration(self) -> QosDuration:
        return self._native.liveliness_lease_duration

    def max_blocking_time(self) -> QosDuration:
        return self._native.max_blocking_time

    def set_history(self, value: HistoryPolicy) -> None:
        if not isinstance(value, HistoryPolicy):
            raise TypeError("Expected HistoryPolicy")
        if type(value.depth) is not int or value.depth < 0:
            raise InvalidArgumentError("QoS depth must be a nonnegative integer")
        self._native.set_history(value.kind, value.depth)

    def set_reliability(self, value: ReliabilityKind) -> None:
        if not isinstance(value, ReliabilityKind):
            raise TypeError("Expected ReliabilityKind")
        self._native.set_reliability(value)

    def set_durability(self, value: DurabilityKind) -> None:
        if not isinstance(value, DurabilityKind):
            raise TypeError("Expected DurabilityKind")
        self._native.set_durability(value)

    def set_liveliness(self, value: LivelinessKind) -> None:
        if not isinstance(value, LivelinessKind):
            raise TypeError("Expected LivelinessKind")
        self._native.set_liveliness(value)

    def set_deadline(self, value: QosDuration) -> None:
        if not isinstance(value, QosDuration):
            raise TypeError("Expected QosDuration")
        self._native.set_deadline(value)

    def set_lifespan(self, value: QosDuration) -> None:
        if not isinstance(value, QosDuration):
            raise TypeError("Expected QosDuration")
        self._native.set_lifespan(value)

    def set_liveliness_lease_duration(self, value: QosDuration) -> None:
        if not isinstance(value, QosDuration):
            raise TypeError("Expected QosDuration")
        self._native.set_liveliness_lease_duration(value)

    def set_max_blocking_time(self, value: QosDuration) -> None:
        if not isinstance(value, QosDuration):
            raise TypeError("Expected QosDuration")
        self._native.set_max_blocking_time(value)

    def _to_native(self) -> _native._Qos:
        return self._native

    @classmethod
    def _from_native(cls, native_qos: _native._Qos) -> Qos:
        return cls(native_qos)


_default_qos = _native._Qos.ros2_default()


@dataclass(frozen=True)
class QoSProfile:
    """Backward-compatible immutable QoS profile convertible to/from canonical Qos."""

    depth: int = _default_qos.depth
    history: HistoryKind = _default_qos.history
    reliability: ReliabilityKind = _default_qos.reliability
    durability: DurabilityKind = _default_qos.durability
    liveliness: LivelinessKind = _default_qos.liveliness
    deadline: QosDuration = field(default_factory=QosDuration.system_default)
    lifespan: QosDuration = field(default_factory=QosDuration.system_default)
    liveliness_lease_duration: QosDuration = field(default_factory=QosDuration.system_default)
    max_blocking_time: QosDuration = field(default_factory=QosDuration.system_default)

    def __post_init__(self) -> None:
        if type(self.depth) is not int or self.depth < 0:
            raise InvalidArgumentError("QoS depth must be a nonnegative integer")
        if self.history == HistoryKind.KEEP_LAST and self.depth == 0:
            raise InvalidArgumentError("KEEP_LAST requires a positive depth")
        for value, kind in (
            (self.history, HistoryKind),
            (self.reliability, ReliabilityKind),
            (self.durability, DurabilityKind),
            (self.liveliness, LivelinessKind),
            (self.deadline, QosDuration),
            (self.lifespan, QosDuration),
            (self.liveliness_lease_duration, QosDuration),
            (self.max_blocking_time, QosDuration),
        ):
            if not isinstance(value, kind):
                raise TypeError(f"Invalid QoS policy: expected {kind.__name__}")

    def _to_native(self) -> _native._Qos:
        qos = _native._Qos()
        qos.set_history(self.history, self.depth if self.history == HistoryKind.KEEP_LAST else 0)
        qos.set_reliability(self.reliability)
        qos.set_durability(self.durability)
        qos.set_liveliness(self.liveliness)
        qos.set_deadline(self.deadline)
        qos.set_lifespan(self.lifespan)
        qos.set_liveliness_lease_duration(self.liveliness_lease_duration)
        qos.set_max_blocking_time(self.max_blocking_time)
        return qos

    @classmethod
    def _from_native(cls, qos: _native._Qos) -> QoSProfile:
        return cls(
            depth=qos.depth,
            history=qos.history,
            reliability=qos.reliability,
            durability=qos.durability,
            liveliness=qos.liveliness,
            deadline=qos.deadline,
            lifespan=qos.lifespan,
            liveliness_lease_duration=qos.liveliness_lease_duration,
            max_blocking_time=qos.max_blocking_time,
        )


def _profile(value: Qos | QoSProfile | int) -> Qos:
    if isinstance(value, Qos):
        return value
    if isinstance(value, QoSProfile):
        return Qos(value._to_native())
    if type(value) is int:
        return Qos.keep_last(value)
    raise TypeError("QoS must be a Qos, QoSProfile, or integer depth")


def check_qos_compatibility(offered: Qos | QoSProfile, requested: Qos | QoSProfile) -> QosCompatibilityResult:
    off_native = _profile(offered)._to_native()
    req_native = _profile(requested)._to_native()
    return _native._check_qos_compatibility(off_native, req_native)


qos_profile_default = Qos.ros2_default()
qos_profile_services_default = Qos.ros2_services_default()
qos_profile_sensor_data = Qos.ros2_sensor_data()
qos_profile_parameters = Qos.ros2_parameters()
qos_profile_parameter_events = Qos.ros2_parameter_events()
qos_profile_action_status_default = Qos.ros2_action_status_default()
qos_profile_system_default = Qos.system_default()

__all__ = [
    "DurabilityKind",
    "HistoryKind",
    "HistoryPolicy",
    "LivelinessKind",
    "Qos",
    "QosCompatibility",
    "QosCompatibilityResult",
    "QosDuration",
    "QosDurationKind",
    "ReliabilityKind",
    "check_qos_compatibility",
    "qos_profile_default",
    "qos_profile_sensor_data",
    "qos_profile_services_default",
]
