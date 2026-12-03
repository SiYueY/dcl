"""Endpoint status events, TimeJumpEvent, and GuardCondition waitables."""
from __future__ import annotations

from collections.abc import Callable
from typing import Any, Union

from . import _dclpy as _native
from ._entity import Entity

EventType = _native.EventType
QosPolicyKind = _native.QosPolicyKind
DeadlineMissedInfo = _native.DeadlineMissedInfo
LivelinessLostInfo = _native.LivelinessLostInfo
LivelinessChangedInfo = _native.LivelinessChangedInfo
IncompatibleQosInfo = _native.IncompatibleQosInfo
MessageLostInfo = _native.MessageLostInfo
EventInfo = Union[
    DeadlineMissedInfo,
    LivelinessLostInfo,
    LivelinessChangedInfo,
    IncompatibleQosInfo,
    MessageLostInfo,
]
TimeJumpKind = _native.TimeJumpKind
TimeJumpInfo = _native.TimeJumpInfo


class Event(Entity):
    """Persistent DDS status event attached to a Publisher or Subscription."""

    _dispatch_kind = "event"

    def __init__(self, node: Any, native_event: Any, callback: Callable[[Any], Any]) -> None:
        if not callable(callback):
            raise TypeError("Event callback must be callable")
        node._check_open()
        self.callback = callback
        super().__init__(node, native_event)
        node._add_entity(self)

    def _take(self, pin: Any) -> Any | None:
        return self._native.take_with_pin(pin)

    def take(self) -> Any | None:
        self._check_open()
        return self._native.take()


class TimeJumpEvent(Entity):
    """Cursor observing bounded jumps on a Node's ROS clock."""

    _dispatch_kind = "time_jump_event"

    def __init__(self, node: Any, callback: Callable[[Any], Any] | None = None) -> None:
        if callback is not None and not callable(callback):
            raise TypeError("TimeJumpEvent callback must be callable or None")
        node._check_open()
        self.callback = callback
        native = _native._TimeJumpEvent(node._native)
        super().__init__(node, native)
        if callback is not None:
            node._add_entity(self)

    def _take(self, pin: Any) -> Any | None:
        return self._native.take_with_pin(pin)

    def take(self) -> Any | None:
        self._check_open()
        return self._native.take()


class GuardCondition(Entity):
    """Application-triggered WaitSet waitable."""

    _dispatch_kind = "guard_condition"

    def __init__(self, node: Any, callback: Callable[[], Any]) -> None:
        import inspect

        if not callable(callback):
            raise TypeError("GuardCondition callback must be callable")
        node._check_open()
        if inspect.iscoroutinefunction(callback):
            async def _async_cb(_flag: Any) -> Any:
                return await callback()
            self.callback = _async_cb
        else:
            self.callback = lambda _flag: callback()
        native = _native._GuardCondition(node.context._native)
        super().__init__(node, native)
        node._add_entity(self)

    def trigger(self) -> None:
        self._check_open()
        self._native.trigger()

    def _take(self, _pin: Any) -> bool:
        return True


__all__ = [
    "DeadlineMissedInfo",
    "Event",
    "EventInfo",
    "EventType",
    "GuardCondition",
    "IncompatibleQosInfo",
    "LivelinessChangedInfo",
    "LivelinessLostInfo",
    "MessageLostInfo",
    "QosPolicyKind",
    "TimeJumpEvent",
    "TimeJumpInfo",
    "TimeJumpKind",
]
