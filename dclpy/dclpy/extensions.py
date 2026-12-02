"""Public Python extension facade: GenericPublisher/Subscription, TypeArchive,
DynamicValue, Observability, per-waiter async type lookup, and public CDR bridge.
"""
from __future__ import annotations

import queue
import threading
import time
from typing import Any, Callable, Optional

from . import _dclpy as _native
from ._entity import Entity
from .exceptions import (
    ContextShutdownError,
    DclpyTimeoutError,
    InvalidArgumentError,
    InvalidStateError,
    ResourceExhaustedError,
    TypeMismatchError,
    UnsupportedError,
)
from .future import Future
from .qos import QoSProfile, _profile


class _TypeLookupLane:
    """Bounded per-Context lookup worker isolated from protocol response I/O."""

    def __init__(self, context: Any, max_jobs: int = 64) -> None:
        self._context = context
        self._queue: queue.Queue[Any] = queue.Queue(maxsize=max_jobs)
        self._stopped = False
        self._lock = threading.Lock()
        self._thread = threading.Thread(
            target=self._run, name="dclpy-type-lookup", daemon=True
        )
        self._thread.start()

    def submit(
        self,
        fn: Callable[[Any], Any],
        executor: Any,
        timeout_sec: float | None,
    ) -> Future[Any]:
        with self._lock:
            if self._stopped or not self._context.ok():
                raise ContextShutdownError("Context is shut down")
            token = _native._ctx_prepare_type_resolution(self._context._native)
            cancelled_flag = [False]

            def on_cancel() -> None:
                cancelled_flag[0] = True
                try:
                    _native._ctx_interrupt_type_resolution(self._context._native, token)
                except Exception:
                    pass

            fut: Future[Any] = Future(executor=executor)
            fut._set_cancel_hook(on_cancel)
            deadline = None if timeout_sec is None else time.monotonic() + float(timeout_sec)
            try:
                self._queue.put_nowait((fn, token, fut, deadline, cancelled_flag))
            except queue.Full as exc:
                raise ResourceExhaustedError("Type lookup queue is full") from exc
            return fut

    def shutdown(self) -> None:
        with self._lock:
            if self._stopped:
                return
            self._stopped = True
        try:
            _native._ctx_interrupt_type_resolutions(self._context._native)
        except Exception:
            pass
        try:
            self._queue.put_nowait(None)
        except queue.Full:
            pass
        if self._thread.is_alive() and threading.current_thread() is not self._thread:
            self._thread.join(timeout=2.0)

    def _run(self) -> None:
        while True:
            item = self._queue.get()
            if item is None:
                return
            fn, token, fut, deadline, cancelled_flag = item
            if cancelled_flag[0] or fut.done():
                continue
            if deadline is not None:
                remaining = deadline - time.monotonic()
                if remaining <= 0.0:
                    fut._try_set_exception(DclpyTimeoutError("Type resolution timed out while queued"))
                    continue
            else:
                remaining = None
            try:
                result = fn(token, remaining)
                fut._try_set_result(result)
            except BaseException as exc:
                fut._try_set_exception(exc)


class GenericPublisher(Entity):
    """Schema-driven raw CDR publisher over DMW GenericPublisher."""

    _dispatch_kind = "generic_publisher"

    def __init__(self, node: Any, topic_name: str, runtime_type: Any, qos_profile: Any) -> None:
        if not isinstance(topic_name, str) or not topic_name:
            raise InvalidArgumentError("topic_name must be a non-empty string")
        if not isinstance(runtime_type, _native.RuntimeType):
            raise TypeError("runtime_type must be a RuntimeType")
        node._check_open()
        self.topic_name = topic_name
        self.runtime_type = runtime_type
        native = _native._GenericPublisher(
            node._native, topic_name, runtime_type, _profile(qos_profile)._to_native()
        )
        super().__init__(node, native)
        node._add_entity(self)

    def publish(self, sample: _native.SerializedSample) -> None:
        self._check_open()
        if not isinstance(sample, _native.SerializedSample):
            raise TypeError("sample must be a SerializedSample")
        self._native.publish(sample)

    def publish_async(self, sample: _native.SerializedSample) -> Future[None]:
        self._check_open()
        if not isinstance(sample, _native.SerializedSample):
            raise TypeError("sample must be a SerializedSample")
        owner = self.node._owner
        if owner is None:
            raise InvalidStateError("publish_async requires an attached executor")
        fut: Future[None] = Future(executor=owner)
        try:
            self._native.publish(sample)
            fut._try_set_result(None)
        except BaseException as exc:
            fut._try_set_exception(exc)
        return fut

    def _retire_bindings(self) -> None:
        return None

    def actual_qos(self) -> QoSProfile:
        self._check_open()
        return QoSProfile._from_native(self._native.actual_qos())

    def matched_subscriber_count(self) -> int:
        self._check_open()
        return self._native.matched_subscriber_count()


class GenericSubscription(Entity):
    """Schema-driven raw CDR subscription delivering SerializedSample without implicit decode."""

    _dispatch_kind = "generic_subscription"

    def __init__(
        self,
        node: Any,
        topic_name: str,
        runtime_type: Any,
        callback: Callable[[_native.SerializedSample], Any],
        qos_profile: Any,
    ) -> None:
        if not isinstance(topic_name, str) or not topic_name:
            raise InvalidArgumentError("topic_name must be a non-empty string")
        if not isinstance(runtime_type, _native.RuntimeType):
            raise TypeError("runtime_type must be a RuntimeType")
        if not callable(callback):
            raise TypeError("GenericSubscription callback must be callable")
        node._check_open()
        self.topic_name = topic_name
        self.runtime_type = runtime_type
        self.callback = callback
        native = _native._GenericSubscription(
            node._native, topic_name, runtime_type, _profile(qos_profile)._to_native()
        )
        super().__init__(node, native)
        node._add_entity(self)

    def _take(self, pin: Any) -> Optional[_native.SerializedSample]:
        return self._native.take_with_pin(pin)

    def _retire_bindings(self) -> None:
        return None

    def actual_qos(self) -> QoSProfile:
        self._check_open()
        return QoSProfile._from_native(self._native.actual_qos())

    def matched_publisher_count(self) -> int:
        self._check_open()
        return self._native.matched_publisher_count()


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
    snap = context._bindings.snapshot(msg_type, message)
    return _native._ctx_serialize_message(context._native, binding, topic_identity, snap)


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
    if isinstance(sample, _native.SerializedSample):
        return _native._ctx_deserialize_sample(context._native, binding, sample)
    if isinstance(sample, (bytes, bytearray, memoryview)):
        if topic_identity is None or not isinstance(topic_identity, _native.TopicIdentity):
            raise InvalidArgumentError(
                "topic_identity is required when deserializing raw CDR bytes"
            )
        if not recorded_schema_digest or not isinstance(recorded_schema_digest, str):
            raise InvalidArgumentError(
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


__all__ = [
    "GenericPublisher",
    "GenericSubscription",
    "serialize_message",
    "deserialize_message",
]
