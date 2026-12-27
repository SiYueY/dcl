"""DCL Python runtime API (dclpy)."""

import time
import warnings
import weakref
from enum import Enum

__all__ = [
    "__version__",
    "Reliability",
    "Durability",
    "ErrorCode",
    "RequestState",
    "QoS",
    "DclpyError",
    "Context",
    "Node",
    "Publisher",
    "Subscriber",
    "Client",
    "Server",
    "ResponseFuture",
    "Executor",
    "init",
    "shutdown",
    "ok",
    "create_node",
    "spin",
    "spin_once",
    "spin_until_future_complete",
]


class Reliability(Enum):
    BEST_EFFORT = 0
    RELIABLE = 1


class Durability(Enum):
    VOLATILE = 0
    TRANSIENT_LOCAL = 1


class ErrorCode(Enum):
    OK = 0
    ERROR = 1
    UNSUPPORTED = 2
    BAD_PARAMETER = 3
    PRECONDITION_NOT_MET = 4
    OUT_OF_RESOURCES = 5
    NOT_ENABLED = 6
    IMMUTABLE_POLICY = 7
    INCONSISTENT_POLICY = 8
    ALREADY_DELETED = 9
    TIMEOUT = 10
    NO_DATA = 11
    ILLEGAL_OPERATION = 12
    NOT_ALLOWED_BY_SECURITY = 13
    CANCELLED = 0x10000
    CLEANUP_FAILED = 0x10001


class RequestState(Enum):
    PENDING = 0
    SUCCEEDED = 1
    TIMED_OUT = 2
    CANCELLED = 3
    STOPPED = 4
    FAILED = 5


class DclpyError(RuntimeError):
    def __init__(self, code, message):
        super().__init__(message)
        self.code = code


class QoS:
    def __init__(
        self,
        reliability=Reliability.RELIABLE,
        durability=Durability.VOLATILE,
        depth=10,
        max_samples=0,
        max_instances=0,
        max_samples_per_instance=0,
        max_blocking_time=0.0,
    ):
        if not isinstance(reliability, Reliability):
            raise TypeError("reliability must be Reliability")
        if not isinstance(durability, Durability):
            raise TypeError("durability must be Durability")
        self.reliability = reliability
        self.durability = durability
        self.depth = depth
        self.max_samples = max_samples
        self.max_instances = max_instances
        self.max_samples_per_instance = max_samples_per_instance
        self.max_blocking_time = max_blocking_time

    @staticmethod
    def reliable(depth=10):
        return QoS(Reliability.RELIABLE, Durability.VOLATILE, depth)

    @staticmethod
    def best_effort(depth=10):
        return QoS(Reliability.BEST_EFFORT, Durability.VOLATILE, depth)

    def _to_handle(self):
        return _dclpy._QoS(
            self.reliability.value,
            self.durability.value,
            self.depth,
            self.max_samples,
            self.max_instances,
            self.max_samples_per_instance,
            float(self.max_blocking_time),
        )

    @staticmethod
    def _from_handle(handle):
        return QoS(
            Reliability(handle.reliability),
            Durability(handle.durability),
            handle.depth,
            handle.max_samples,
            handle.max_instances,
            handle.max_samples_per_instance,
            handle.max_blocking_time,
        )


from . import _dclpy  # noqa: E402

__version__ = _dclpy.__version__


def _require_qos(qos):
    if qos is None:
        return QoS.reliable()
    if isinstance(qos, QoS):
        return qos
    if isinstance(qos, int) and not isinstance(qos, bool):
        return QoS.reliable(qos)
    raise TypeError("qos must be QoS, int depth, or None")


def _require_numeric_seconds(value, name):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise TypeError(f"{name} must be a number")
    return float(value)


def _service_types(service_type):
    try:
        request_type = service_type.Request
        response_type = service_type.Response
    except AttributeError as error:
        raise DclpyError(
            ErrorCode.BAD_PARAMETER, "service_type must define Request and Response"
        ) from error
    return request_type, response_type


class Context:
    def __init__(self, domain_id=None, *, xml_path="", participant_profile=""):
        if domain_id is not None:
            if isinstance(domain_id, bool) or not isinstance(domain_id, int):
                raise TypeError("domain_id must be an int or None")
            if domain_id < 0 or domain_id > 0xFFFFFFFF:
                raise DclpyError(ErrorCode.BAD_PARAMETER, "domain_id out of supported range")
        self._handle = _dclpy._Context(domain_id, xml_path, participant_profile)
        self._futures = weakref.WeakSet()

    def create_node(self, name):
        return Node(name, context=self)

    def shutdown(self):
        self._handle.shutdown()

    def is_shutdown(self):
        return self._handle.is_shutdown()

    def ok(self):
        return not self.is_shutdown()

    def _register_future(self, future):
        self._futures.add(future)

    def _dispatch_future_callbacks(self):
        for future in list(self._futures):
            future._dispatch_callbacks()

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        self.shutdown()


