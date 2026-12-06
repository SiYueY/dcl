"""Context admission, resource accounting, and the single shielded shutdown coordinator."""
from __future__ import annotations

import asyncio
import math
import os
import struct
import threading
import time
import weakref
from collections.abc import Mapping, Sequence
from dataclasses import dataclass, fields, replace
from enum import Enum, auto
from types import MappingProxyType
from typing import Any, Literal

from . import _dclpy as _native
from ._time import _timeout
from .exceptions import (
    ContextShutdownError,
    DclpyTimeoutError,
    InvalidArgumentError,
    InvalidStateError,
    ResourceExhaustedError,
)
from .future import Future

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
    max_callback_tasks: int = 64
    max_service_tasks_per_service: int = 8
    max_execute_tasks_per_server: int = 8

    def __post_init__(self) -> None:
        maximum = (1 << (8 * struct.calcsize("P"))) - 1
        for item in fields(self):
            if item.name == "tombstone_ttl_sec":
                continue
            value = getattr(self, item.name)
            if type(value) is not int or not 0 < value <= maximum:
                raise InvalidArgumentError(f"{item.name} must be a positive size_t integer")
        ttl = self.tombstone_ttl_sec
        if isinstance(ttl, bool) or not isinstance(ttl, (int, float)):
            raise InvalidArgumentError("tombstone_ttl_sec must be finite and positive")
        try:
            ttl = float(ttl)
        except OverflowError as error:
            raise InvalidArgumentError("tombstone_ttl_sec is out of range") from error
        if not math.isfinite(ttl) or ttl <= 0:
            raise InvalidArgumentError("tombstone_ttl_sec must be finite and positive")
        object.__setattr__(self, "tombstone_ttl_sec", ttl)
        valid = (
            self.reserved_goal_cancel_tickets < self.total_io_tickets
            and self.reserved_cancel_tickets < self.reserved_goal_cancel_tickets
            and self.reserved_cancel_operations == self.reserved_cancel_tickets
            and self.reserved_cancel_operations < self.reserved_control_operations
            and self.reserved_control_operations < self.max_pending_operations
            and self.reserved_control_operations >= self.reserved_goal_cancel_tickets
            and self.max_pending_operations_per_entity <= self.max_pending_operations
            and self.max_sample_bytes <= self.max_owned_payload_bytes
            and self.max_control_sample_bytes <= self.max_sample_bytes
            and self.max_goal_storage_bytes_per_server <= self.max_goal_storage_bytes
            and self.reserved_control_payload_bytes < self.max_owned_payload_bytes
            and self.reserved_goal_cancel_tickets <= (
                self.reserved_control_payload_bytes // self.max_control_sample_bytes
            )
        )
        if not valid:
            raise InvalidArgumentError("ResourcePolicy reserves and aggregate limits disagree")


