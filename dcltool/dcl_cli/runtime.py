"""Short-lived Tool runtime session built strictly on public DCLPY APIs."""
from __future__ import annotations

import itertools
import os
import signal
import threading
import time
from dataclasses import dataclass
from typing import Any, Callable

import dclpy
from dclpy.exceptions import DclpyTimeoutError, InvalidArgumentError

_NODE_SEQ = itertools.count(1)
_HIDDEN_TOPICS = {"/rosout", "/parameter_events"}


@dataclass(frozen=True)
class SessionConfig:
    domain_id: int = 0
    runtime_mode: dclpy.RuntimeMode = dclpy.RuntimeMode.ROS2
    output_format: str = "text"
    timeout_sec: float = 5.0
    discover_sec: float = 0.5
    include_hidden: bool = False
    debug: bool = False
    enable_statistics: bool = False
    cli_args: tuple[str, ...] = ()


def normalize_name(name: str) -> str:
    if not isinstance(name, str) or not name.strip():
        raise InvalidArgumentError("Logical name must be a non-empty string")
    s = name.strip()
    if not s.startswith("/"):
        s = "/" + s
    while "//" in s:
        s = s.replace("//", "/")
    if len(s) > 1 and s.endswith("/"):
        s = s[:-1]
    return s


def node_fqn(node_namespace: str, node_name: str) -> str:
    ns = (node_namespace or "/").strip()
    if not ns.startswith("/"):
        ns = "/" + ns
    if ns == "/":
        return f"/{node_name}"
    return f"{ns.rstrip('/')}/{node_name}"


def is_hidden_node(name: str, namespace: str = "/") -> bool:
    fqn = node_fqn(namespace, name) if not name.startswith("/") else name
    parts = [p for p in fqn.split("/") if p]
    return any(p.startswith("_") for p in parts)


def is_hidden_topic(topic_name: str) -> bool:
    if topic_name in _HIDDEN_TOPICS:
        return True
    parts = [p for p in topic_name.split("/") if p]
    return any(p.startswith("_") for p in parts)


def is_hidden_service(service_name: str) -> bool:
    parts = [p for p in service_name.split("/") if p]
    if any(p.startswith("_") for p in parts):
        return True
    if parts and parts[-1] in {
        "describe_parameters",
        "get_parameter_types",
        "get_parameters",
        "list_parameters",
        "set_parameters",
        "set_parameters_atomically",
        "get_type_description",
    }:
        return True
    return False


def is_hidden_action(action_name: str) -> bool:
    parts = [p for p in action_name.split("/") if p]
    return any(p.startswith("_") for p in parts)


def wire_to_logical_type(wire_type: str) -> str:
    """Best-effort mapping of ROS 2 DDS wire type name to pkg/kind/Name."""
    if "::dds_::" in wire_type:
        prefix, tail = wire_type.split("::dds_::", 1)
        if tail.endswith("_"):
            tail = tail[:-1]
        parts = [p for p in prefix.split("::") if p]
        if len(parts) >= 2:
            return f"{parts[0]}/{parts[1]}/{tail}"
    return wire_type


def logical_to_wire_type(interface_name: str) -> str:
    """Convert pkg/msg/Name to pkg::msg::dds_::Name_ if logical form is given."""
    if "::dds_::" in interface_name:
        return interface_name
    parts = [p for p in interface_name.split("/") if p]
    if len(parts) == 3 and parts[1] in ("msg", "srv", "action"):
        return f"{parts[0]}::{parts[1]}::dds_::{parts[2]}_"
    return interface_name


