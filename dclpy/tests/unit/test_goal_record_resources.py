import asyncio
import struct
import time

import pytest
from example_interfaces_dclpy.action import Fibonacci

from dclpy import (
    ActionClient,
    ActionServer,
    AsyncIOExecutor,
    Context,
    GoalState,
    InvalidArgumentError,
    ResourceExhaustedError,
)
from dclpy import _dclpy as native


def test_record_charges_measured_goal_and_checked_preallocated_transfer_storage():
    context = Context(domain_id=143)
    try:
        node = context.create_node("goal_record_storage", enable_parameter_services=False,
                                   enable_parameter_events=False)
        server = ActionServer(node, Fibonacci, "/goal_record_storage", lambda handle: Fibonacci.Result())
        identifier = native._GoalId()
        first = native._ActionGoalStorage(server._native, Fibonacci.Goal(order=1), identifier, 2)
        second = native._ActionGoalStorage(server._native, Fibonacci.Goal(order=2), identifier, 64)
        assert second.bytes - first.bytes == 62 * 2 * struct.calcsize("P")
        goal_size = context._bindings.measure(Fibonacci.Goal, Fibonacci.Goal())
        assert first.bytes > goal_size
        usage = context.resource_usage()["goal_storage_bytes"]
        assert usage.current == first.bytes + second.bytes
        before = usage.current
        with pytest.raises(InvalidArgumentError):
            native._ActionGoalStorage(server._native, Fibonacci.Goal(), identifier, (1 << (8 * struct.calcsize("P"))) - 1)
        assert context.resource_usage()["goal_storage_bytes"].current == before
        first = second = None
        assert context.resource_usage()["goal_storage_bytes"].current == 0
    finally:
        context.shutdown(timeout=5)


def test_terminal_scratch_overflow_happens_before_fsm_and_original_requests_can_retry():
    async def run():
        context = Context(domain_id=144)
        node = context.create_node("terminal_scratch_limit", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        goals = []
        release = asyncio.Event()

        async def execute(handle):
            goals.append(handle)
            await release.wait()
            return Fibonacci.Result()

        server = ActionServer(node, Fibonacci, "/terminal_scratch_limit", execute)
        client = ActionClient(node, Fibonacci, "/terminal_scratch_limit")
        owner.add_node(node)
        owner.start()
        original = None
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            responses = [handle.get_result_async(), handle.get_result_async()]
            deadline = time.monotonic() + 3
            while (not goals or len(server._pending_results) != 2) and time.monotonic() < deadline:
                await asyncio.sleep(0.01)
            assert goals and len(server._pending_results) == 2
            identifier = goals[0]._identifier
            original = server._goal_storage[identifier]
            server._goal_storage[identifier] = native._ActionGoalStorage(
                server._native, goals[0].request, server._native_goal_id(identifier), 1)
            before = context.resource_usage()["goal_storage_bytes"].current
            with pytest.raises(ResourceExhaustedError) as retained_error:
                goals[0].succeed(Fibonacci.Result(sequence=[97]))
            assert retained_error.value is not None
            assert goals[0]._status == GoalState.EXECUTING
            assert server._results[identifier] is goals[0]._fallback_payload
            assert context.resource_usage()["goal_storage_bytes"].current == before
            assert all(not future.done() for future in responses) and len(server._pending_results) == 2
            server._goal_storage[identifier] = original
            original = None
            goals[0].succeed(Fibonacci.Result(sequence=[101]))
            results = await asyncio.wait_for(asyncio.gather(*responses), 3)
            assert all(result.status == int(GoalState.SUCCEEDED) and result.result.sequence == [101] for result in results)
            assert not server._pending_results and owner._fault is None
        finally:
            if original is not None:
                server._goal_storage[goals[0]._identifier] = original
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)
        assert context.resource_usage()["goal_storage_bytes"].current == 0

    asyncio.run(run())
