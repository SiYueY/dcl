import threading
from types import SimpleNamespace

import pytest

from dclpy import (
    ActionServer,
    MiddlewareError,
    NotFoundError,
    ProtocolFaultError,
    SingleThreadedExecutor,
)
from dclpy import _dclpy as native


@pytest.mark.parametrize("failure", [None, NotFoundError, MiddlewareError, ProtocolFaultError])
@pytest.mark.parametrize("cleanup_failed", [False, True])
def test_accept_completion_retires_proven_failure_but_retains_indeterminate_owner(failure, cleanup_failed):
    # Inject only the native completion outcome. Exercise the actual protocol
    # handler and executor ACK boundary together without corrupting a DDS peer.
    server = ActionServer.__new__(ActionServer)
    identifier, payload = object(), object()
    handle = SimpleNamespace(_identifier=identifier)
    resolved, closed, acknowledged, popped = [], [], [], []
    operation = ("accept", (handle, resolved.append))
    server._protocol = {11: operation}
    server._goal_storage = {identifier: object()}
    server._goals = {identifier: handle}
    server._results = {identifier: payload}
    server._lane_busy = True
    server._native = SimpleNamespace(entity_id=7)
    server._request_close = closed.append

    def check():
        if failure is not None:
            raise failure("injected native outcome")

    completion = SimpleNamespace(operation_id=0, entity_id=7, attachment_generation=1,
                                 kind=native._JobKind.GOAL_RESPONSE, skipped=failure is None or cleanup_failed,
                                 cleanup_failed=cleanup_failed,
                                 check=check)
    owner = SingleThreadedExecutor.__new__(SingleThreadedExecutor)
    owner._lock = threading.RLock()
    owner._operations = {}
    owner._records = {server: SimpleNamespace(entity=server, generation=1)}
    owner._port = object()
    owner._restore_registration = lambda entity: None
    owner._pop_operation = popped.append
    owner._dispatcher = SimpleNamespace(
        peek=lambda port: None if acknowledged else (11, completion),
        acknowledge=lambda port, ticket: acknowledged.append(ticket),
    )
    if failure is ProtocolFaultError or cleanup_failed:
        with pytest.raises(ProtocolFaultError):
            owner._drain_completions()
        assert server._protocol == {11: operation}
        assert server._goals == {identifier: handle} and server._results == {identifier: payload}
        assert not resolved and not acknowledged and not popped
        assert len(closed) == 1 and isinstance(closed[0], ProtocolFaultError)
    else:
        owner._drain_completions()
        assert resolved == [False] and acknowledged == [11] and popped == [0]
        assert not server._protocol and not server._goals and not server._results and not server._goal_storage and not closed
    assert not server._lane_busy


@pytest.mark.parametrize("kind", ["service", "cancel"])
@pytest.mark.parametrize("failure,cleanup_failed", [
    (ProtocolFaultError, False), (ProtocolFaultError, True), (MiddlewareError, True),
])
def test_server_response_protocol_fault_keeps_native_mailbox_job(kind, failure, cleanup_failed):
    closed, acknowledged = [], []
    if kind == "service":
        entity = SimpleNamespace(_dispatch_kind="service", _native=SimpleNamespace(entity_id=7),
                                 _request_close=closed.append)
        native_kind = native._JobKind.SERVICE_RESPONSE
    else:
        entity = ActionServer.__new__(ActionServer)
        entity._native = SimpleNamespace(entity_id=7)
        entity._protocol = {11: ("cancel", None)}
        entity._lane_busy = True
        entity._request_close = closed.append
        native_kind = native._JobKind.CANCEL_RESPONSE

    def check():
        raise failure("injected response outcome")

    completion = SimpleNamespace(operation_id=0, entity_id=7, attachment_generation=1,
                                 kind=native_kind, cleanup_failed=cleanup_failed, check=check)
    owner = SingleThreadedExecutor.__new__(SingleThreadedExecutor)
    owner._lock = threading.RLock()
    owner._operations = {}
    owner._records = {0: SimpleNamespace(entity=entity, generation=1)}
    owner._port = object()
    owner._restore_registration = lambda entity: None
    owner._dispatcher = SimpleNamespace(
        peek=lambda port: (11, completion),
        acknowledge=lambda port, ticket: acknowledged.append(ticket),
    )
    with pytest.raises(ProtocolFaultError):
        owner._drain_completions()
    assert not acknowledged and closed
    assert isinstance(closed[-1], ProtocolFaultError)
    if kind == "cancel":
        assert entity._protocol == {11: ("cancel", None)}
