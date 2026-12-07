import asyncio
import time
import uuid

import pytest

from _peer_setup import peer_barrier
from example_interfaces_dclpy.action import Fibonacci
from std_msgs_dclpy.msg import Int8, String

from dclpy import _dclpy as native
from dclpy import (ActionClient, ActionServer, AsyncIOExecutor, CancelResponse, Context,
                   GoalResponse, ResourceExhaustedError, ResourcePolicy)


async def until(predicate):
    deadline = time.monotonic() + 5
    while not predicate() and time.monotonic() < deadline:
        await asyncio.sleep(0.01)
    assert predicate()


def policy():
    return ResourcePolicy(max_sample_bytes=128, max_control_sample_bytes=64,
                          max_owned_payload_bytes=4096, reserved_control_payload_bytes=1024,
                          total_io_tickets=8, reserved_goal_cancel_tickets=4,
                          reserved_cancel_tickets=1, reserved_cancel_operations=1, max_goal_records=1)


def fill(context, limit=3072):
    result = []
    while limit - context.resource_usage()["owned_payload_bytes"].current >= 33:
        size = min(128, limit - context.resource_usage()["owned_payload_bytes"].current)
        result.append(context._bindings.snapshot(String, String(data="x" * (size - 33))))
    while context.resource_usage()["owned_payload_bytes"].current < limit:
        result.append(context._bindings.snapshot(Int8, Int8(data=1)))
    return result


