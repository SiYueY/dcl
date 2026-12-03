"""Context admission, resource accounting, and the single shielded shutdown coordinator."""
from __future__ import annotations

import asyncio
from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from enum import Enum, auto
import math
import os
import threading
import time
from typing import Any, Literal
import weakref

from . import _dclpy as _native
from .future import Future
from .exceptions import ContextShutdownError, DclpyTimeoutError, InvalidArgumentError, InvalidStateError


_FAULTED_CONTEXTS: set[Any] = set()


class _State(Enum):
    OPEN = auto()
    CLOSING = auto()
    CLOSED = auto()


@dataclass(frozen=True)
class ResourceCounter:
    current: int = 0
    high_watermark: int = 0
    rejects: int = 0
    drops: int = 0


ResourceKind = Literal[
    "io_tickets",
    "pending_operations",
    "owned_payload_bytes",
    "goal_storage_bytes",
    "await_bridges",
    "future_callbacks",
    "tombstones",
    "early_responses",
    "goal_records",
    "lookup_jobs",
    "callback_tasks",
    "service_tasks",
    "execute_tasks",
]

_ALL_RESOURCE_KINDS: tuple[ResourceKind, ...] = (
    "io_tickets",
    "pending_operations",
    "owned_payload_bytes",
    "goal_storage_bytes",
    "await_bridges",
    "future_callbacks",
    "tombstones",
    "early_responses",
    "goal_records",
    "lookup_jobs",
    "callback_tasks",
    "service_tasks",
    "execute_tasks",
)

ResourceUsage = Mapping[ResourceKind, ResourceCounter]


@dataclass(frozen=True)
class ResourcePolicy:
    total_io_tickets: int = 256
    reserved_goal_cancel_tickets: int = 32
    max_pending_operations: int = 4096
    max_pending_operations_per_entity: int = 1024
    max_owned_payload_bytes: int = 134217728
    max_sample_bytes: int = 16777216
    reserved_control_operations: int = 32
    reserved_cancel_operations: int = 8
    reserved_cancel_tickets: int = 8
    max_goal_storage_bytes: int = 134217728
    max_goal_storage_bytes_per_server: int = 33554432
    max_await_bridges_per_future: int = 64
    reserved_control_payload_bytes: int = 33554432
    max_control_sample_bytes: int = 1048576
    max_future_callbacks: int = 64
    max_tombstones: int = 4096
    tombstone_ttl_sec: float = 60.0
    max_early_responses: int = 4096
    max_goal_records: int = 4096
    max_lookup_jobs: int = 16
    max_callback_tasks: int = 64
    max_service_tasks_per_service: int = 8
    max_execute_tasks_per_server: int = 8


def _timeout(value: float | None) -> float | None:
    if value is None:
        return None
    value = float(value)
    if not math.isfinite(value) or value < 0:
        raise InvalidArgumentError("Timeout must be finite and nonnegative")
    return value


