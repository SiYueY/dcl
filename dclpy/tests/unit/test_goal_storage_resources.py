import asyncio
import gc
import time

import pytest
from example_interfaces_dclpy.action import Fibonacci
from std_msgs_dclpy.msg import Int8, String

from dclpy import (
    ActionClient,
    ActionServer,
    AsyncIOExecutor,
    Context,
    GoalState,
    ResourceExhaustedError,
    ResourcePolicy,
)
from dclpy import _dclpy as native


async def until(predicate):
    deadline = time.monotonic() + 3
    while not predicate() and time.monotonic() < deadline:
        await asyncio.sleep(0.01)
    assert predicate()


def test_result_backing_has_independent_context_and_server_limits():
    response = Fibonacci.Impl.GetResultService.Response()
    context = Context(domain_id=134, resource_policy=ResourcePolicy(
        max_goal_storage_bytes=64, max_goal_storage_bytes_per_server=32))
    payloads = []
    try:
        node = context.create_node("goal_storage_limits", enable_parameter_services=False,
                                   enable_parameter_events=False)
        servers = [ActionServer(node, Fibonacci, f"/goal_storage_limit_{index}", lambda handle: Fibonacci.Result())
                   for index in range(3)]
        size = context._bindings.measure(Fibonacci.Impl.GetResultService.Response, response)
        assert size == 32  # Provider fixed envelope plus empty vector backing.
        payloads.append(native._ActionResultPayload(servers[0]._native, response))
        assert context.resource_usage()["goal_storage_bytes"].current == size
        assert context.resource_usage()["owned_payload_bytes"].current == 0
        with pytest.raises(ResourceExhaustedError):
            native._ActionResultPayload(servers[0]._native, response)
        payloads.append(native._ActionResultPayload(servers[1]._native, response))
        with pytest.raises(ResourceExhaustedError):
            native._ActionResultPayload(servers[2]._native, response)
        usage = context.resource_usage()["goal_storage_bytes"]
        assert usage.current == usage.high_watermark == 2 * size and usage.rejects == 2
        payloads.pop(0)
        gc.collect()
        payloads.append(native._ActionResultPayload(servers[2]._native, response))
        assert context.resource_usage()["goal_storage_bytes"].current == 2 * size
    finally:
        payloads.clear()
        context.shutdown(timeout=5)
    assert context.resource_usage()["goal_storage_bytes"].current == 0


def test_terminal_storage_failure_keeps_executing_goal_and_prepared_fallback():
    async def run():
        context = Context(domain_id=135, resource_policy=ResourcePolicy(
            max_goal_storage_bytes=1024, max_goal_storage_bytes_per_server=512,
            max_sample_bytes=512, max_control_sample_bytes=64, max_goal_records=1,
            total_io_tickets=8, reserved_goal_cancel_tickets=4,
            reserved_cancel_tickets=1, reserved_cancel_operations=1))
        node = context.create_node("goal_terminal_storage", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        goals = []
        release = asyncio.Event()

        async def execute(handle):
            goals.append(handle)
            await release.wait()
            return Fibonacci.Result()

        server = ActionServer(node, Fibonacci, "/goal_terminal_storage", execute)
        client = ActionClient(node, Fibonacci, "/goal_terminal_storage")
        owner.add_node(node)
        owner.start()
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            await until(lambda: goals)
            before = context.resource_usage()["goal_storage_bytes"].current
            record_bytes = server._goal_storage[goals[0]._identifier].bytes
            assert before == record_bytes + 32
            with pytest.raises(ResourceExhaustedError):
                goals[0].succeed(Fibonacci.Result(sequence=list(range(100))))
            assert goals[0]._status == GoalState.EXECUTING
            assert server._results[goals[0]._identifier] is goals[0]._fallback_payload
            assert context.resource_usage()["goal_storage_bytes"].current == before
            goals[0].abort(Fibonacci.Result())
            assert goals[0]._status == GoalState.ABORTED
            assert context.resource_usage()["goal_storage_bytes"].current == record_bytes + 64
            release.set()
            await until(lambda: goals[0]._fallback_payload is None)
            assert context.resource_usage()["goal_storage_bytes"].current == record_bytes + 32
            result = await asyncio.wait_for(handle.get_result_async(), 3)
            assert result.status == int(GoalState.ABORTED) and result.result.sequence == []
            assert owner._fault is None
        finally:
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)
        assert context.resource_usage()["goal_storage_bytes"].current == 0

    asyncio.run(run())


