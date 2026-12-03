"""Logical ROS/DDS node identity, Logger, and Parameter MutationCoordinator."""
from __future__ import annotations

from collections.abc import Callable, Sequence
import contextlib
import logging
import threading
import time
from typing import Any

from . import _dclpy as _native
from .clock import Clock, ClockType
from .context import Context
from .exceptions import BusyError, EntityClosedError, InvalidArgumentError, InvalidStateError
from .parameter import (
    Parameter,
    ParameterCallbackHandle,
    ParameterChangeSet,
    ParameterDescriptor,
    ParameterEventPublisher,
    ParameterServices,
    ParameterType,
    SetParameterResult,
)


class Logger:
    """Per-Node structured logger matching the frozen DCLPY Logger contract."""

    def __init__(self, name: str) -> None:
        self._name = name
        self._logger = logging.getLogger(f"dclpy.{name}")

    @property
    def name(self) -> str:
        return self._name

    def debug(self, message: str) -> None:
        self._logger.debug("%s", message)

    def info(self, message: str) -> None:
        self._logger.info("%s", message)

    def warning(self, message: str) -> None:
        self._logger.warning("%s", message)

    def error(self, message: str) -> None:
        self._logger.error("%s", message)

    def fatal(self, message: str) -> None:
        self._logger.critical("%s", message)

    def set_level(self, level: int) -> None:
        self._logger.setLevel(int(level))