class Context:
    def __init__(
        self,
        domain_id: int | None = None,
        runtime_mode: Any = _native.RuntimeMode.ROS2,
        arguments: Sequence[str] = (),
        deployment: Any = None,
        extension_resources: Any = None,
        observability: Any = None,
        resource_policy: ResourcePolicy | None = None,
        native_limits: Any = None,
        *,
        participant_name: str = "dclpy",
        args: Sequence[str] | None = None,
    ) -> None:
        options = _native._ContextOptions()
        if domain_id is None:
            try:
                domain_id = int(os.environ.get("ROS_DOMAIN_ID", "0"))
            except ValueError as error:
                raise InvalidArgumentError("ROS_DOMAIN_ID must be an integer") from error
        if type(domain_id) is not int or not 0 <= domain_id <= 232:
            raise InvalidArgumentError("DDS domain_id must be between 0 and 232")
        if arguments and args:
            raise InvalidArgumentError("Cannot pass both 'arguments' and 'args' to Context")
        resolved_args = list(arguments) if arguments else list(args or ())
        options.domain_id = domain_id
        options.participant_name = participant_name
        options.runtime_mode = runtime_mode
        options.arguments = _native._parse_arguments(resolved_args)
        if deployment is not None:
            options.deployment = deployment
        if native_limits is not None:
            options.native_limits = native_limits
        if observability is not None:
            options.observability = observability
        if extension_resources is not None:
            options.extension_resources = extension_resources
        self._runtime_mode = runtime_mode
        self._resource_policy = resource_policy if resource_policy is not None else ResourcePolicy()
        self._native = _native._Context(options)
        self._bindings = _native._BindingRegistry()
        self._lock = threading.RLock()
        self._state = _State.OPEN
        self._owners = weakref.WeakSet()
        self._nodes = weakref.WeakSet()
        self._cancel_tasks = False
        self._shutdown_cause: ContextShutdownError | None = None
        self._shutdown_result: Future[bool] | None = None
        self._coordinator_thread: threading.Thread | None = None
        self._dispatcher = None
        self._lookup_lane = None
        self._shutdown_owners: tuple[Any, ...] = ()
        self._shutdown_start_error: BaseException | None = None
        self._resource_high_watermarks: dict[ResourceKind, int] = {k: 0 for k in _ALL_RESOURCE_KINDS}
        self._resource_rejects: dict[ResourceKind, int] = {k: 0 for k in _ALL_RESOURCE_KINDS}
        self._resource_drops: dict[ResourceKind, int] = {k: 0 for k in _ALL_RESOURCE_KINDS}

    def create_node(
        self,
        name: str,
        namespace: str = "/",
        arguments: Sequence[str] = (),
        allow_undeclared_parameters: bool = False,
        enable_parameter_services: bool = True,
        enable_parameter_events: bool = True,
        *,
        parameter_overrides: Sequence[Any] = (),
    ) -> Any:
        from .node import Node

        return Node(
            name,
            context=self,
            namespace=namespace,
            arguments=arguments,
            allow_undeclared_parameters=allow_undeclared_parameters,
            enable_parameter_services=enable_parameter_services,
            enable_parameter_events=enable_parameter_events,
            parameter_overrides=parameter_overrides,
        )

    def resource_usage(self) -> ResourceUsage:
        with self._lock:
            owners = tuple(self._owners)
            lookup_lane = self._lookup_lane
        pending_ops = 0
        cb_tasks = 0
        srv_tasks = 0
        exec_tasks = 0
        for owner in owners:
            pending_ops += len(getattr(owner, "_operations", ()))
            task_counts = getattr(owner, "_task_counts", None)
            if isinstance(task_counts, dict):
                for key, cnt in task_counts.items():
                    kind = key[0] if isinstance(key, tuple) and key else ""
                    if kind == "service":
                        srv_tasks += int(cnt)
                    elif kind == "execute":
                        exec_tasks += int(cnt)
                    else:
                        cb_tasks += int(cnt)
        lookup_jobs = 0
        if lookup_lane is not None:
            try:
                lookup_jobs = int(lookup_lane._queue.qsize())
            except Exception:
                lookup_jobs = 0
        diag = self.extension_diagnostics()
        currents: dict[ResourceKind, int] = {
            "io_tickets": pending_ops,
            "pending_operations": pending_ops,
            "owned_payload_bytes": int(getattr(diag, "generic_payload_bytes_current", 0)),
            "goal_storage_bytes": 0,
            "await_bridges": 0,
            "future_callbacks": 0,
            "tombstones": 0,
            "early_responses": 0,
            "goal_records": 0,
            "lookup_jobs": lookup_jobs,
            "callback_tasks": cb_tasks,
            "service_tasks": srv_tasks,
            "execute_tasks": exec_tasks,
        }
        out: dict[ResourceKind, ResourceCounter] = {}
        with self._lock:
            for k in _ALL_RESOURCE_KINDS:
                cur = currents[k]
                if cur > self._resource_high_watermarks[k]:
                    self._resource_high_watermarks[k] = cur
                out[k] = ResourceCounter(
                    current=cur,
                    high_watermark=self._resource_high_watermarks[k],
                    rejects=self._resource_rejects[k],
                    drops=self._resource_drops[k],
                )
        return out

    def _get_dispatcher(self) -> Any:
        with self._lock:
            self._check_open()
            if self._dispatcher is None:
                self._dispatcher = _native._NativeIoDispatcher(self._native)
            return self._dispatcher

    def create_clock(self, clock_type: Any) -> Any:
        from .clock import Clock, ClockType

        if not isinstance(clock_type, ClockType):
            raise TypeError("clock_type must be a ClockType")
        return Clock(self, clock_type)

    def create_graph_event(self) -> Any:
        from .graph import GraphEvent

        return GraphEvent(self)

    def get_graph_revision(self) -> int:
        self._check_open()
        return self._native.graph_revision()

    def get_graph_snapshot(self) -> Any:
        self._check_open()
        return self._native.graph_snapshot()

    def graph_snapshot(self) -> Any:
        return self.get_graph_snapshot()

    def build_info(self) -> Any:
        return _native.build_info()

    def effective_deployment(self) -> Any:
        self._check_open()
        return _native._ctx_effective_deployment(self._native)

    def shutdown_info(self) -> Any:
        return _native._ctx_shutdown_info(self._native)

    def _get_lookup_lane(self) -> Any:
        with self._lock:
            self._check_open()
            if self._lookup_lane is None:
                from .extensions import _TypeLookupLane

                self._lookup_lane = _TypeLookupLane(
                    self, max_jobs=self._resource_policy.max_lookup_jobs
                )
            return self._lookup_lane

    def resolve_runtime_type(self, identity: Any, timeout_sec: float | None = None) -> Any:
        self._check_open()
        return _native._ctx_resolve_runtime_type(self._native, identity, _timeout(timeout_sec))

    def resolve_topic_type(self, topic_name: str, timeout_sec: float | None = None) -> Any:
        self._check_open()
        return _native._ctx_resolve_topic_type(self._native, topic_name, _timeout(timeout_sec))

    def resolve_runtime_type_async(
        self, identity: Any, timeout_sec: float | None = 5.0, *, executor: Any = None
    ) -> Future[Any]:
        self._check_open()
        if executor is None or getattr(executor, "context", None) is not self:
            raise InvalidStateError("resolve_runtime_type_async requires an executor of this Context")
        lane = self._get_lookup_lane()
        return lane.submit(
            lambda tok, rem: _native._ctx_resolve_runtime_type_token(self._native, identity, rem, tok),
            executor,
            _timeout(timeout_sec),
        )

    def resolve_topic_type_async(
        self, topic_name: str, timeout_sec: float | None = 5.0, *, executor: Any = None
    ) -> Future[Any]:
        self._check_open()
        if executor is None or getattr(executor, "context", None) is not self:
            raise InvalidStateError("resolve_topic_type_async requires an executor of this Context")
        lane = self._get_lookup_lane()
        return lane.submit(
            lambda tok, rem: _native._ctx_resolve_topic_type_token(self._native, topic_name, rem, tok),
            executor,
            _timeout(timeout_sec),
        )

    def import_type_archive(self, archive: Any) -> Any:
        self._check_open()
        return _native._ctx_import_type_archive(self._native, archive)

    def make_owned_payload(self, data: bytes | bytearray | memoryview) -> Any:
        self._check_open()
        return _native._ctx_make_owned_payload(self._native, data)

    def metric_targets(self, metric_kind: Any) -> tuple[Any, ...]:
        self._check_open()
        return tuple(_native._ctx_metric_targets(self._native, metric_kind))

    def query_statistics(self, query: Any) -> Any:
        return _native._ctx_query_statistics(self._native, query)

    def extension_diagnostics(self) -> Any:
        return _native._ctx_extension_diagnostics(self._native)

    def ok(self) -> bool:
        with self._lock:
            return self._state is _State.OPEN

    def is_shutdown(self) -> bool:
        return not self.ok()

    def _check_open(self) -> None:
        with self._lock:
            if self._state is not _State.OPEN:
                raise ContextShutdownError("Context no longer accepts user work")

    def _register_node(self, node: Any) -> None:
        with self._lock:
            self._check_open()
            self._nodes.add(node)

    def _register_owner(self, owner: Any) -> None:
        with self._lock:
            self._check_open()
            self._owners.add(owner)

    def _owners_snapshot(self) -> tuple[Any, ...]:
        with self._lock:
            return tuple(self._owners)

    def _reject_managed_wait(self) -> None:
        for owner in self._owners_snapshot():
            if owner._is_managed_current_task():
                raise InvalidStateError(
                    "Managed callbacks must request shutdown without awaiting their own barrier"
                )

    def _reject_blocking_owner_wait(self) -> None:
        for owner in self._owners_snapshot():
            if owner._in_owner_thread():
                raise InvalidStateError(
                    "Blocking shutdown cannot run on this Context's executor or event-loop thread"
                )

    def request_shutdown(self, *, cancel_tasks: bool = True) -> None:
        with self._lock:
            if self._state is _State.CLOSED:
                return
            self._cancel_tasks = self._cancel_tasks or bool(cancel_tasks)
            first = self._state is _State.OPEN
            if first:
                self._state = _State.CLOSING
                self._shutdown_cause = ContextShutdownError("Context shutdown was requested")
                self._native.stop_admission()
                self._shutdown_result = Future()
            if first:
                self._shutdown_owners = tuple(self._owners)
            owners, nodes = self._shutdown_owners, tuple(self._nodes)
            cause, cancellation = self._shutdown_cause, self._cancel_tasks
        errors = []
        for owner in owners:
            try:
                owner._request_shutdown(cause=cause, cancel_tasks=cancellation)
            except BaseException as error:
                errors.append(error)
        for node in nodes:
            try:
                node._request_close(cause)
            except BaseException as error:
                errors.append(error)
        try:
            self._native.close_children()
        except BaseException as error:
            errors.append(error)
        if errors:
            with self._lock:
                if self._shutdown_start_error is None:
                    self._shutdown_start_error = errors[0]
                _FAULTED_CONTEXTS.add(self)
        if first:
            thread = threading.Thread(
                target=self._run_coordinator, name="dclpy-context-shutdown", daemon=True
            )
            with self._lock:
                self._coordinator_thread = thread
            thread.start()

    def _run_coordinator(self) -> None:
        try:
            asyncio.run(self._coordinate_shutdown())
        except BaseException as error:
            with self._lock:
                _FAULTED_CONTEXTS.add(self)
            self._shutdown_result._try_set_exception(error)
        else:
            with self._lock:
                self._state = _State.CLOSED
            self._shutdown_result._try_set_result(True)
            with self._lock:
                self._shutdown_owners = ()

    async def _coordinate_shutdown(self) -> None:
        with self._lock:
            if self._shutdown_start_error is not None:
                raise self._shutdown_start_error
            owners = self._shutdown_owners
        for owner in owners:
            await owner._shutdown_join()
        with self._lock:
            lookup_lane = self._lookup_lane
            dispatcher = self._dispatcher
        if lookup_lane is not None:
            await asyncio.to_thread(lookup_lane.shutdown)
        if dispatcher is not None:
            await asyncio.to_thread(dispatcher.shutdown)
        await asyncio.to_thread(self._native.finish_shutdown)
        for node in tuple(self._nodes):
            node._retire_bindings()
        self._bindings.clear()

    def shutdown(self, timeout: float | None = None, *, cancel_tasks: bool = True) -> bool:
        timeout = _timeout(timeout)
        deadline = None if timeout is None else time.monotonic() + timeout
        self._reject_blocking_owner_wait()
        self.request_shutdown(cancel_tasks=cancel_tasks)
        with self._lock:
            result = self._shutdown_result
        if result is None:
            return True
        try:
            remaining = None if deadline is None else max(0.0, deadline - time.monotonic())
            return result._blocking_result(remaining)
        except TimeoutError as error:
            raise DclpyTimeoutError("Context shutdown has not completed") from error

    async def shutdown_async(
        self, *, cancel_tasks: bool = True, timeout: float | None = None
    ) -> bool:
        timeout = _timeout(timeout)
        deadline = None if timeout is None else time.monotonic() + timeout
        self._reject_managed_wait()
        self.request_shutdown(cancel_tasks=cancel_tasks)
        with self._lock:
            result = self._shutdown_result
        if result is None:
            return True
        waiter = asyncio.create_task(result._wait_async())
        try:
            if timeout is None:
                return await asyncio.shield(waiter)
            remaining = max(0.0, deadline - time.monotonic())
            return await asyncio.wait_for(asyncio.shield(waiter), remaining)
        except (TimeoutError, asyncio.TimeoutError) as error:
            raise DclpyTimeoutError("Context shutdown has not completed") from error
        finally:
            if not waiter.done():
                waiter.cancel()

    def __enter__(self) -> Context:
        self._check_open()
        return self

    def __exit__(self, *_exception: Any) -> None:
        self.shutdown()