def test_pending_result_delivery_uses_cache_backing_when_ordinary_payload_pool_is_full():
    async def run():
        policy = ResourcePolicy(max_sample_bytes=4096, max_owned_payload_bytes=8192,
                                reserved_control_payload_bytes=2048, max_control_sample_bytes=64,
                                reserved_cancel_tickets=1, reserved_cancel_operations=1, max_goal_records=1)
        context = Context(domain_id=136, resource_policy=policy)
        node = context.create_node("goal_delivery_storage", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        release = asyncio.Event()
        goals, fillers = [], []

        async def execute(handle):
            goals.append(handle)
            await release.wait()
            return Fibonacci.Result()

        server = ActionServer(node, Fibonacci, "/goal_delivery_storage", execute)
        client = ActionClient(node, Fibonacci, "/goal_delivery_storage")
        owner.add_node(node)
        owner.start()
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            await until(lambda: goals)
            result = handle.get_result_async()
            await until(lambda: server._pending_results and server._status_inflight_ticket is None)
            record_bytes = sum(reservation.bytes for reservation in client._records._storage.values())
            limit = policy.max_owned_payload_bytes - policy.reserved_control_payload_bytes + policy.max_control_sample_bytes
            while limit - context.resource_usage()["owned_payload_bytes"].current >= 33:
                size = min(policy.max_sample_bytes, limit - context.resource_usage()["owned_payload_bytes"].current)
                fillers.append(context._bindings.snapshot(String, String(data="x" * (size - 33))))
            while context.resource_usage()["owned_payload_bytes"].current < limit:
                fillers.append(context._bindings.snapshot(Int8, Int8(data=1)))
            with pytest.raises(ResourceExhaustedError):
                context._bindings.snapshot(Int8, Int8(data=1))
            goals[0].succeed(Fibonacci.Result(sequence=[67]))
            response = await asyncio.wait_for(result, 3)
            assert response.status == int(GoalState.SUCCEEDED) and response.result.sequence == [67]
            request_size = context._bindings.measure(Fibonacci.Impl.GetResultService.Request,
                                                     Fibonacci.Impl.GetResultService.Request())
            # Completion retires the original outgoing GetResult snapshot and
            # its send-time response backing and terminal Client Goal record.
            # No new result clone is admitted.
            await until(lambda: context.resource_usage()["owned_payload_bytes"].current ==
                        limit - request_size - policy.max_sample_bytes - record_bytes)
            assert not server._pending_results and owner._fault is None
        finally:
            fillers.clear()
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)
        assert context.resource_usage()["goal_storage_bytes"].current == 0

    asyncio.run(run())