class Node:
    def __init__(self, node_name, *, context=None):
        if not isinstance(node_name, str):
            raise TypeError("node_name must be str")
        self._context = _require_context(context)
        self._handle = self._context._handle.create_node(node_name)
        self._executor = None
        self._publishers = weakref.WeakSet()
        self._subscribers = weakref.WeakSet()
        self._clients = weakref.WeakSet()
        self._servers = weakref.WeakSet()

    def get_name(self):
        return self._handle.name()

    def create_publisher(self, msg_type, topic_name, qos=None):
        qos = _require_qos(qos)
        handle = self._handle.create_publisher(msg_type, topic_name, qos._to_handle())
        publisher = Publisher(self, msg_type, handle)
        self._publishers.add(publisher)
        return publisher

    def create_subscriber(self, msg_type, topic_name, callback, qos=None):
        if callback is not None and not callable(callback):
            raise TypeError("callback must be callable or None")
        qos = _require_qos(qos)
        handle = self._handle.create_subscriber(
            msg_type, topic_name, qos._to_handle(), callback
        )
        subscriber = Subscriber(self, msg_type, handle)
        self._subscribers.add(subscriber)
        return subscriber

    def create_client(self, service_type, request_topic, response_topic, *, options=None):
        if options is None:
            options = Client.Options()
        if not isinstance(options, Client.Options):
            raise TypeError("options must be Client.Options")
        request_type, response_type = _service_types(service_type)
        handle = self._handle.create_client(
            request_type,
            response_type,
            request_topic,
            response_topic,
            options.qos._to_handle(),
            options.pending,
            _require_numeric_seconds(options.default_timeout, "default_timeout"),
        )
        client = Client(self, request_type, response_type, handle)
        self._clients.add(client)
        return client

    def create_server(self, service_type, request_topic, response_topic, callback, *, qos=None):
        if not callable(callback):
            raise TypeError("callback must be callable")
        request_type, response_type = _service_types(service_type)
        qos = _require_qos(qos)

        def adapted_callback(request):
            response = response_type()
            result = callback(request, response)
            return response if result is None else result

        handle = self._handle.create_server(
            request_type,
            response_type,
            request_topic,
            response_topic,
            adapted_callback,
            qos._to_handle(),
        )
        server = Server(self, request_type, response_type, handle)
        self._servers.add(server)
        return server

    def _forget_endpoint(self, endpoint):
        self._publishers.discard(endpoint)
        self._subscribers.discard(endpoint)
        self._clients.discard(endpoint)
        self._servers.discard(endpoint)

    def destroy_publisher(self, publisher):
        if publisher not in self._publishers:
            return False
        publisher.close()
        return True

    def destroy_subscriber(self, subscriber):
        if subscriber not in self._subscribers:
            return False
        subscriber.close()
        return True

    def destroy_client(self, client):
        if client not in self._clients:
            return False
        client.close()
        return True

    def destroy_server(self, server):
        if server not in self._servers:
            return False
        server.close()
        return True

    def close(self):
        executor = self._executor
        try:
            self._handle.close()
        finally:
            if executor is not None:
                executor._nodes.discard(self)
            self._executor = None
            self._publishers.clear()
            self._subscribers.clear()
            self._clients.clear()
            self._servers.clear()

    def destroy_node(self):
        self.close()


class Publisher:
    def __init__(self, node, message_type, handle):
        self._node = node
        self._message_type = message_type
        self._handle = handle

    def publish(self, message):
        if not self._handle.publish(message):
            raise DclpyError(ErrorCode.ERROR, "publish failed")

    def get_subscriber_count(self):
        return self._handle.get_subscriber_count()

    def get_qos(self):
        return QoS._from_handle(self._handle.get_qos())

    def get_topic_name(self):
        return self._handle.get_topic_name()

    def close(self):
        try:
            self._handle.close()
        finally:
            self._node._forget_endpoint(self)

    def destroy(self):
        self.close()


class Subscriber:
    def __init__(self, node, message_type, handle):
        self._node = node
        self._message_type = message_type
        self._handle = handle

    def subscribe(self, message, timeout=0.0):
        return self._handle.subscribe(message, _require_numeric_seconds(timeout, "timeout"))

    def get_publisher_count(self):
        return self._handle.get_publisher_count()

    def get_qos(self):
        return QoS._from_handle(self._handle.get_qos())

    def get_topic_name(self):
        return self._handle.get_topic_name()

    def close(self):
        try:
            self._handle.close()
        finally:
            self._node._forget_endpoint(self)

    def destroy(self):
        self.close()