class Node:
    def __init__(
        self,
        node_name: str,
        *,
        context: Context,
        namespace: str = "/",
        arguments: Sequence[str] | None = None,
        cli_args: Sequence[str] | None = None,
        use_global_arguments: bool = True,
        allow_undeclared_parameters: bool = False,
        enable_parameter_services: bool = True,
        enable_parameter_events: bool = True,
        parameter_overrides: Sequence[Parameter] = (),
    ) -> None:
        context._check_open()
        resolved_args = list(arguments) if arguments is not None else list(cli_args or ())
        options = _native._NodeOptions()
        options.node_name = node_name
        options.namespace = namespace
        options.arguments = _native._parse_arguments(resolved_args)
        options.use_global_arguments = use_global_arguments
        options.allow_undeclared_parameters = allow_undeclared_parameters
        if parameter_overrides:
            options.parameter_overrides = [p._native for p in parameter_overrides]
        self.context = context
        self._native = _native._Node(context._native, options)
        self._lock = threading.RLock()
        self._entities: set[Any] = set()
        self._owner = None
        self._attachment_generation = 0
        self._closing = False
        self._default_clock: Clock | None = None
        self._logger = Logger(self._native.fully_qualified_name)

        # Per-Node Parameter MutationCoordinator & callbacks
        self._mut_lock = threading.Lock()
        self._mut_active = False
        self._mut_owner_thread: int | None = None
        self._next_cb_id = 1
        self._on_set_cbs: list[tuple[int, Callable[[Sequence[Parameter]], SetParameterResult]]] = []
        self._post_set_cbs: list[tuple[int, Callable[[ParameterChangeSet], None]]] = []
        self._parameter_services: ParameterServices | None = None
        self._parameter_event_pub: ParameterEventPublisher | None = None

        try:
            context._register_node(self)
            self._default_clock = Clock(
                context, ClockType.ROS, _native_clock=self._native.ros_clock()
            )
            if context._runtime_mode == _native.RuntimeMode.ROS2:
                if enable_parameter_events:
                    try:
                        self._parameter_event_pub = ParameterEventPublisher(self)
                    except ImportError:
                        self._parameter_event_pub = None
                if enable_parameter_services:
                    try:
                        self._parameter_services = ParameterServices(self)
                    except ImportError:
                        self._parameter_services = None
        except BaseException:
            self._request_close(EntityClosedError("Node initialization failed"))
            raise

    @contextlib.contextmanager
    def _parameter_mutation_guard(self) -> Any:
        tid = threading.get_ident()
        with self._mut_lock:
            if self._mut_active:
                if self._mut_owner_thread == tid:
                    raise InvalidStateError(
                        "Recursive parameter mutation inside a parameter callback is forbidden"
                    )
                raise BusyError("Concurrent parameter mutation is already in progress on this Node")
            self._mut_active = True
            self._mut_owner_thread = tid
        try:
            yield
        finally:
            with self._mut_lock:
                self._mut_active = False
                self._mut_owner_thread = None

    def _dispatch_parameter_changes(self, changes: ParameterChangeSet) -> None:
        if self._parameter_event_pub is not None:
            self._parameter_event_pub.publish_change_set(changes)
        with self._lock:
            post_cbs = [cb for _, cb in self._post_set_cbs]
        for cb in post_cbs:
            try:
                cb(changes)
            except Exception:
                pass

    @property
    def executor(self) -> Any:
        with self._lock:
            return self._owner

    def get_name(self) -> str:
        return self._native.name

    def get_namespace(self) -> str:
        return self._native.namespace

    def get_fully_qualified_name(self) -> str:
        return self._native.fully_qualified_name

    def get_logger(self) -> Logger:
        return self._logger

    def get_clock(self) -> Clock:
        self._check_open()
        assert self._default_clock is not None
        return self._default_clock

    def _check_open(self) -> None:
        self.context._check_open()
        with self._lock:
            if self._closing:
                raise EntityClosedError("Node is closing")

    def is_closed(self) -> bool:
        with self._lock:
            if self._closing:
                return True
        return self._native.state == _native._EntityState.CLOSED

    def shutdown_info(self) -> Any:
        return self.context.shutdown_info()

    def _add_entity(self, entity: Any) -> None:
        with self._lock:
            self._check_open()
            self._entities.add(entity)
            if self._owner is not None:
                try:
                    self._owner._add_entity(entity)
                except BaseException:
                    self._entities.discard(entity)
                    entity.close()
                    raise

    def _request_close(self, cause: BaseException | None) -> None:
        with self._lock:
            self._closing = True
            entities = tuple(self._entities)
            self._on_set_cbs.clear()
            self._post_set_cbs.clear()
            self._parameter_event_pub = None
            self._parameter_services = None
        for entity in entities:
            entity._request_close(cause)
        if self._default_clock is not None:
            self._default_clock.close()
        self._native.close()

    def close(self) -> None:
        self._request_close(EntityClosedError("Node was closed"))

    destroy_node = close

    def wait_closed(self, timeout: float | None = None) -> bool:
        from .context import _timeout

        timeout = _timeout(timeout)
        deadline = None if timeout is None else time.monotonic() + timeout
        with self._lock:
            entities = tuple(self._entities)
        for entity in entities:
            remaining = None if deadline is None else max(0.0, deadline - time.monotonic())
            if not entity.wait_closed(remaining):
                return False
        remaining = None if deadline is None else max(0.0, deadline - time.monotonic())
        return self._native.wait_closed(remaining)

    def _retire_bindings(self) -> None:
        with self._lock:
            entities = tuple(self._entities)
        for entity in entities:
            entity._retire_bindings()

    def create_service(
        self,
        service_type: type,
        service_name: str,
        callback: Any,
        qos_profile: Any = None,
        *,
        max_pending_requests: int = 1024,
    ) -> Any:
        from .service import Service
        from .qos import qos_profile_services_default

        return Service(
            self,
            service_type,
            service_name,
            callback,
            qos_profile_services_default if qos_profile is None else qos_profile,
            max_pending_requests,
        )

    def create_client(
        self, service_type: type, service_name: str, qos_profile: Any = None
    ) -> Any:
        from .client import Client
        from .qos import qos_profile_services_default

        return Client(
            self,
            service_type,
            service_name,
            qos_profile_services_default if qos_profile is None else qos_profile,
        )

    def create_publisher(
        self, message_type: type, topic: str, qos_profile: Any = None
    ) -> Any:
        from .publisher import Publisher
        from .qos import qos_profile_default

        return Publisher(
            self,
            message_type,
            topic,
            qos_profile_default if qos_profile is None else qos_profile,
        )

    def create_subscription(
        self,
        message_type: type,
        topic: str,
        callback: Any,
        qos_profile: Any = None,
        *,
        with_message_info: bool = False,
    ) -> Any:
        from .subscription import Subscription
        from .qos import qos_profile_default

        return Subscription(
            self,
            message_type,
            topic,
            callback,
            qos_profile_default if qos_profile is None else qos_profile,
            with_message_info=with_message_info,
        )

    def create_generic_publisher(self, topic_name: str, runtime_type: Any, qos_profile: Any) -> Any:
        from .extensions import GenericPublisher

        return GenericPublisher(self, topic_name, runtime_type, qos_profile)

    def create_generic_subscription(
        self, topic_name: str, runtime_type: Any, callback: Any, qos_profile: Any
    ) -> Any:
        from .extensions import GenericSubscription

        return GenericSubscription(self, topic_name, runtime_type, callback, qos_profile)

    def create_timer(
        self,
        period_sec: float,
        callback: Any,
        *,
        clock: Any = None,
        autostart: bool = True,
        with_timer_info: bool = False,
    ) -> Any:
        from .timer import Timer

        timer_clock = clock if clock is not None else self.get_clock()
        return Timer(
            self,
            period_sec,
            callback,
            clock=timer_clock,
            autostart=autostart,
            with_timer_info=with_timer_info,
        )

    def create_wall_timer(
        self,
        period_sec: float,
        callback: Any,
        *,
        autostart: bool = True,
        with_timer_info: bool = False,
    ) -> Any:
        from .timer import Timer

        wall_clock = Clock(self.context, ClockType.STEADY)
        return Timer(
            self,
            period_sec,
            callback,
            clock=wall_clock,
            autostart=autostart,
            with_timer_info=with_timer_info,
        )

    def create_time_jump_event(self, callback: Any = None) -> Any:
        from .event import TimeJumpEvent

        return TimeJumpEvent(self, callback=callback)

    def create_graph_event(self, callback: Any) -> Any:
        from .graph import GraphEvent

        return GraphEvent(self.context, node=self, callback=callback)

    def create_guard_condition(self, callback: Any) -> Any:
        from .event import GuardCondition

        return GuardCondition(self, callback)

    def declare_parameter(
        self,
        name: str,
        value: Any = None,
        descriptor: ParameterDescriptor | None = None,
        *,
        ignore_override: bool = False,
        parameter_type: ParameterType | None = None,
    ) -> Parameter:
        self._check_open()
        parameter = Parameter(name, value, parameter_type=parameter_type)
        with self._parameter_mutation_guard():
            result = self._native.declare_parameter(
                name,
                parameter._native.value,
                descriptor or ParameterDescriptor(),
                ignore_override,
            )
            changes = ParameterChangeSet._from_native(self._native.take_parameter_changes())
            self._dispatch_parameter_changes(changes)
            return Parameter._from_native(result)

    def undeclare_parameter(self, name: str) -> None:
        self._check_open()
        with self._parameter_mutation_guard():
            self._native.undeclare_parameter(name)
            changes = ParameterChangeSet._from_native(self._native.take_parameter_changes())
            self._dispatch_parameter_changes(changes)

    def has_parameter(self, name: str) -> bool:
        self._check_open()
        return self._native.has_parameter(name)

    def get_parameter(self, name: str) -> Parameter:
        self._check_open()
        return Parameter._from_native(self._native.get_parameter(name))

    def get_parameters(self, names: Sequence[str]) -> tuple[Parameter, ...]:
        self._check_open()
        return tuple(
            Parameter._from_native(value) for value in self._native.get_parameters(list(names))
        )

    def describe_parameter(self, name: str) -> ParameterDescriptor:
        self._check_open()
        return self._native.describe_parameter(name)

    def describe_parameters(self, names: Sequence[str]) -> tuple[ParameterDescriptor, ...]:
        self._check_open()
        return tuple(self._native.describe_parameters(list(names)))

    def list_parameters(self, prefixes: Sequence[str] | None = None, depth: int = 0) -> Any:
        self._check_open()
        return self._native.list_parameters(list(prefixes or ()), depth)

    def validate_parameters(self, parameters: Sequence[Parameter]) -> None:
        self._check_open()
        self._native.validate_parameters([parameter._native for parameter in parameters])

    def _set_parameters_atomically_guarded(
        self, parameters: Sequence[Parameter]
    ) -> SetParameterResult:
        param_tuple = tuple(parameters)
        native_params = [parameter._native for parameter in param_tuple]
        try:
            self._native.validate_parameters(native_params)
        except Exception as exc:
            return SetParameterResult(successful=False, reason=str(exc))

        with self._lock:
            on_cbs = [cb for _, cb in self._on_set_cbs]
        for cb in on_cbs:
            try:
                res = cb(param_tuple)
                if not isinstance(res, SetParameterResult):
                    return SetParameterResult(
                        successful=False,
                        reason="on_set_parameters callback must return SetParameterResult",
                    )
                if not res.successful:
                    return res
            except Exception as exc:
                return SetParameterResult(
                    successful=False, reason=f"Parameter callback exception: {exc}"
                )

        try:
            delta = self._native.set_parameters_atomically(native_params)
        except Exception as exc:
            return SetParameterResult(successful=False, reason=str(exc))
        # Drain recorded changes so subsequent declare/set won't re-emit them
        self._native.take_parameter_changes()
        changes = ParameterChangeSet._from_native(delta)
        self._dispatch_parameter_changes(changes)
        return SetParameterResult(successful=True, reason="")

    def set_parameters_atomically(self, parameters: Sequence[Parameter]) -> SetParameterResult:
        self._check_open()
        with self._parameter_mutation_guard():
            return self._set_parameters_atomically_guarded(parameters)

    def set_parameters(self, parameters: Sequence[Parameter]) -> tuple[SetParameterResult, ...]:
        self._check_open()
        with self._parameter_mutation_guard():
            results: list[SetParameterResult] = []
            for parameter in parameters:
                results.append(self._set_parameters_atomically_guarded((parameter,)))
            return tuple(results)

    def add_on_set_parameters_callback(
        self, callback: Callable[[Sequence[Parameter]], SetParameterResult]
    ) -> ParameterCallbackHandle:
        self._check_open()
        if not callable(callback):
            raise InvalidArgumentError("Parameter callback must be callable")
        with self._lock:
            cb_id = self._next_cb_id
            self._next_cb_id += 1
            self._on_set_cbs.append((cb_id, callback))

        def _remove() -> None:
            with self._lock:
                self._on_set_cbs = [(cid, cb) for cid, cb in self._on_set_cbs if cid != cb_id]

        return ParameterCallbackHandle(_remove)

    def add_post_set_parameters_callback(
        self, callback: Callable[[ParameterChangeSet], None]
    ) -> ParameterCallbackHandle:
        self._check_open()
        if not callable(callback):
            raise InvalidArgumentError("Parameter event callback must be callable")
        with self._lock:
            cb_id = self._next_cb_id
            self._next_cb_id += 1
            self._post_set_cbs.append((cb_id, callback))

        def _remove() -> None:
            with self._lock:
                self._post_set_cbs = [(cid, cb) for cid, cb in self._post_set_cbs if cid != cb_id]

        return ParameterCallbackHandle(_remove)

    def take_parameter_changes(self) -> ParameterChangeSet:
        self._check_open()
        return ParameterChangeSet._from_native(self._native.take_parameter_changes())

    def graph_snapshot(self) -> Any:
        self._check_open()
        return self.context.graph_snapshot()

    def get_node_names_and_namespaces(self) -> tuple[tuple[str, str], ...]:
        snap = self.graph_snapshot()
        return tuple((n.node_name, n.node_namespace) for n in snap.nodes)

    def get_topics(self) -> tuple[Any, ...]:
        return tuple(self.graph_snapshot().topics)

    def get_services(self) -> tuple[Any, ...]:
        return tuple(self.graph_snapshot().services)

    def get_actions(self) -> tuple[Any, ...]:
        return tuple(self.graph_snapshot().actions)

    def get_topic_names_and_types(self) -> list[tuple[str, list[str]]]:
        out: list[tuple[str, list[str]]] = []
        for t in self.graph_snapshot().topics:
            types = sorted({ep.wire_type for ep in t.endpoints if ep.wire_type})
            out.append((t.topic_name, types))
        return out

    def get_service_names_and_types(self) -> list[tuple[str, list[str]]]:
        out: list[tuple[str, list[str]]] = []
        for s in self.graph_snapshot().services:
            types = sorted({ep.request_wire_type for ep in s.endpoints if ep.request_wire_type})
            out.append((s.service_name, types))
        return out

    def get_publishers_info_by_topic(self, topic_name: str) -> tuple[Any, ...]:
        for t in self.graph_snapshot().topics:
            if t.topic_name == topic_name:
                return tuple(ep for ep in t.endpoints if ep.kind == _native.EndpointKind.PUBLISHER)
        return ()

    def get_subscriptions_info_by_topic(self, topic_name: str) -> tuple[Any, ...]:
        for t in self.graph_snapshot().topics:
            if t.topic_name == topic_name:
                return tuple(ep for ep in t.endpoints if ep.kind == _native.EndpointKind.SUBSCRIBER)
        return ()

    def count_publishers(self, topic_name: str) -> int:
        return len(self.get_publishers_info_by_topic(topic_name))

    def count_subscribers(self, topic_name: str) -> int:
        return len(self.get_subscriptions_info_by_topic(topic_name))
