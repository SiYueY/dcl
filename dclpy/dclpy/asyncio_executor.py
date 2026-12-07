"""Loop-owned callback tasks with a single unacknowledged native ready batch."""
from __future__ import annotations

import asyncio
import inspect
import logging
import struct
import threading
import time
from typing import Any

from . import _dclpy as _native
from .context import Context, ResourceKind, _timeout
from .exceptions import (
    ContextShutdownError,
    DclpyTimeoutError,
    EntityClosedError,
    InvalidArgumentError,
    InvalidStateError,
    ResourceExhaustedError,
)
from .executors import ExecutorState, SingleThreadedExecutor

_LOGGER = logging.getLogger(__name__)


class AsyncIOExecutor(SingleThreadedExecutor):
    def __init__(self, context: Context, loop: asyncio.AbstractEventLoop | None = None,
                 max_callback_tasks: int | None = None, max_service_tasks_per_service: int | None = None,
                 max_execute_tasks_per_server: int | None = None) -> None:
        policy = context._resource_policy
        values = (
            policy.max_callback_tasks if max_callback_tasks is None else max_callback_tasks,
            policy.max_service_tasks_per_service if max_service_tasks_per_service is None else max_service_tasks_per_service,
            policy.max_execute_tasks_per_server if max_execute_tasks_per_server is None else max_execute_tasks_per_server,
        )
        maximum = (1 << (8 * struct.calcsize("P"))) - 1
        if any(type(value) is not int or not 0 < value <= maximum for value in values):
            raise InvalidArgumentError("Task capacity must be a positive size_t integer")
        self.loop = asyncio.get_running_loop() if loop is None else loop
        if not isinstance(self.loop, asyncio.AbstractEventLoop):
            raise TypeError("loop must be an AbstractEventLoop")
        if self.loop.is_closed():
            raise InvalidStateError("Executor cannot bind a closed event loop")
        self._limits = dict(zip(("general", "service", "execute"), values, strict=True))
        self._tasks: dict[asyncio.Task, tuple[Any, Any, tuple[str, Any], Any, Any]] = {}
        self._task_counts: dict[tuple[str, Any], int] = {}
        self._cancel_requested: set[asyncio.Task] = set()
        self._pending_batch = None
        self._batch_ack = threading.Event()
        self._batch_ack.set()
        self._wait_thread: threading.Thread | None = None
        self._wait_stop = False
        self._drain_task: asyncio.Task | None = None
        self._loop_thread: int | None = None
        super().__init__(context)

    def _on_loop(self) -> bool:
        try:
            return asyncio.get_running_loop() is self.loop
        except RuntimeError:
            return False

    def _in_owner_thread(self) -> bool:
        return self._on_loop() or self._loop_thread == threading.get_ident()

    def _is_managed_current_task(self) -> bool:
        return self._on_loop() and asyncio.current_task() in self._tasks

    def _check_outbound_admission(self, entity: Any) -> Any:
        record = super()._check_outbound_admission(entity)
        if self._state is not ExecutorState.RUNNING or not self.loop.is_running() or self.loop.is_closed():
            raise InvalidStateError("Asynchronous work requires a started executor and live event loop")
        return record

    def start(self) -> None:
        if not self._on_loop():
            raise InvalidStateError("start must run on the bound event loop")
        with self._lock:
            self._check_admission()
            if self._state is not ExecutorState.CREATED:
                raise InvalidStateError("AsyncIOExecutor can start only once")
            self._state = ExecutorState.RUNNING
            self._loop_thread = threading.get_ident()
            thread = threading.Thread(target=self._wait_main, name="dclpy-asyncio-wait", daemon=True)
            self._wait_thread = thread
        thread.start()
        self._control()

    def _schedule_loop(self, callback: Any) -> None:
        try:
            self.loop.call_soon_threadsafe(callback)
        except RuntimeError as error:
            self._record_fault(InvalidStateError(f"Executor event loop closed before its shutdown barrier: {error}"))

    def _wake_control(self) -> None:
        super()._wake_control()
        self._schedule_loop(self._run_control)

    def _run_control(self) -> None:
        if self.state is ExecutorState.STOPPED or self._fault is not None:
            return
        self._loop_thread = threading.get_ident()
        try:
            self._control()
        except BaseException as error:
            self._record_fault(error)

    def _wait_main(self) -> None:
        try:
            while True:
                with self._lock:
                    if self._wait_stop:
                        return
                batch = self._wait_set.wait(self._operation_wait_timeout(None))
                with self._lock:
                    if self._wait_stop:
                        batch.release()
                        return
                    if self._pending_batch is not None:
                        raise InvalidStateError("Wait thread produced a second unacknowledged batch")
                    self._pending_batch = batch
                    self._batch_ack.clear()
                self._schedule_loop(self._consume_batch)
                # ACK covers native take and Task/job registration. It never
                # waits for application Tasks, including nested service calls.
                self._batch_ack.wait()
        except BaseException as error:
            self._record_fault(error)

    def _task_key(self, entity: Any, kind: str) -> tuple[str, Any]:
        return kind, None if kind == "general" else entity

    def _has_task_capacity(self, entity: Any, kind: str = "general") -> bool:
        return self._task_counts.get(self._task_key(entity, kind), 0) < self._limits[kind]

    @staticmethod
    def _task_resource(kind: str) -> ResourceKind:
        return {"general": "callback_tasks", "service": "service_tasks", "execute": "execute_tasks"}[kind]

    def _acquire_task_slot(self, entity: Any, kind: str) -> tuple[str, Any]:
        key = self._task_key(entity, kind)
        with self._lock:
            if self._task_counts.get(key, 0) >= self._limits[kind]:
                self.context._resource_denied(self._task_resource(kind))
                raise ResourceExhaustedError("Task capacity is exhausted")
            self._task_counts[key] = self._task_counts.get(key, 0) + 1
            self.context._resource_acquired(self._task_resource(kind))
        return key

    def _release_task_slot(self, key: tuple[str, Any]) -> None:
        with self._lock:
            remaining = self._task_counts[key] - 1
            if remaining:
                self._task_counts[key] = remaining
            else:
                del self._task_counts[key]
            self.context._resource_released(self._task_resource(key[0]))

    def _pause_registration(self, record: Any) -> None:
        self._suspend_registration(record.entity)

    def _restore_registrations(self) -> None:
        if self.state is not ExecutorState.RUNNING or not self.context.ok():
            return
        with self._lock:
            for record in tuple(self._records.values()):
                entity = record.entity
                if (record.registration is None and not entity._closing and
                        isinstance(entity._native, _native._Waitable) and
                        entity._dispatch_kind != "action_server" and
                        self._has_task_capacity(entity, "service" if entity._dispatch_kind == "service" else "general")):
                    self._restore_registration(entity)

    def _restore_registration(self, entity: Any) -> None:
        if entity._dispatch_kind == "service" and not self._has_task_capacity(entity, "service"):
            return
        super()._restore_registration(entity)

    def _control(self) -> None:
        # Entity close must drain its managed tasks even while the owner runs.
        # Executor shutdown keeps its explicit cancel_tasks policy.
        for task, (entity, _, _, _, _) in tuple(self._tasks.items()):
            if (entity._closing and task not in self._cancel_requested and
                    (self.state is not ExecutorState.STOPPING or self._cancel_tasks)):
                self._cancel_requested.add(task)
                task.cancel()
        super()._control()

    def _start_task(self, entity: Any, lease: Any, key: tuple[str, Any],
                    awaitable: Any, completed: Any = None, storage: Any = None) -> asyncio.Task:
        gate = None
        coroutine = None
        task = None
        try:
            gate = self.loop.create_future()

            async def invoke() -> Any:
                await gate
                if (self.state in (ExecutorState.STOPPING, ExecutorState.STOPPED) or
                        not self.context.ok() or entity._closing):
                    raise asyncio.CancelledError()
                return await awaitable

            coroutine = invoke()
            task = self.loop.create_task(coroutine)
            self._tasks[task] = (entity, lease, key, awaitable, storage)
            task.add_done_callback(self._task_done if completed is None else completed)
            if not gate.done():
                gate.set_result(None)
            return task
        except BaseException:
            if gate is not None and not gate.done():
                gate.cancel()
            if task is not None:
                self._tasks.pop(task, None)
                task.cancel()
            elif coroutine is not None:
                coroutine.close()
            if inspect.iscoroutine(awaitable):
                awaitable.close()
            raise
        finally:
            storage = None

    def _create_callback_task(self, entity: Any, message: Any, lease: Any,
                              kind: str = "general", storage: Any = None) -> None:
        async def invoke() -> None:
            if self.state is not ExecutorState.RUNNING or not self.context.ok() or entity._closing:
                return
            if kind == "service":
                await entity._invoke_async(message, entity.service_type.Response(), lease)
                return
            result = entity.callback(message)
            if inspect.isawaitable(result):
                await result

        try:
            self._start_task(entity, lease, self._task_key(entity, kind), invoke(), storage=storage)
        finally:
            storage = None

    def _schedule_action_feedback(self, entity: Any, awaitable: Any, storage: Any = None) -> None:
        if not self._has_task_capacity(entity):
            if inspect.iscoroutine(awaitable):
                awaitable.close()
            self.context._resource_denied("callback_tasks", drop=True)
            _LOGGER.warning("Dropping Action feedback because callback capacity is exhausted")
            return
        lease = key = None
        try:
            lease = entity._native.work_lease()
            key = self._acquire_task_slot(entity, "general")
            self._start_task(entity, lease, key, awaitable, storage=storage)
        except BaseException:
            if inspect.iscoroutine(awaitable):
                awaitable.close()
            if lease is not None:
                lease.release()
            if key is not None:
                self._release_task_slot(key)
            raise
        finally:
            storage = None

    def _prepare_action_execute(self, server: Any, handle: Any, lease: Any) -> Any:
        """Publish a gated Task before the native accept transaction can run."""
        key = None
        gate = None
        committed = False
        resolved = False

        async def invoke() -> Any:
            await asyncio.shield(gate)
            if (not committed or self.state is not ExecutorState.RUNNING or
                    not self.context.ok() or server._closing):
                raise asyncio.CancelledError()
            server._execute_with_work(handle, lease)
            result = server._execute_callback(handle)
            return await result if inspect.isawaitable(result) else result

        def complete(done: asyncio.Task) -> None:
            if not resolved or done not in self._tasks:
                return
            self._cancel_requested.discard(done)
            try:
                source = self._tasks[done][3]
                source.close()
                error = asyncio.CancelledError() if done.cancelled() else done.exception()
                result = None if error is not None else done.result()
                if committed:
                    server._finish_execute(handle, result, error, cleanup_pin=lease)
                lease.release()
                handle._cleanup_pin = None
                handle._fallback_payload = None
                handle._execution_storage = None
                self._release_task_slot(key)
                self._tasks.pop(done)
                self._control()
                self._restore_registrations()
            except BaseException as error:
                self._record_fault(error)

        def resolve(success: bool) -> None:
            nonlocal committed, resolved
            if resolved:
                raise InvalidStateError("Action execution commit was already resolved")
            committed, resolved = success, True
            gate.set_result(None)

        try:
            if not self._has_task_capacity(server, "execute"):
                self.context._resource_denied("execute_tasks")
                raise ResourceExhaustedError("Action execute task capacity is exhausted")
            key = self._acquire_task_slot(server, "execute")
            gate = self.loop.create_future()
            gate.add_done_callback(lambda _: complete(task) if task.done() else None)
            task = self._start_task(server, lease, key, invoke(), complete)
        except BaseException:
            lease.release()
            handle._cleanup_pin = None
            handle._fallback_payload = None
            handle._execution_storage = None
            if key is not None:
                self._release_task_slot(key)
            raise

        return resolve

    def _task_done(self, task: asyncio.Task) -> None:
        entry = self._tasks.get(task)
        if entry is None:
            return
        _, lease, key, source, storage = entry
        self._cancel_requested.discard(task)
        try:
            if inspect.iscoroutine(source):
                source.close()
            if not task.cancelled():
                error = task.exception()
                if error is not None:
                    _LOGGER.error("Callback task failed", exc_info=(type(error), error, error.__traceback__))
            lease.release()
            self._release_task_slot(key)
            self._tasks.pop(task)
            entry = storage = None
            self._control()
            self._restore_registrations()
        except BaseException as error:
            self._record_fault(error)

    def _consume_batch(self) -> None:
        with self._lock:
            batch = self._pending_batch
        if batch is None:
            return
        try:
            self._control()
            for ready in batch.entries:
                with self._lock:
                    record = self._registrations.get(ready.registration)
                # Pausing a channel can retire tokens in this same batch.
                if record is None:
                    continue
                if record.generation != ready.attachment_generation:
                    raise InvalidStateError("Async ready batch crossed an attachment generation")
                entity = record.entity
                if self.state is not ExecutorState.RUNNING or not self.context.ok() or entity._closing:
                    continue
                if entity._dispatch_kind == "client":
                    entity._take_response(ready.pin)
                    continue
                if entity._dispatch_kind == "action_client":
                    entity._take_ready(ready.pin, self, ready.detail_mask)
                    continue
                if entity._dispatch_kind == "action_server":
                    entity._take_ready(ready.pin, self, ready.detail_mask)
                    continue
                kind = "service" if entity._dispatch_kind == "service" else "general"
                if not self._has_task_capacity(entity, kind):
                    self._pause_registration(record)
                    continue
                lease = key = message = storage = None
                accepted = False
                try:
                    if kind == "service":
                        self._ensure_route()
                        completion = _native._Completion()
                        completion.attachment_generation = record.generation
                        completion.entity_id = entity._native.entity_id
                        try:
                            lease = _native._ServiceRequestWork(self._dispatcher, self._port,
                                                                completion, entity._native)
                        except ResourceExhaustedError:
                            self._pause_registration(record)
                            continue
                        except (EntityClosedError, ContextShutdownError, InvalidStateError):
                            if (entity._closing or not self.context.ok() or
                                    self.state is not ExecutorState.RUNNING):
                                continue
                            raise
                    else:
                        lease = entity._native.work_lease()
                    key = self._acquire_task_slot(entity, kind)
                    message = (lease.receive(entity._native, ready.pin)
                               if kind == "service" else entity._take(ready.pin))
                    if message is not None:
                        if entity._dispatch_kind == "subscription":
                            message, storage = message
                        self._create_callback_task(entity, message, lease, kind, storage)
                        accepted = True
                finally:
                    message = storage = None
                    if not accepted:
                        if key is not None:
                            self._release_task_slot(key)
                        if lease is not None:
                            lease.release()
                    lease = None
                if not self._has_task_capacity(entity, kind):
                    self._pause_registration(record)
        except BaseException as error:
            self._record_fault(error)
        finally:
            batch.release()
            with self._lock:
                self._pending_batch = None
            self._batch_ack.set()

    def _request_shutdown(self, *, cause: BaseException | None, cancel_tasks: bool) -> None:
        if self.state is ExecutorState.STOPPED:
            return
        super()._request_shutdown(cause=cause, cancel_tasks=cancel_tasks)
        self._schedule_loop(self._start_drain)

    def _start_drain(self) -> None:
        if self._drain_task is None and self._fault is None and self.state is not ExecutorState.STOPPED:
            self._loop_thread = threading.get_ident()
            # Coordinator is deliberately outside the managed TaskRegistry.
            self._drain_task = self.loop.create_task(self._drain_async())

    async def _drain_async(self) -> None:
        try:
            while True:
                with self._lock:
                    futures = tuple(self._futures)
                for entity in tuple(self._records):
                    self._cancel_entity_operations(entity, self._cause)
                for future in futures:
                    future._try_set_exception(self._cause)
                self._control()
                if self._cancel_tasks:
                    for task in tuple(self._tasks):
                        if task not in self._cancel_requested:
                            self._cancel_requested.add(task)
                            task.cancel()
                with self._lock:
                    ready = (not self._tasks and not self._operations and self._pending_batch is None and
                             not self._notifications and self._notification_producers == 0)
                    if ready:
                        self._wait_stop = True
                        self._wait_set.wake()
                if ready:
                    break
                await asyncio.sleep(0.01)
            if self._wait_thread is not None:
                await asyncio.to_thread(self._wait_thread.join)
            # A terminal Future can still register a notification while the
            # wait thread is joining. Drain and recheck under admission lock.
            while self.state is not ExecutorState.STOPPED:
                self._drain_shutdown()
                if self.state is not ExecutorState.STOPPED:
                    await asyncio.sleep(0.01)
        except BaseException as error:
            self._record_fault(error)

    async def _shutdown_join(self) -> bool:
        return await self._shutdown_barrier

    async def shutdown_async(self, *, cancel_tasks: bool = True,
                             timeout: float | None = None) -> bool:
        if self._is_managed_current_task():
            raise InvalidStateError("Managed Task cannot await its own executor shutdown barrier")
        timeout = _timeout(timeout)
        deadline = None if timeout is None else time.monotonic() + timeout
        self.request_shutdown(cancel_tasks=cancel_tasks)
        waiter = asyncio.create_task(self._shutdown_barrier._wait_async())
        try:
            if deadline is None:
                return await asyncio.shield(waiter)
            return await asyncio.wait_for(asyncio.shield(waiter), max(0.0, deadline - time.monotonic()))
        except (TimeoutError, asyncio.TimeoutError) as error:
            raise DclpyTimeoutError("Async executor shutdown has not completed") from error
        finally:
            if not waiter.done():
                waiter.cancel()

    def shutdown(self, *, cancel_tasks: bool = True, timeout: float | None = None) -> bool:
        if self._in_owner_thread():
            raise InvalidStateError("Blocking shutdown cannot run on the bound event-loop thread")
        timeout = _timeout(timeout)
        self.request_shutdown(cancel_tasks=cancel_tasks)
        try:
            return self._shutdown_barrier._blocking_result(timeout)
        except TimeoutError as error:
            raise DclpyTimeoutError("Async executor shutdown has not completed") from error

    def spin(self) -> None:
        raise InvalidStateError("AsyncIOExecutor uses start on its bound loop")

    def spin_once(self, timeout_sec: float | None = None) -> None:
        raise InvalidStateError("AsyncIOExecutor uses start on its bound loop")
