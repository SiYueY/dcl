"""Thread-safe terminal arbitration with independent asyncio await bridges."""
from __future__ import annotations

import asyncio
import logging
import threading
import time
import weakref
from collections.abc import Callable, Generator
from enum import Enum, auto
from typing import Any, Generic, Literal, TypeVar, cast

from ._time import _timeout
from .exceptions import (
    DclpyTimeoutError,
    ExecutorStoppedError,
    InvalidStateError,
    ResourceExhaustedError,
)

_T = TypeVar("_T")
_LOGGER = logging.getLogger(__name__)


class _State(Enum):
    PENDING = auto()
    FINISHED = auto()
    CANCELED = auto()


class _DoneCallback:
    def __init__(self, callback: Callable[..., Any], retire: Callable[[], None]) -> None:
        self.callback = callback
        self.retire = retire

    def __call__(self, future: Future[Any]) -> None:
        try:
            self.callback(future)
        finally:
            self.retire()


class _AwaitBridge:
    def __init__(self, future: Future[Any], loop: asyncio.AbstractEventLoop,
                 retire: Callable[[], None]) -> None:
        self.future = future
        self.loop = loop
        self.retire = retire
        self.bridge = loop.create_future()

    def __call__(self, _future: Future[Any]) -> None:
        try:
            self.loop.call_soon_threadsafe(self._deliver)
        except RuntimeError:
            self.retire()

    def _deliver(self) -> None:
        try:
            if self.bridge.done():
                return
            if self.future.cancelled():
                self.bridge.cancel()
            else:
                error = self.future.exception()
                if error is not None:
                    self.bridge.set_exception(error)
                else:
                    self.bridge.set_result(self.future.result())
        finally:
            self.retire()

    def __del__(self) -> None:
        # Once terminal, only the scheduled Handle owns this bridge. Loop
        # close/cancel clears that Handle even if its awaiting Task survives.
        self.retire()


