"""A topic reader dispatched exclusively by its attached executor."""
from __future__ import annotations

from collections.abc import Callable
from typing import Any

from . import _dclpy as _native
from ._entity import Entity
from .event import Event, EventType
from .exceptions import (ContextShutdownError, EntityClosedError, InterruptedError,
                         ResourceExhaustedError)
from .qos import Qos, QoSProfile, _profile


class Subscription(Entity):
    _dispatch_kind = "subscription"

    def __init__(
        self,
        node: Any,
        message_type: type,
        topic: str,
        callback: Callable[..., Any],
        qos: Qos | QoSProfile | int,
        *,
        with_message_info: bool = False,
    ) -> None:
        if not callable(callback):
            raise TypeError("Subscription callback must be callable")
        node._check_open()
        self.message_type = message_type
        self.topic_name = topic
        self._with_message_info = bool(with_message_info)
        if self._with_message_info:
            import inspect
            if inspect.iscoroutinefunction(callback):
                async def _async_info_cb(pair: Any) -> Any:
                    return await callback(pair[0], pair[1])
                self.callback = _async_info_cb
            else:
                self.callback = lambda pair: callback(pair[0], pair[1])
        else:
            self.callback = callback
        binding = node.context._bindings.message(message_type)
        native = _native._Subscription(node._native, binding, topic, _profile(qos)._to_native())
        super().__init__(node, native)
        node._add_entity(self)

    def _take(self, pin: Any) -> Any | None:
        try:
            received = self._native.receive(pin)
        except (ContextShutdownError, EntityClosedError, InterruptedError):
            if self._closing or not self.context.ok():
                return None
            raise
        except ResourceExhaustedError:
            owner = self._owner
            if owner is None:
                raise
            owner._suspend_payload(self)
            return None
        if received is None:
            return None
        message, info, storage = received
        return ((message, info) if self._with_message_info else message), storage

    def actual_qos(self) -> Qos:
        self._check_open()
        return Qos._from_native(self._native.actual_qos())

    def get_actual_qos(self) -> QoSProfile:
        self._check_open()
        return QoSProfile._from_native(self._native.actual_qos())

    def matched_publisher_count(self) -> int:
        self._check_open()
        return int(self._native.matched_publisher_count())

    def create_event(self, event_type: EventType, callback: Callable[[Any], Any]) -> Event:
        self._check_open()
        native_ev = self._native.create_event(event_type)
        return Event(self.node, native_ev, callback)


__all__ = ["Subscription"]
