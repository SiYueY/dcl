"""Topic publication with a private snapshot taken before releasing the GIL."""
from __future__ import annotations

from collections.abc import Callable
from typing import Any

from . import _dclpy as _native
from ._entity import Entity
from ._time import _timeout
from .event import Event, EventType
from .qos import Qos, QoSProfile, _profile


class Publisher(Entity):
    _dispatch_kind = "publisher"

    def __init__(self, node: Any, message_type: type, topic: str, qos: Qos | QoSProfile | int) -> None:
        node._check_open()
        self.message_type = message_type
        self.topic_name = topic
        binding = node.context._bindings.message(message_type)
        native = _native._Publisher(node._native, binding, topic, _profile(qos)._to_native())
        super().__init__(node, native)
        node._add_entity(self)

    def publish(self, message: Any) -> None:
        self._check_open()
        snapshot = self.context._bindings.snapshot(self.message_type, message)
        self._native.write(snapshot)

    def publish_async(self, message: Any) -> Any:
        self._check_open()
        owner = self._owner
        if owner is None:
            from .exceptions import InvalidStateError
            raise InvalidStateError("publish_async requires an attached executor")
        with owner._lock:
            owner._check_outbound_admission(self)
            snapshot = None
            try:
                snapshot = self.context._bindings.snapshot(self.message_type, message)
                return owner._submit_publish(self, snapshot)
            finally:
                snapshot = None

    def actual_qos(self) -> Qos:
        self._check_open()
        return Qos._from_native(self._native.actual_qos())

    def get_actual_qos(self) -> QoSProfile:
        self._check_open()
        return QoSProfile._from_native(self._native.actual_qos())

    def wait_for_all_acked(self, timeout_sec: float | None = None) -> bool:
        timeout_sec = _timeout(timeout_sec)
        self._check_open()
        if timeout_sec != 0:
            self.context._reject_blocking_owner_wait()
        return bool(self._native.wait_for_all_acked(timeout_sec))

    def assert_liveliness(self) -> None:
        self._check_open()
        self._native.assert_liveliness()

    def matched_subscriber_count(self) -> int:
        self._check_open()
        return int(self._native.matched_subscriber_count())

    def create_event(self, event_type: EventType, callback: Callable[[Any], Any]) -> Event:
        self._check_open()
        native_ev = self._native.create_event(event_type)
        return Event(self.node, native_ev, callback)


__all__ = ["Publisher"]