class Future(Generic[_T]):
    def __init__(self, *, executor: Any = None) -> None:
        self._condition = threading.Condition()
        self._state = _State.PENDING
        self._result: _T | None = None
        self._exception: BaseException | None = None
        self._cancel_hook: Callable[[], Any] | None = None
        self._callbacks: list[_DoneCallback] = []
        self._internal_callback: Callable[[Future[_T]], Any] | None = None
        self._bridges: list[_AwaitBridge] = []
        self._callback_count = 0
        self._await_count = 0
        self._executor = weakref.ref(executor) if executor is not None else None
        context = executor.context if executor is not None else None
        self._context = weakref.ref(context) if context is not None else None
        policy = context._resource_policy if context is not None else None
        self._callback_limit = policy.max_future_callbacks if policy is not None else 64
        self._await_limit = policy.max_await_bridges_per_future if policy is not None else 64
        if executor is not None:
            executor._register_future(self)

    def _set_cancel_hook(self, hook: Callable[[], Any]) -> None:
        with self._condition:
            if self._state is not _State.PENDING:
                raise InvalidStateError("Cannot attach native cancellation to a terminal Future")
            self._cancel_hook = hook

    def done(self) -> bool:
        with self._condition:
            return self._state is not _State.PENDING

    def cancelled(self) -> bool:
        with self._condition:
            return self._state is _State.CANCELED

    def cancel(self) -> bool:
        return self._finish(_State.CANCELED)

    def _try_set_result(self, value: _T) -> bool:
        return self._finish(_State.FINISHED, result=value)

    def _try_set_exception(self, error: BaseException) -> bool:
        if not isinstance(error, BaseException):
            raise TypeError("Future exception must be a BaseException")
        # Producer frames may retain native request snapshots and bindings.
        # The Future owns the failure value, not the producer's stack lifetime.
        return self._finish(_State.FINISHED, exception=error.with_traceback(None))

    def set_result(self, value: _T) -> None:
        if not self._try_set_result(value):
            raise InvalidStateError("Future already reached a terminal state")

    def set_exception(self, error: BaseException) -> None:
        if not self._try_set_exception(error):
            raise InvalidStateError("Future already reached a terminal state")

    def _finish(self, state: _State, *, result: _T | None = None,
                exception: BaseException | None = None) -> bool:
        with self._condition:
            if self._state is not _State.PENDING:
                return False
        owner = self._executor() if self._executor is not None else None
        if owner is not None:
            owner._begin_future_notification()
        try:
            with self._condition:
                if self._state is not _State.PENDING:
                    return False
                if state is _State.CANCELED and self._cancel_hook is not None:
                    # Only the private native queue cancellation hook runs
                    # here; application callbacks always run after unlocking.
                    self._cancel_hook()
                self._cancel_hook = None
                self._state = state
                self._result = result
                self._exception = exception
                callbacks, self._callbacks = self._callbacks, []
                internal, self._internal_callback = self._internal_callback, None
                bridges, self._bridges = self._bridges, []
                self._condition.notify_all()
            # This producer reservation spans the terminal commit and every
            # owner enqueue. STOPPED cannot overtake the publication gap.
            if internal is not None:
                self._schedule(internal)
            for callback in callbacks:
                self._schedule(callback)
            for bridge in bridges:
                self._invoke(bridge)
            return True
        finally:
            if owner is not None:
                owner._retire_future(self)
                owner._end_future_notification()

    def _reserve_slot(self, kind: Literal["await_bridges", "future_callbacks"]) -> Callable[[], None]:
        attribute, limit = (("_await_count", self._await_limit) if kind == "await_bridges"
                            else ("_callback_count", self._callback_limit))
        context = self._context() if self._context is not None else None
        with self._condition:
            if getattr(self, attribute) >= limit:
                if context is not None:
                    context._reject_future_resource(kind)
                raise ResourceExhaustedError(f"Future {kind} capacity exhausted")
            lease = context._reserve_future_resource(kind) if context is not None else None
            setattr(self, attribute, getattr(self, attribute) + 1)
        retired = False

        def retire() -> None:
            nonlocal retired, lease
            with self._condition:
                if retired:
                    return
                retired = True
                setattr(self, attribute, getattr(self, attribute) - 1)
                lease = None
            if context is not None:
                context._release_future_resource(kind)

        return retire

    def _add_internal_done_callback(self, callback: Callable[[Future[_T]], Any]) -> None:
        # One operation-retirement notification belongs to the operation's
        # existing admission, independently of application callback slots.
        with self._condition:
            if self._state is not _State.PENDING or self._internal_callback is not None:
                raise InvalidStateError("Operation retirement requires one pending Future")
            self._internal_callback = callback

    def _wait_terminal(self, timeout_sec: float | None) -> None:
        timeout = _timeout(timeout_sec)
        deadline = None if timeout is None else time.monotonic() + timeout
        with self._condition:
            pending = self._state is _State.PENDING
        if pending and timeout != 0:
            owner = self._executor() if self._executor is not None else None
            if owner is not None:
                owner.context._reject_blocking_owner_wait()
        with self._condition:
            remaining = None if deadline is None else max(0.0, deadline - time.monotonic())
            if not self._condition.wait_for(lambda: self._state is not _State.PENDING, remaining):
                raise DclpyTimeoutError("Future is still pending")

    def result(self, timeout_sec: float | None = None) -> _T:
        self._wait_terminal(timeout_sec)
        with self._condition:
            if self._state is _State.CANCELED:
                raise asyncio.CancelledError()
            if self._exception is not None:
                raise self._exception
            return cast(_T, self._result)

    def exception(self, timeout_sec: float | None = None) -> BaseException | None:
        self._wait_terminal(timeout_sec)
        with self._condition:
            if self._state is _State.CANCELED:
                raise asyncio.CancelledError()
            return self._exception

    def _blocking_result(self, timeout: float | None) -> _T:
        timeout = _timeout(timeout)
        deadline = None if timeout is None else time.monotonic() + timeout
        with self._condition:
            remaining = None if deadline is None else max(0.0, deadline - time.monotonic())
            if not self._condition.wait_for(lambda: self._state is not _State.PENDING, remaining):
                raise TimeoutError("Future is still pending")
        return self.result()

    def add_done_callback(self, callback: Callable[[Future[_T]], Any]) -> None:
        if not callable(callback):
            raise TypeError("Done callback must be callable")
        entry = _DoneCallback(callback, self._reserve_slot("future_callbacks"))
        owner = self._executor() if self._executor is not None else None
        try:
            self._add_callback(entry, owner)
        except BaseException:
            entry.retire()
            raise

    def _add_callback(self, entry: _DoneCallback, owner: Any) -> None:
        if owner is not None:
            owner._begin_future_notification()
        try:
            with self._condition:
                if self._state is _State.PENDING:
                    self._callbacks.append(entry)
                    return
            self._schedule(entry)
        finally:
            if owner is not None:
                owner._end_future_notification()

    def remove_done_callback(self, callback: Callable[[Future[_T]], Any]) -> int:
        with self._condition:
            removed = [entry for entry in self._callbacks if entry.callback is callback]
            self._callbacks = [entry for entry in self._callbacks if entry.callback is not callback]
        for entry in removed:
            entry.retire()
        return len(removed)

    def _schedule(self, callback: Callable[[Future[_T]], Any]) -> None:
        if self._executor is not None:
            executor = self._executor()
            if executor is None:
                if isinstance(callback, _DoneCallback):
                    callback.retire()
                _LOGGER.error("Future callback owner was destroyed before notification")
                return
            try:
                executor._schedule_done_callback(callback, self)
            except ExecutorStoppedError:
                if isinstance(callback, _DoneCallback):
                    callback.retire()
                _LOGGER.error("Future callback owner has already stopped")
            return
        self._invoke(callback)

    def _invoke(self, callback: Callable[[Future[_T]], Any]) -> None:
        try:
            callback(self)
        except BaseException:
            _LOGGER.exception("Future done callback failed")

    async def _wait_async(self) -> _T:
        loop = asyncio.get_running_loop()
        retire = self._reserve_slot("await_bridges")
        try:
            entry = _AwaitBridge(self, loop, retire)
            with self._condition:
                pending = self._state is _State.PENDING
                if pending:
                    self._bridges.append(entry)
            if not pending:
                entry(self)
            reference = weakref.ref(entry)
            bridge = entry.bridge
            del entry
        except BaseException:
            retire()
            raise
        try:
            return await bridge
        finally:
            entry = reference()
            if entry is not None:
                self._remove_bridge(entry)
            retire()

    def _remove_bridge(self, bridge: _AwaitBridge) -> None:
        with self._condition:
            self._bridges = [entry for entry in self._bridges if entry is not bridge]

    def __await__(self) -> Generator[Any, None, _T]:
        return self._wait_async().__await__()
