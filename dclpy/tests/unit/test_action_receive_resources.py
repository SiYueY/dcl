import asyncio
import time
import uuid

import pytest
from example_interfaces_dclpy.action import Fibonacci

from dclpy import (
    ActionClient,
    ActionServer,
    AsyncIOExecutor,
    Context,
    DclpyTimeoutError,
    ResourcePolicy,
)
from dclpy import _dclpy as native


async def until(predicate):
    deadline = time.monotonic() + 5
    while not predicate() and time.monotonic() < deadline:
        await asyncio.sleep(0.01)
    assert predicate()


def test_goal_byte_backpressure_leaves_cancel_progress_and_wakes_original_untaken_goal():
    async def run():
        policy = ResourcePolicy(max_sample_bytes=512, max_control_sample_bytes=64, max_goal_records=1,
                                max_goal_storage_bytes=1024, max_goal_storage_bytes_per_server=1024,
                                total_io_tickets=8, reserved_goal_cancel_tickets=4,
                                reserved_cancel_tickets=1, reserved_cancel_operations=1)
        server_context, client_context = Context(domain_id=148, resource_policy=policy), Context(domain_id=148)
        server_node = server_context.create_node("goal_receive_capacity", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_node = client_context.create_node("goal_receive_sender", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_owner, client_owner = AsyncIOExecutor(server_context), AsyncIOExecutor(client_context)
        server = ActionServer(server_node, Fibonacci, "/goal_receive_capacity", lambda handle: Fibonacci.Result())
        client = ActionClient(client_node, Fibonacci, "/goal_receive_capacity")
        fillers, admissions = [], []
        original = server._new_work

        def observe(executor, kind):
            work = original(executor, kind)
            if kind == native._ActionServerRequestKind.GOAL:
                admissions.append((work.was_taken, server_context.resource_usage()["goal_storage_bytes"].current))
            return work

        server._new_work = observe
        server_owner.add_node(server_node)
        client_owner.add_node(client_node)
        server_owner.start()
        client_owner.start()
        try:
            response = Fibonacci.Impl.GetResultService.Response()
            response.result = Fibonacci.Result(sequence=[0] * 120)
            assert server_context._bindings.measure(Fibonacci.Impl.GetResultService.Response, response) == 512
            fillers.extend([native._ActionResultPayload(server._native, response),
                            native._ActionResultPayload(server._native, response)])
            await until(client.server_is_ready)
            goal = client.send_goal_async(Fibonacci.Goal(order=1))
            await until(lambda: server._suppressed_requests & native._ACTION_GOAL_REQUEST)
            assert not goal.done() and not server._goals and not admissions
            canceled = await asyncio.wait_for(client._cancel_goal_async(uuid.UUID(int=0), None), 5)
            assert not canceled.goals_canceling and not goal.done() and server_owner._fault is None
            fillers.pop()
            handle = await asyncio.wait_for(goal, 5)
            assert handle.accepted and (False, 1024) in admissions
            result = await asyncio.wait_for(handle.get_result_async(), 5)
            assert result.result.sequence == [] and server_owner._fault is None
        finally:
            fillers.clear()
            await server_owner.shutdown_async(timeout=5)
            await client_owner.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_taken_goal_drop_has_original_protocol_owner_and_next_request_progresses():
    async def run():
        context = Context(domain_id=149)
        node = context.create_node("goal_receive_drop_owner", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        calls, dropped = [], []
        server = ActionServer(node, Fibonacci, "/goal_receive_drop_owner",
                              lambda handle: calls.append(handle.goal_id) or Fibonacci.Result())
        client = ActionClient(node, Fibonacci, "/goal_receive_drop_owner")
        original = server._new_work

        class DropFirst:
            def __init__(self, work):
                self.work = work

            def __getattr__(self, name):
                return getattr(self.work, name)

            def receive(self, native_server, pin):
                request = self.work.receive(native_server, pin)
                if request is not None and not dropped:
                    assert self.work.was_taken
                    assert server._protocol[self.work.ticket] == ("discard", None)
                    dropped.append(self.work.ticket)
                    return None  # Inject only the post-take/no-body disposition.
                return request

        server._new_work = lambda executor, kind: (DropFirst(original(executor, kind))
                                                   if kind == native._ActionServerRequestKind.GOAL
                                                   else original(executor, kind))
        owner.add_node(node)
        owner.start()
        try:
            first = client.send_goal_async(Fibonacci.Goal(order=1), operation_timeout_sec=0.2)
            with pytest.raises(DclpyTimeoutError):
                await asyncio.wait_for(first, 5)
            await until(lambda: not server._protocol and not server._lane_busy)
            assert dropped and not calls and not server._goals and owner._fault is None
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=2)), 5)
            assert handle.accepted
            await asyncio.wait_for(handle.get_result_async(), 5)
            assert calls == [handle.goal_id] and owner._fault is None
        finally:
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_goal_envelope_exact_sample_boundary_uses_fixed_result_admission():
    async def run():
        context = Context(domain_id=150, resource_policy=ResourcePolicy(
            max_sample_bytes=56, max_control_sample_bytes=56, max_goal_records=1))
        node = context.create_node("goal_receive_exact_bound", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)

        def execute(handle):
            handle.succeed(Fibonacci.Result(sequence=[1, 2, 3, 4, 5, 6]))

        ActionServer(node, Fibonacci, "/goal_receive_exact_bound", execute)
        client = ActionClient(node, Fibonacci, "/goal_receive_exact_bound")
        owner.add_node(node)
        owner.start()
        try:
            expected_response = Fibonacci.Impl.GetResultService.Response(
                result=Fibonacci.Result(sequence=[1, 2, 3, 4, 5, 6]))
            assert context._bindings.measure(
                Fibonacci.Impl.GetResultService.Response, expected_response) == 56
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=6)), 5)
            assert handle.accepted
            result = await asyncio.wait_for(handle.get_result_async(), 5)
            assert list(result.result.sequence) == [1, 2, 3, 4, 5, 6]
            assert context.resource_usage()["goal_storage_bytes"].drops == 0
            assert owner._fault is None
        finally:
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())