class Context:
    def __init__(
        self,
        domain_id: int | None = None,
        runtime_mode: Any = _native.RuntimeMode.ROS2,
        arguments: Sequence[str] = (),
        deployment: Any = None,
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
        self._runtime_mode = runtime_mode
        if resource_policy is not None and not isinstance(resource_policy, ResourcePolicy):
            raise InvalidArgumentError("resource_policy must be a ResourcePolicy")
        self._resource_policy = replace(resource_policy) if resource_policy is not None else ResourcePolicy()
        policy = self._resource_policy
        self._sample_budget = _native._OwnedSampleBudget(
            policy.max_sample_bytes, policy.max_owned_payload_bytes,
            policy.reserved_control_payload_bytes, policy.max_control_sample_bytes,
            policy.reserved_cancel_tickets * policy.max_control_sample_bytes,
        )
        self._operation_budget = _native._OperationBudget(
            policy.max_pending_operations, policy.max_pending_operations_per_entity,
            policy.reserved_control_operations, policy.reserved_cancel_operations,
        )
        self._native = _native._Context(options, self._sample_budget, self._operation_budget)
        self._bindings = _native._BindingRegistry(self._sample_budget)
        self._lock = threading.RLock()
        self._state = _State.OPEN
        self._owners = weakref.WeakSet()
        self._nodes = weakref.WeakSet()
        self._cancel_tasks = False
        self._shutdown_cause: ContextShutdownError | None = None
        self._shutdown_result: Future[bool] | None = None
        self._coordinator_thread: threading.Thread | None = None
        self._dispatcher = None
        self._shutdown_owners: tuple[Any, ...] = ()
        self._shutdown_start_error: BaseException | None = None
        self._resource_high_watermarks: dict[ResourceKind, int] = {k: 0 for k in _ALL_RESOURCE_KINDS}
        self._resource_rejects: dict[ResourceKind, int] = {k: 0 for k in _ALL_RESOURCE_KINDS}
        self._resource_drops: dict[ResourceKind, int] = {k: 0 for k in _ALL_RESOURCE_KINDS}
        self._resource_current: dict[ResourceKind, int] = {k: 0 for k in _ALL_RESOURCE_KINDS}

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
        currents: dict[ResourceKind, int] = {
            "io_tickets": pending_ops,
            "pending_operations": pending_ops,
            "owned_payload_bytes": 0,
            "goal_storage_bytes": 0,
            "await_bridges": 0,
            "future_callbacks": 0,
            "tombstones": 0,
            "early_responses": 0,
            "goal_records": 0,
            "callback_tasks": cb_tasks,
            "service_tasks": srv_tasks,
            "execute_tasks": exec_tasks,
        }
        out: dict[ResourceKind, ResourceCounter] = {}
        with self._lock:
            for kind in ("await_bridges", "future_callbacks"):
                currents[kind] = self._resource_current[kind]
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
        out["pending_operations"] = ResourceCounter(*self._operation_budget.snapshot())
        out["owned_payload_bytes"] = ResourceCounter(*self._sample_budget.snapshot())
        if self._dispatcher is not None:
            out["io_tickets"] = ResourceCounter(*self._dispatcher.snapshot())
        return MappingProxyType(out)

    def _reserve_future_resource(self, kind: ResourceKind) -> Any:
        # Bridge capacity is charged to the same native operation pool as I/O
        # and response waits. Callback slots remain charged through dispatch.
        with self._lock:
            if (kind == "future_callbacks" and
                    self._resource_current[kind] >= self._resource_policy.max_future_callbacks):
                self._resource_rejects[kind] += 1
                raise ResourceExhaustedError("Future callback capacity exhausted")
            try:
                lease = self._operation_budget.reserve() if kind == "await_bridges" else None
            except ResourceExhaustedError:
                self._resource_rejects[kind] += 1
                raise
            self._resource_current[kind] += 1
            self._resource_high_watermarks[kind] = max(
                self._resource_high_watermarks[kind], self._resource_current[kind])
            return lease

    def _reject_future_resource(self, kind: ResourceKind) -> None:
        with self._lock:
            self._resource_rejects[kind] += 1

    def _release_future_resource(self, kind: ResourceKind) -> None:
        with self._lock:
            self._resource_current[kind] -= 1
            dispatcher = self._dispatcher
        if dispatcher is not None:
            dispatcher.wake_routes()

    def _get_dispatcher(self) -> Any:
        with self._lock:
            self._check_open()
            if self._dispatcher is None:
                policy = self._resource_policy
                self._dispatcher = _native._NativeIoDispatcher(
                    self._native, policy.total_io_tickets,
                    policy.reserved_goal_cancel_tickets, policy.reserved_cancel_tickets,
                )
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







    def make_owned_payload(self, data: bytes | bytearray | memoryview) -> Any:
        self._check_open()
        return _native._ctx_make_owned_payload(self._native, data)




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
            dispatcher = self._dispatcher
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
