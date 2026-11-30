"""Immutable QoS policy values, copied at each native entity creation."""
from __future__ import annotations

from dataclasses import dataclass, field

from . import _dclpy as _native
from .exceptions import InvalidArgumentError

HistoryPolicy = _native.HistoryPolicy
ReliabilityPolicy = _native.ReliabilityPolicy
DurabilityPolicy = _native.DurabilityPolicy
LivelinessPolicy = _native.LivelinessPolicy
QosDuration = _native.QosDuration
_default_qos = _native._Qos.ros2_default()


@dataclass(frozen=True)
class QoSProfile:
    depth: int = _default_qos.depth
    history: HistoryPolicy = _default_qos.history
    reliability: ReliabilityPolicy = _default_qos.reliability
    durability: DurabilityPolicy = _default_qos.durability
    liveliness: LivelinessPolicy = _default_qos.liveliness
    deadline: QosDuration = field(default_factory=QosDuration.system_default)
    lifespan: QosDuration = field(default_factory=QosDuration.system_default)
    liveliness_lease_duration: QosDuration = field(default_factory=QosDuration.system_default)
    max_blocking_time: QosDuration = field(default_factory=QosDuration.system_default)

    def __post_init__(self) -> None:
        if type(self.depth) is not int or self.depth < 0:
            raise InvalidArgumentError("QoS depth must be a nonnegative integer")
        if self.history == HistoryPolicy.KEEP_LAST and self.depth == 0:
            raise InvalidArgumentError("KEEP_LAST requires a positive depth")
        for value, kind in ((self.history, HistoryPolicy), (self.reliability, ReliabilityPolicy),
                            (self.durability, DurabilityPolicy), (self.liveliness, LivelinessPolicy),
                            (self.deadline, QosDuration), (self.lifespan, QosDuration),
                            (self.liveliness_lease_duration, QosDuration),
                            (self.max_blocking_time, QosDuration)):
            if not isinstance(value, kind):
                raise TypeError(f"Invalid QoS policy: expected {kind.__name__}")

    def _to_native(self) -> _native._Qos:
        qos = _native._Qos()
        qos.set_history(self.history, self.depth if self.history == HistoryPolicy.KEEP_LAST else 0)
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
        return cls(depth=qos.depth, history=qos.history, reliability=qos.reliability,
                   durability=qos.durability, liveliness=qos.liveliness, deadline=qos.deadline,
                   lifespan=qos.lifespan, liveliness_lease_duration=qos.liveliness_lease_duration,
                   max_blocking_time=qos.max_blocking_time)


def _profile(value: QoSProfile | int) -> QoSProfile:
    if type(value) is int:
        return QoSProfile(depth=value)
    if not isinstance(value, QoSProfile):
        raise TypeError("QoS must be a QoSProfile or integer depth")
    return value


qos_profile_default = QoSProfile._from_native(_native._Qos.ros2_default())
qos_profile_services_default = QoSProfile._from_native(_native._Qos.services_default())
qos_profile_sensor_data = QoSProfile._from_native(_native._Qos.sensor_data())
qos_profile_parameters = QoSProfile._from_native(_native._Qos.parameters())
qos_profile_parameter_events = QoSProfile._from_native(_native._Qos.parameter_events())
qos_profile_action_status_default = QoSProfile._from_native(_native._Qos.action_status())
qos_profile_system_default = QoSProfile._from_native(_native._Qos())