def test_expiry_cannot_refund_result_backing_before_delivery_completion_ack():
    async def run():
        context = Context(domain_id=137)
        node = context.create_node("goal_delivery_last_reference", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        goals = []
        release = asyncio.Event()

        async def execute(handle):
            goals.append(handle)
            await release.wait()
            return Fibonacci.Result()

        server = ActionServer(node, Fibonacci, "/goal_delivery_last_reference", execute, result_timeout_sec=0.15)
        client = ActionClient(node, Fibonacci, "/goal_delivery_last_reference")
        owner.add_node(node)
        owner.start()
        drain = owner._drain_completions
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            await until(lambda: goals)
            result = handle.get_result_async()
            await until(lambda: server._pending_results and server._status_inflight_ticket is None)
            # Leave real worker completions durable in the existing mailbox.
            owner._drain_completions = lambda: None
            goals[0].succeed(Fibonacci.Result(sequence=[71]))
            release.set()
            response = await asyncio.wait_for(result, 3)
            assert response.status == int(GoalState.SUCCEEDED) and response.result.sequence == [71]
            await until(lambda: goals[0]._fallback_payload is None and not server._results)
            assert not server._goals
            assert owner._dispatcher.peek(owner._port) is not None
            expected = context._bindings.measure(Fibonacci.Impl.GetResultService.Response, response)
            assert context.resource_usage()["goal_storage_bytes"].current == expected
            owner._drain_completions = drain
            owner._wake_control()
            await until(lambda: context.resource_usage()["goal_storage_bytes"].current == 0)
            assert owner._fault is None
        finally:
            owner._drain_completions = drain
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_goal_is_rejected_before_callback_when_fallback_storage_cannot_be_reserved():
    async def run():
        context = Context(domain_id=138, resource_policy=ResourcePolicy(
            max_goal_storage_bytes=300, max_goal_storage_bytes_per_server=300,
            max_sample_bytes=128, max_control_sample_bytes=64, max_goal_records=1,
            total_io_tickets=8, reserved_goal_cancel_tickets=4,
            reserved_cancel_tickets=1, reserved_cancel_operations=1))
        node = context.create_node("goal_fallback_limit", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        called = []
        server = ActionServer(node, Fibonacci, "/goal_fallback_limit", lambda handle: called.append(handle),
                              goal_callback=lambda goal: called.append(goal))
        probe = native._ActionGoalStorage(server._native, Fibonacci.Goal(), native._GoalId(), 8)
        request_size = context._bindings.measure(Fibonacci.Impl.SendGoalService.Request,
                                                 Fibonacci.Impl.SendGoalService.Request())
        assert probe.bytes + request_size <= 300 < probe.bytes + request_size + 32
        probe = None
        client = ActionClient(node, Fibonacci, "/goal_fallback_limit")
        owner.add_node(node)
        owner.start()
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            assert not handle.accepted and not called and not server._goals
            await until(lambda: not server._lane_busy and not server._protocol)
            usage = context.resource_usage()["goal_storage_bytes"]
            assert usage.current == 0 and usage.rejects == 1 and owner._fault is None
        finally:
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_unknown_result_uses_transient_storage_when_server_goal_cache_is_full():
    import uuid

    async def run():
        context = Context(domain_id=139, resource_policy=ResourcePolicy(
            max_goal_storage_bytes=1024, max_goal_storage_bytes_per_server=1024,
            max_sample_bytes=512, max_control_sample_bytes=64, max_goal_records=1,
            total_io_tickets=8, reserved_goal_cancel_tickets=4,
            reserved_cancel_tickets=1, reserved_cancel_operations=1))
        node = context.create_node("unknown_result_storage", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        entered, release = asyncio.Event(), asyncio.Event()
        fillers = []

        async def execute(handle):
            entered.set()
            await release.wait()
            return Fibonacci.Result()

        server = ActionServer(node, Fibonacci, "/unknown_result_storage", execute)
        client = ActionClient(node, Fibonacci, "/unknown_result_storage")
        owner.add_node(node)
        owner.start()
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            assert handle.accepted
            await asyncio.wait_for(entered.wait(), 3)
            while context.resource_usage()["goal_storage_bytes"].current < 1024:
                remaining = 1024 - context.resource_usage()["goal_storage_bytes"].current
                size = min(512, remaining)
                filler = Fibonacci.Impl.GetResultService.Response()
                filler.result = Fibonacci.Result(sequence=[0] * ((size - 32) // 4))
                assert context._bindings.measure(Fibonacci.Impl.GetResultService.Response, filler) == size
                fillers.append(native._ActionResultPayload(server._native, filler))
            assert context.resource_usage()["goal_storage_bytes"].current == 1024
            response = await asyncio.wait_for(client._get_result_async(uuid.uuid4(), None), 3)
            assert response.status == int(GoalState.UNKNOWN) and response.result.sequence == []
            assert context.resource_usage()["goal_storage_bytes"].current == 1024 and owner._fault is None
        finally:
            fillers.clear()
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())
