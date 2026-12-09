import time
import uuid
from concurrent.futures import ThreadPoolExecutor
from types import SimpleNamespace

import pytest
from example_interfaces_dclpy.action import Fibonacci as Move

from dclpy import (
    ActionClient,
    ActionServer,
    ClientGoalHandle,
    Context,
    EntityClosedError,
    GoalState,
    InvalidArgumentError,
    InvalidStateError,
    ServerGoalHandle,
    SingleThreadedExecutor,
)


@pytest.mark.parametrize("handle_type", [ClientGoalHandle, ServerGoalHandle])
def test_goal_handles_are_factory_only(handle_type):
    with pytest.raises(TypeError):
        handle_type(None)
    with pytest.raises(TypeError):
        handle_type()


@pytest.mark.parametrize("accepted", [False, True])
def test_terminal_before_goal_response_preserves_handle_and_retires_tracking(accepted):
    identifier = uuid.uuid4()
    client = ActionClient.__new__(ActionClient)
    handle = ClientGoalHandle._create(client, identifier, status=GoalState.SUCCEEDED)
    client._records = {identifier: handle}
    client._feedback_callbacks = {identifier: lambda value: None}
    completed = []
    client._owner = SimpleNamespace(_complete_operation=lambda key, result: completed.append(result))
    operation = SimpleNamespace(future=SimpleNamespace(_action_goal_id=identifier))
    client._complete_response(1, operation, "goal", SimpleNamespace(accepted=accepted))
    assert completed == [handle]
    assert handle.accepted is accepted
    assert handle.goal_id == identifier.bytes
    assert handle.status == (GoalState.SUCCEEDED if accepted else GoalState.UNKNOWN)
    assert not client._records and not client._feedback_callbacks
    for attribute in ("goal_id", "accepted", "status"):
        with pytest.raises(AttributeError):
            setattr(handle, attribute, None)