class Client:
    class Options:
        def __init__(self, qos=None, pending=64, default_timeout=1.0):
            self.qos = _require_qos(qos)
            if isinstance(pending, bool) or not isinstance(pending, int) or pending <= 0:
                raise DclpyError(ErrorCode.BAD_PARAMETER, "pending must be positive")
            self.pending = pending
            self.default_timeout = _require_numeric_seconds(default_timeout, "default_timeout")

    def __init__(self, node, request_type, response_type, handle):
        self._node = node
        self._request_type = request_type
        self._response_type = response_type
        self._handle = handle

    def wait_for_service(self, timeout_sec=None):
        if timeout_sec is None:
            while not self._node._context.is_shutdown():
                try:
                    if self._handle.wait_for_service(0.05):
                        return True
                except DclpyError as error:
                    if error.code == ErrorCode.ALREADY_DELETED:
                        return False
                    if error.code == ErrorCode.PRECONDITION_NOT_MET:
                        time.sleep(0.001)
                        continue
                    raise
            return False
        return self._handle.wait_for_service(_require_numeric_seconds(timeout_sec, "timeout_sec"))

    def service_is_ready(self):
        return self._handle.service_is_ready()

    def get_request_topic_name(self):
        return self._handle.get_request_topic_name()

    def get_response_topic_name(self):
        return self._handle.get_response_topic_name()

    def async_send_request(self, value, timeout=None):
        if timeout is not None:
            timeout = _require_numeric_seconds(timeout, "timeout")
        node = self._node
        if node._executor is None or node._executor.is_closed():
            _resolve_executor(None, node).add_node(node)
        handle = self._handle.async_send_request(value, timeout)
        return ResponseFuture(self._response_type, handle, node._context)

    def call_async(self, request):
        return self.async_send_request(request)

    def close(self):
        try:
            self._handle.close()
        finally:
            self._node._forget_endpoint(self)

    def destroy(self):
        self.close()


class Server:
    def __init__(self, node, request_type, response_type, handle):
        self._node = node
        self._request_type = request_type
        self._response_type = response_type
        self._handle = handle

    def get_request_topic_name(self):
        return self._handle.get_request_topic_name()

    def get_response_topic_name(self):
        return self._handle.get_response_topic_name()

    def close(self):
        try:
            self._handle.close()
        finally:
            self._node._forget_endpoint(self)

    def destroy(self):
        self.close()


class ResponseFuture:
    def __init__(self, response_type, handle, context):
        self._response_type = response_type
        self._handle = handle
        self._context = context
        self._callbacks = []
        context._register_future(self)

    def _terminal(self):
        return self.state() != RequestState.PENDING

    def result(self):
        state = self.state()
        if state in (RequestState.PENDING, RequestState.CANCELLED):
            return None
        return self._handle.result()

    def wait_for(self, timeout):
        return self._handle.wait_for(_require_numeric_seconds(timeout, "timeout"))

    def cancel(self):
        if self._handle.cancel():
            self._dispatch_callbacks()

    def cancelled(self):
        return self.state() == RequestState.CANCELLED

    def done(self):
        return self.state() not in (RequestState.PENDING, RequestState.CANCELLED)

    def exception(self):
        state = self.state()
        if state in (RequestState.PENDING, RequestState.SUCCEEDED, RequestState.CANCELLED):
            return None
        try:
            self._handle.result()
        except DclpyError as error:
            return error
        return None

    def state(self):
        return RequestState(self._handle.state())

    def add_done_callback(self, callback):
        if not callable(callback):
            raise TypeError("callback must be callable")
        if self._terminal():
            callback(self)
            return
        self._callbacks.append(callback)

    def _dispatch_callbacks(self):
        if not self._callbacks or not self._terminal():
            return
        callbacks, self._callbacks = self._callbacks, []
        for callback in callbacks:
            try:
                callback(self)
            except Exception as error:
                warnings.warn(f"Unhandled exception in done callback: {error}", RuntimeWarning)