class ToolSession:
    """Manages one short-lived DCLPY Context, internal tool Node, and SingleThreadedExecutor."""

    def __init__(self, config: SessionConfig) -> None:
        self.config = config
        self._interrupted = threading.Event()
        self._prev_sigint: Any = None
        self._sigint_installed = False

        obs = None
        if config.enable_statistics:
            obs = dclpy.ObservabilityOptions()
            obs.collect_native_statistics = True
            obs.publish_local_statistics = True
            obs.metrics = dclpy.MetricKindMask.all()

        self.context = dclpy.Context(
            domain_id=config.domain_id,
            runtime_mode=config.runtime_mode,
            args=list(config.cli_args) if config.cli_args else None,
            observability=obs,
        )
        node_name = f"_dclcli_{os.getpid()}_{next(_NODE_SEQ)}"
        self.node = dclpy.Node(node_name, context=self.context)
        self.executor = dclpy.SingleThreadedExecutor(self.context)
        self.executor.add_node(self.node)

    @property
    def interrupted(self) -> bool:
        return self._interrupted.is_set()

    def request_interrupt(self) -> None:
        self._interrupted.set()
        try:
            self.executor.request_shutdown()
        except Exception:
            pass

    def _on_sigint(self, signum: int, frame: Any) -> None:
        del signum, frame
        self.request_interrupt()

    def __enter__(self) -> ToolSession:
        if threading.current_thread() is threading.main_thread():
            self._prev_sigint = signal.getsignal(signal.SIGINT)
            signal.signal(signal.SIGINT, self._on_sigint)
            self._sigint_installed = True
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        del exc_type, exc, tb
        self.close()

    def close(self) -> None:
        try:
            if self.executor.state != dclpy.ExecutorState.STOPPED:
                self.executor.request_shutdown()
                self.executor.shutdown(timeout=5.0)
        except Exception:
            pass
        try:
            self.node.close()
        except Exception:
            pass
        try:
            if self.context.ok():
                self.context.shutdown(timeout=5.0)
        except Exception:
            pass
        if self._sigint_installed:
            try:
                signal.signal(signal.SIGINT, self._prev_sigint)
            except Exception:
                pass
            self._sigint_installed = False

    def spin_for(self, duration_sec: float) -> None:
        if duration_sec <= 0.0:
            return
        deadline = time.monotonic() + duration_sec
        while not self._interrupted.is_set():
            remaining = deadline - time.monotonic()
            if remaining <= 0.0:
                break
            self.executor.spin_once(min(0.05, remaining))

    def spin_until(
        self,
        predicate: Callable[[], bool],
        *,
        deadline: float,
        timeout_message: str = "Operation timed out",
    ) -> None:
        while not self._interrupted.is_set():
            if predicate():
                return
            remaining = deadline - time.monotonic()
            if remaining <= 0.0:
                raise DclpyTimeoutError(timeout_message)
            self.executor.spin_once(min(0.05, remaining))
        raise KeyboardInterrupt("Interrupted by user")

    def discover_graph(self, wait_sec: float | None = None) -> Any:
        wait = self.config.discover_sec if wait_sec is None else float(wait_sec)
        if wait > 0.0:
            self.spin_for(wait)
        if self._interrupted.is_set():
            raise KeyboardInterrupt("Interrupted by user")
        return self.context.graph_snapshot()


def qos_to_dict(qos: Any) -> dict[str, Any]:
    def _dur(d: Any) -> dict[str, Any]:
        kind_name = d.kind.name.lower()
        if kind_name == "finite":
            return {"kind": "finite", "nanoseconds": int(d.nanoseconds)}
        if kind_name == "infinite":
            return {"kind": "infinite"}
        return {"kind": "system_default"}

    if callable(getattr(qos, "history", None)):
        hist = qos.history()
        hist_kind = hist.kind.name.lower()
        hist_depth = int(hist.depth)
        rel = qos.reliability().name.lower()
        dur = qos.durability().name.lower()
        liv = qos.liveliness().name.lower()
        lease = _dur(qos.liveliness_lease_duration())
        deadline = _dur(qos.deadline())
        lifespan = _dur(qos.lifespan())
        blocking = _dur(qos.max_blocking_time())
    else:
        hist_kind = qos.history.name.lower()
        hist_depth = int(qos.depth)
        rel = qos.reliability.name.lower()
        dur = qos.durability.name.lower()
        liv = qos.liveliness.name.lower()
        lease = _dur(qos.liveliness_lease_duration)
        deadline = _dur(qos.deadline)
        lifespan = _dur(qos.lifespan)
        blocking = _dur(qos.max_blocking_time)

    return {
        "history": {"kind": hist_kind, "depth": hist_depth},
        "reliability": rel,
        "durability": dur,
        "liveliness": {
            "kind": liv,
            "lease_duration": lease,
        },
        "deadline": deadline,
        "lifespan": lifespan,
        "max_blocking_time": blocking,
    }