def test_server_handle_readonly_bytes_thread_affinity_and_retained_client_handle():
    context = Context(domain_id=218)
    server_node = context.create_node("handle_server", enable_parameter_services=False,
                                      enable_parameter_events=False)
    client_node = context.create_node("handle_client", enable_parameter_services=False,
                                      enable_parameter_events=False)
    owner = SingleThreadedExecutor(context)
    identifier = uuid.uuid4().bytes
    observed = []

    def execute(handle):
        assert isinstance(handle, ServerGoalHandle)
        assert handle.goal_id == identifier and isinstance(handle.goal_id, bytes)
        assert isinstance(handle.request, Move.Goal)
        assert not handle.is_cancel_requested
        assert not hasattr(handle, "status") and not hasattr(handle, "is_active")
        for attribute in ("goal_id", "request", "is_cancel_requested"):
            with pytest.raises(AttributeError):
                setattr(handle, attribute, None)
        # Automatic dispatch already committed Execute. A duplicate public
        # Execute must fail without invoking another callback or changing FSM.
        with pytest.raises(InvalidStateError):
            handle.execute()
        with pytest.raises(TypeError):
            handle.abort(None)
        with ThreadPoolExecutor(max_workers=1) as pool:
            for method, arguments in (
                (handle.execute, ()), (handle.succeed, (Move.Result(),)),
                (handle.abort, (Move.Result(),)), (handle.canceled, (Move.Result(),)),
                (handle.publish_feedback, (Move.Feedback(),)),
            ):
                with pytest.raises(InvalidStateError):
                    pool.submit(method, *arguments).result(2)
        handle.succeed(Move.Result())
        observed.append(handle)
        return Move.Result()

    server = ActionServer(server_node, Move, "/handle_contract", execute)
    client = ActionClient(client_node, Move, "/handle_contract")
    owner.add_node(server_node)
    owner.add_node(client_node)
    try:
        for invalid in (uuid.uuid4(), bytearray(identifier), b"short"):
            with pytest.raises(InvalidArgumentError):
                client.send_goal_async(Move.Goal(), goal_id=invalid)
        goal = client.send_goal_async(Move.Goal(), goal_id=identifier)
        end = time.monotonic() + 5
        while (not goal.done() or not observed) and time.monotonic() < end:
            owner.spin_once(0.01)
        assert len(observed) == 1
        handle = goal.result(0)
        assert isinstance(handle, ClientGoalHandle)
        assert handle.goal_id == identifier and handle.accepted
        result = handle.get_result_async()
        while not result.done() and time.monotonic() < end:
            owner.spin_once(0.01)
        assert result.result(0).status == int(GoalState.SUCCEEDED)
        assert handle.status == GoalState.SUCCEEDED
        # Tracking is retired independently of the returned handle. A second
        # GetResult still routes by its immutable UUID and reaches the cache.
        assert not client._records and not client._feedback_callbacks
        again = handle.get_result_async()
        while not again.done() and time.monotonic() < end:
            owner.spin_once(0.01)
        assert again.result(0).status == int(GoalState.SUCCEEDED)
        server.close()
        while not server.wait_closed(0) and time.monotonic() < end:
            owner.spin_once(0.01)
        retained = observed[0]
        for method, arguments in (
            (retained.execute, ()), (retained.succeed, (Move.Result(),)),
            (retained.abort, (Move.Result(),)), (retained.canceled, (Move.Result(),)),
            (retained.publish_feedback, (Move.Feedback(),)),
        ):
            with pytest.raises(EntityClosedError):
                method(*arguments)
        assert retained.goal_id == identifier
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_execute_commits_native_transition_on_accepted_goal():
    from dclpy import Future
    from dclpy import _dclpy as native

    context = Context(domain_id=219)
    node = context.create_node("manual_execute", enable_parameter_services=False,
                               enable_parameter_events=False)
    owner = SingleThreadedExecutor(context)
    pending = []
    user_calls = []
    server = ActionServer(node, Move, "/manual_execute", lambda handle: user_calls.append(handle))
    # Hold the automatic dispatch gate to exercise public Execute on a real
    # committed Accepted goal, independently of automatic callback scheduling.
    server._run_execute = pending.append
    client = ActionClient(node, Move, "/manual_execute")
    owner.add_node(node)
    try:
        goal = client.send_goal_async(Move.Goal())
        end = time.monotonic() + 5
        while (not goal.done() or not pending) and time.monotonic() < end:
            owner.spin_once(0.01)
        assert goal.result(0).accepted and len(pending) == 1
        handle = pending[0]
        native_id = native._GoalId()
        native_id.data = list(handle.goal_id)
        assert server._native.goal_state(native_id) == GoalState.ACCEPTED
        complete = Future(executor=owner)

        def transition(_future):
            handle.execute()
            assert server._native.goal_state(native_id) == GoalState.EXECUTING
            handle.succeed(Move.Result())

        complete.add_done_callback(transition)
        complete.set_result(None)
        owner.spin_once(0)
        assert server._native.goal_state(native_id) == GoalState.SUCCEEDED
        assert user_calls == []
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_terminal_status_retires_real_client_tracking_without_get_result():
    context = Context(domain_id=226)
    node = context.create_node("status_vector", enable_parameter_services=False,
                               enable_parameter_events=False)
    owner = SingleThreadedExecutor(context)

    def execute(handle):
        handle.succeed(Move.Result())
        return Move.Result()

    ActionServer(node, Move, "/status_vector", execute)
    client = ActionClient(node, Move, "/status_vector")
    owner.add_node(node)
    try:
        future = client.send_goal_async(Move.Goal())
        end = time.monotonic() + 5
        while not future.done() and time.monotonic() < end:
            owner.spin_once(0.01)
        handle = future.result(0)
        assert handle.accepted
        while handle.status != GoalState.SUCCEEDED and time.monotonic() < end:
            owner.spin_once(0.01)
        assert handle.status == GoalState.SUCCEEDED
        assert not client._records and not client._feedback_callbacks
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)
