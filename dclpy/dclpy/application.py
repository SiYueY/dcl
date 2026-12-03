"""Global application convenience API matching the frozen DCLPY top-level contract."""
from __future__ import annotations

from collections.abc import Sequence
import threading
from typing import Any

from .context import Context
from .exceptions import AlreadyExistsError, InvalidArgumentError, InvalidStateError
from .executors import SingleThreadedExecutor
from .future import Future
from .node import Node
from .parameter import Parameter

_APP_LOCK = threading.RLock()
_DEFAULT_CONTEXT: Context | None = None
_DEFAULT_EXECUTOR: SingleThreadedExecutor | None = None


def init(*, args: Sequence[str] | None = None, domain_id: int | None = None) -> None:
    """Initialize the default global Context and default SingleThreadedExecutor."""
    global _DEFAULT_CONTEXT, _DEFAULT_EXECUTOR
    with _APP_LOCK:
        if _DEFAULT_CONTEXT is not None and _DEFAULT_CONTEXT.ok():
            raise AlreadyExistsError("Global default dclpy Context is already initialized")
        ctx = Context(domain_id=domain_id, arguments=tuple(args or ()))
        try:
            exec_ = SingleThreadedExecutor(ctx)
        except BaseException:
            ctx.shutdown()
            raise
        _DEFAULT_CONTEXT = ctx
        _DEFAULT_EXECUTOR = exec_


def create_node(
    name: str,
    namespace: str = "/",
    *,
    parameter_overrides: Sequence[Parameter] = (),
) -> Node:
    """Create a Node on the default Context and immediately attach it to the default Executor."""
    with _APP_LOCK:
        ctx = _DEFAULT_CONTEXT
        exec_ = _DEFAULT_EXECUTOR
    if ctx is None or not ctx.ok() or exec_ is None:
        raise InvalidStateError("Global default dclpy Context is not initialized; call dclpy.init() first")
    node = ctx.create_node(name, namespace=namespace, parameter_overrides=parameter_overrides)
    try:
        exec_.add_node(node)
    except BaseException:
        node.close()
        raise
    return node


def ok() -> bool:
    with _APP_LOCK:
        return _DEFAULT_CONTEXT is not None and _DEFAULT_CONTEXT.ok()


def _require_app_executor(node: Node) -> SingleThreadedExecutor:
    if not isinstance(node, Node):
        raise InvalidArgumentError("Expected a dclpy.Node instance")
    with _APP_LOCK:
        ctx = _DEFAULT_CONTEXT
        exec_ = _DEFAULT_EXECUTOR
    if ctx is None or not ctx.ok() or exec_ is None:
        raise InvalidStateError("Global default dclpy Context is not active")
    if node.context is not ctx:
        raise InvalidStateError("Node does not belong to the global default Context")
    if node.executor is None:
        exec_.add_node(node)
    elif node.executor is not exec_:
        raise InvalidStateError("Node is already attached to a different Executor")
    return exec_


def spin(node: Node) -> None:
    exec_ = _require_app_executor(node)
    exec_.spin()


def spin_once(node: Node, timeout_sec: float | None = None) -> bool:
    exec_ = _require_app_executor(node)
    return bool(exec_.spin_once(timeout_sec=timeout_sec))


def spin_until_future_complete(
    node: Node, future: Future[Any], timeout_sec: float | None = None
) -> bool:
    exec_ = _require_app_executor(node)
    return exec_.spin_until_future_complete(future, timeout_sec=timeout_sec)


def shutdown(timeout: float | None = None) -> None:
    global _DEFAULT_CONTEXT, _DEFAULT_EXECUTOR
    with _APP_LOCK:
        ctx = _DEFAULT_CONTEXT
        exec_ = _DEFAULT_EXECUTOR
    if ctx is None:
        return
    try:
        if exec_ is not None:
            exec_.shutdown(timeout=timeout)
    finally:
        ctx.shutdown(timeout=timeout)
        with _APP_LOCK:
            if _DEFAULT_CONTEXT is ctx:
                _DEFAULT_EXECUTOR = None
                _DEFAULT_CONTEXT = None


__all__ = [
    "init",
    "create_node",
    "ok",
    "spin",
    "spin_once",
    "spin_until_future_complete",
    "shutdown",
]