@pytest.mark.parametrize("channel", ["goal", "cancel", "result"])
def test_action_response_uses_original_reservation_at_full_ordinary_capacity(channel):
    async def run():
        client_context, server_context = Context(domain_id=157, resource_policy=policy()), Context(domain_id=157)
        client_node = client_context.create_node("action_response_client", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_node = server_context.create_node("action_response_server", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_owner, server_owner = AsyncIOExecutor(client_context), AsyncIOExecutor(server_context)
        entered, release = asyncio.Event(), asyncio.Event()
        fillers, filled = [], []

        def saturate():
            fillers.extend(fill(client_context))
            assert client_context.resource_usage()["owned_payload_bytes"].current == 3072
            filled.append(True)

        def goal(request):
            if channel == "goal":
                saturate()
            return GoalResponse.ACCEPT

        def cancel(handle):
            if channel == "cancel":
                saturate()
            return CancelResponse.ACCEPT

        async def execute(handle):
            entered.set()
            await release.wait()
            if channel == "result":
                saturate()
            handle.succeed(Fibonacci.Result(sequence=[7]))

        server = ActionServer(server_node, Fibonacci, "/action_response_prepaid", execute,
                              goal_callback=goal, cancel_callback=cancel)
        client = ActionClient(client_node, Fibonacci, "/action_response_prepaid")
        establish = peer_barrier(client_node, server_node, "/resource_peer_setup")
        client_owner.add_node(client_node)
        server_owner.add_node(server_node)
        client_owner.start()
        server_owner.start()
        try:
            await establish()
            await until(client.server_is_ready)
            future = client.send_goal_async(Fibonacci.Goal(order=1))
            await until(future.done)
            handle = future.result(0)
            assert handle.accepted
            await asyncio.wait_for(entered.wait(), 5)
            if channel == "goal":
                assert filled
                fillers.clear()
            elif channel == "cancel":
                cancel_future = handle.cancel_goal_async()
                await until(cancel_future.done)
                assert cancel_future.result(0).goals_canceling and filled
                fillers.clear()
            result_future = handle.get_result_async()
            await until(lambda: bool(server._pending_results))
            release.set()
            await until(result_future.done)
            assert result_future.result(0).result.sequence == [7]
            assert filled and client_owner._fault is None and server_owner._fault is None
            assert not client._closing and client_context.resource_usage()["owned_payload_bytes"].rejects == 0
            fillers.clear()
            tombstones = 3 if channel == "cancel" else 2
            await until(lambda: client_context.resource_usage()["owned_payload_bytes"].current ==
                        tombstones * native._TOMBSTONE_BYTES)
        finally:
            release.set()
            fillers.clear()
            await client_owner.shutdown_async(timeout=5)
            await server_owner.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_oversized_action_result_fails_original_future_and_closes_only_client():
    async def run():
        client_context, server_context = Context(domain_id=158, resource_policy=policy()), Context(domain_id=158)
        client_node = client_context.create_node("action_response_drop_client", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_node = server_context.create_node("action_response_drop_server", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_owner, server_owner = AsyncIOExecutor(client_context), AsyncIOExecutor(server_context)
        ActionServer(server_node, Fibonacci, "/action_response_drop",
                     lambda handle: Fibonacci.Result(sequence=list(range(100))))
        client = ActionClient(client_node, Fibonacci, "/action_response_drop")
        establish = peer_barrier(client_node, server_node, "/resource_peer_setup")
        client_owner.add_node(client_node)
        server_owner.add_node(server_node)
        client_owner.start()
        server_owner.start()
        try:
            await establish()
            await until(client.server_is_ready)
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 5)
            future = handle.get_result_async()
            await until(future.done)
            with pytest.raises(ResourceExhaustedError):
                future.result(0)
            assert client._closing and client_context.resource_usage()["owned_payload_bytes"].drops == 1
            assert client_owner._fault is None and server_owner._fault is None
        finally:
            await client_owner.shutdown_async(timeout=5)
            await server_owner.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_cancel_pending_get_result_retires_correlated_operation_and_response_backing():
    async def run():
        context = Context(domain_id=159, resource_policy=ResourcePolicy(
            max_sample_bytes=512, max_control_sample_bytes=64, max_goal_records=1))
        node = context.create_node("action_response_cancel_pending", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        release = asyncio.Event()

        async def execute(handle):
            await release.wait()
            return Fibonacci.Result()

        server = ActionServer(node, Fibonacci, "/action_response_cancel_pending", execute)
        client = ActionClient(node, Fibonacci, "/action_response_cancel_pending")
        owner.add_node(node)
        owner.start()
        try:
            await until(client.server_is_ready)
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 5)
            future = handle.get_result_async()
            await until(lambda: bool(client._pending) and bool(server._pending_results))
            baseline = context.resource_usage()["owned_payload_bytes"].current
            assert future.cancel()
            await until(lambda: not client._pending and not owner._operations)
            assert context.resource_usage()["owned_payload_bytes"].current < baseline - 512
            assert context.resource_usage()["pending_operations"].current == 2  # Cancel attachment slot + original server GetResult.
            release.set()
            await until(lambda: not server._pending_results and not server._protocol)
            assert not client._pending and owner._fault is None
        finally:
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_actual_early_action_channels_hold_distinct_loans_and_kind_specific_candidates():
    async def run():
        client_context, server_context = Context(domain_id=160, resource_policy=policy()), Context(domain_id=160)
        client_node = client_context.create_node("action_early_response_client", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_node = server_context.create_node("action_early_response_server", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_owner, server_owner = AsyncIOExecutor(client_context), AsyncIOExecutor(server_context)
        release = asyncio.Event()

        async def execute(handle):
            await release.wait()
            return Fibonacci.Result()

        ActionServer(server_node, Fibonacci, "/action_early_response", execute)
        client = ActionClient(client_node, Fibonacci, "/action_early_response")
        establish = peer_barrier(client_node, server_node, "/resource_peer_setup")
        client_owner.add_node(client_node)
        server_owner.add_node(server_node)
        original = client_owner._drain_completions
        client_owner.start()
        server_owner.start()
        try:
            await establish()
            await until(client.server_is_ready)
            client_owner._drain_completions = lambda: None
            goal = client.send_goal_async(Fibonacci.Goal(order=1))
            await until(lambda: any(entry.kind == "goal" for entry in client._early.values()))
            cancel = client._cancel_goal_async(uuid.UUID(int=0), None)
            await until(lambda: {entry.kind for entry in client._early.values()} == {"goal", "cancel"})
            for early in client._early.values():
                assert len(early.candidates) == 1 and early.storage is not None
                operation = client_owner._operations[next(iter(early.candidates))]
                assert operation.future._action_operation == early.kind
                assert operation.native_work.response_storage.try_loan() is None
            del early, operation
            metadata_bytes = sum(entry.candidates.bytes for entry in client._early.values())
            record_bytes = sum(reservation.bytes for reservation in client._records._storage.values())
            charged = client_context.resource_usage()["owned_payload_bytes"].current
            assert charged >= 256 and not goal.done() and not cancel.done()
            assert goal.cancel() and cancel.cancel()
            await until(lambda: not client._early and not client._unreconciled)
            assert client_context.resource_usage()["owned_payload_bytes"].current == charged - metadata_bytes - record_bytes
            client_owner._drain_completions = original
            client_owner._wake_control()
            await until(lambda: not client_owner._operations)
            assert client_context.resource_usage()["owned_payload_bytes"].current == 2 * native._TOMBSTONE_BYTES
            assert client_owner._fault is None and server_owner._fault is None
        finally:
            release.set()
            client_owner._drain_completions = original
            client_owner._wake_control()
            await client_owner.shutdown_async(timeout=5)
            await server_owner.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)

    asyncio.run(run())