class Executor:
    def __init__(self, context=None):
        self._context = _require_context(context)
        self._handle = _dclpy._Executor(self._context._handle)
        self._nodes = set()

    def add_node(self, node):
        if not isinstance(node, Node):
            raise TypeError("node must be Node")
        if node in self._nodes:
            return False
        old_executor = node._executor
        if old_executor is not None and old_executor is not self:
            if old_executor is _global_executor:
                old_executor.remove_node(node)
            else:
                raise DclpyError(ErrorCode.BAD_PARAMETER, "node already attached to another executor")
        self._handle.add_node(node._handle)
        node._executor = self
        self._nodes.add(node)
        return True

    def remove_node(self, node):
        if not isinstance(node, Node):
            raise TypeError("node must be Node")
        if node not in self._nodes:
            return
        try:
            self._handle.remove_node(node._handle)
        except DclpyError as error:
            if error.code != ErrorCode.PRECONDITION_NOT_MET:
                raise
        finally:
            self._nodes.discard(node)
            if node._executor is self:
                node._executor = None

    def spin(self):
        while (
            not self._handle.is_stopped()
            and not self._handle.is_closed()
            and not self._context.is_shutdown()
        ):
            try:
                self.spin_once(timeout_sec=0.1)
            except DclpyError as error:
                if error.code == ErrorCode.ALREADY_DELETED and self._context.is_shutdown():
                    break
                raise
        self._context._dispatch_future_callbacks()

    def spin_once(self, timeout_sec=None):
        if timeout_sec is None:
            self._handle.spin_once(None)
        else:
            timeout_sec = _require_numeric_seconds(timeout_sec, "timeout_sec")
            self._handle.spin_once(None if timeout_sec < 0 else timeout_sec)
        self._context._dispatch_future_callbacks()

    def spin_until_future_complete(self, future, timeout_sec=None):
        if not isinstance(future, ResponseFuture):
            raise TypeError("future must be ResponseFuture")
        if timeout_sec is not None:
            timeout_sec = _require_numeric_seconds(timeout_sec, "timeout_sec")
        unlimited = timeout_sec is None or timeout_sec < 0
        start = time.monotonic()
        while (
            not future._terminal()
            and not self._handle.is_stopped()
            and not self._handle.is_closed()
            and not self._context.is_shutdown()
        ):
            if unlimited:
                self.spin_once(None)
            else:
                remaining = timeout_sec - (time.monotonic() - start)
                if remaining <= 0:
                    break
                self.spin_once(min(remaining, 0.1))
            self._context._dispatch_future_callbacks()
        self._context._dispatch_future_callbacks()

    def is_stopped(self):
        return self._handle.is_stopped()

    def request_stop(self):
        self._handle.request_stop()

    def reset_stop(self):
        self._handle.reset_stop()

    def close(self):
        try:
            self._handle.close()
        finally:
            for node in list(self._nodes):
                if node._executor is self:
                    node._executor = None
            self._nodes.clear()

    def is_closed(self):
        return self._handle.is_closed()


_default_context = None
_global_executor = None


def _require_context(context=None):
    if context is None:
        context = _default_context
    if context is None:
        raise DclpyError(
            ErrorCode.PRECONDITION_NOT_MET, "dclpy is not initialized; call init() or pass context"
        )
    if not isinstance(context, Context):
        raise TypeError("context must be Context")
    return context


def init(*, domain_id=None, xml_path="", participant_profile=""):
    global _default_context, _global_executor
    if _default_context is not None and not _default_context.is_shutdown():
        raise DclpyError(ErrorCode.PRECONDITION_NOT_MET, "dclpy context is already initialized")
    if _global_executor is not None:
        try:
            _global_executor.close()
        except Exception:
            pass
        _global_executor = None
    _default_context = Context(domain_id, xml_path=xml_path, participant_profile=participant_profile)


def shutdown(*, context=None):
    global _default_context, _global_executor
    if context is None:
        context = _default_context
        if _global_executor is not None:
            try:
                _global_executor.close()
            except Exception:
                pass
            _global_executor = None
    elif _global_executor is not None and _global_executor._context is context:
        try:
            _global_executor.close()
        except Exception:
            pass
        _global_executor = None
    if context is None:
        return
    context.shutdown()
    if context is _default_context:
        _default_context = None


def ok(*, context=None):
    if context is None:
        context = _default_context
    return context is not None and context.ok()


def create_node(node_name, *, context=None):
    return Node(node_name, context=_require_context(context))


def _resolve_executor(executor, node):
    global _global_executor
    if executor is not None:
        if not isinstance(executor, Executor):
            raise TypeError("executor must be Executor")
        return executor
    if _global_executor is None or _global_executor.is_closed():
        _global_executor = Executor(node._context)
    return _global_executor


def spin(node, executor=None):
    if not isinstance(node, Node):
        raise TypeError("node must be Node")
    executor = _resolve_executor(executor, node)
    added = executor.add_node(node)
    try:
        executor.spin()
    finally:
        if added:
            executor.remove_node(node)


def spin_once(node, *, executor=None, timeout_sec=None):
    if not isinstance(node, Node):
        raise TypeError("node must be Node")
    executor = _resolve_executor(executor, node)
    added = executor.add_node(node)
    try:
        executor.spin_once(timeout_sec=timeout_sec)
    finally:
        if added:
            executor.remove_node(node)


def spin_until_future_complete(node, future, executor=None, timeout_sec=None):
    if not isinstance(node, Node):
        raise TypeError("node must be Node")
    executor = _resolve_executor(executor, node)
    added = executor.add_node(node)
    try:
        executor.spin_until_future_complete(future, timeout_sec=timeout_sec)
    finally:
        if added:
            executor.remove_node(node)
