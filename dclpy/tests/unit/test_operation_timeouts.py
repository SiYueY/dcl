import asyncio
import time
import uuid

import pytest
from example_interfaces_dclpy.action import Fibonacci
from std_srvs_dclpy.srv import Trigger

from dclpy import (
    ActionClient,
    AsyncIOExecutor,
    Context,
    DclpyTimeoutError,
    SingleThreadedExecutor,
)


def test_zero_service_deadline_prevents_send_and_response_timeout_retires():
    context = Context(domain_id=184)
    node = context.create_node("operation_timeouts", enable_parameter_services=False)
    client = node.create_client(Trigger, "/deadline_service")
    executor = SingleThreadedExecutor(context)
    executor.add_node(node)
    try:
        immediate = client.call_async(Trigger.Request(), operation_timeout_sec=0)
        assert immediate.done()
        with pytest.raises(DclpyTimeoutError):
            immediate.result(0)
        assert not executor._operations
        waiting = client.call_async(Trigger.Request(), operation_timeout_sec=0.01)
        end = time.monotonic() + 2
        while not waiting.done() and time.monotonic() < end:
            executor.spin_once(1)
        assert waiting.done()
        with pytest.raises(DclpyTimeoutError):
            waiting.result(0)
        end = time.monotonic() + 2
        while executor._operations and time.monotonic() < end:
            executor.spin_once(0.01)
        assert not executor._operations
    finally:
        executor.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_zero_action_deadlines_cover_all_request_kinds():
    from dclpy.action import ClientGoalHandle

    context = Context(domain_id=185)
    node = context.create_node("action_deadlines", enable_parameter_services=False)
    client = ActionClient(node, Fibonacci, "/deadline_action")
    executor = SingleThreadedExecutor(context)
    executor.add_node(node)
    try:
        goal = client.send_goal_async(Fibonacci.Goal(), None, None, operation_timeout_sec=0)
        with pytest.raises(DclpyTimeoutError):
            goal.result(0)
        # Public goal handles are normally returned by an accepted goal. These
        # internal handles isolate local timeout admission without a wire peer.
        assert not client._records
        handle = ClientGoalHandle._create(client, uuid.uuid4(), accepted=True)
        for operation in (handle.get_result_async, handle.cancel_goal_async):
            future = operation(operation_timeout_sec=0)
            with pytest.raises(DclpyTimeoutError):
                future.result(0)
        assert not executor._operations
    finally:
        executor.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_async_operation_deadline_progresses_without_response_or_user_work():
    async def run():
        context = Context(domain_id=186)
        node = context.create_node("async_deadline", enable_parameter_services=False)
        client = node.create_client(Trigger, "/absent_deadline_service")
        executor = AsyncIOExecutor(context)
        executor.add_node(node)
        executor.start()
        try:
            future = client.call_async(Trigger.Request(), operation_timeout_sec=0.01)
            with pytest.raises(DclpyTimeoutError):
                await asyncio.wait_for(future, 2)
            assert future.done()
        finally:
            await executor.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())
