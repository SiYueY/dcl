import asyncio
import time

import pytest
from example_interfaces_dclpy.action import Fibonacci
from std_msgs_dclpy.msg import String

from dclpy import (
    ActionServer,
    AsyncIOExecutor,
    Context,
    ResourceExhaustedError,
    ResourcePolicy,
)
from dclpy import _dclpy as native


async def until(predicate):
    deadline = time.monotonic() + 3
    while not predicate() and time.monotonic() < deadline:
        await asyncio.sleep(0.01)
    assert predicate()


def test_status_capacity_release_retries_latest_revision_without_another_state_change():
    async def run():
        policy = ResourcePolicy(total_io_tickets=8, reserved_goal_cancel_tickets=4,
                                reserved_cancel_tickets=1, reserved_cancel_operations=1)
        context = Context(domain_id=223, resource_policy=policy)
        node = context.create_node("status_capacity", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        server = ActionServer(node, Fibonacci, "/status_capacity", lambda handle: Fibonacci.Result())
        owner.add_node(node)
        owner.start()
        owner._ensure_route()
        completion = native._Completion()
        completion.kind = native._JobKind.STATUS
        baseline_tickets = owner._dispatcher.outstanding(owner._port)
        baseline_bytes = context.resource_usage()["owned_payload_bytes"].current
        tickets = [owner._dispatcher.reserve(owner._port, completion, False) for _ in range(4)]
        try:
            for _ in range(20):
                server._publish_status()
            assert server._status_revision == 20 and server._status_retry_capacity
            assert server._status_inflight_ticket is None and server._status_work_pin is not None
            assert not server._native.quiescent()
            assert context.resource_usage()["owned_payload_bytes"].current == baseline_bytes
            assert owner._dispatcher.outstanding(owner._port) == baseline_tickets + 4
            # Status cannot consume the Goal/Cancel ticket/operation reserve.
            goal = native._Completion()
            goal.kind = native._JobKind.GOAL_RESPONSE
            goal_ticket = owner._dispatcher.reserve(owner._port, goal, True)
            cancel = native._Completion()
            cancel.kind = native._JobKind.CANCEL_RESPONSE
            cancel_ticket = owner._dispatcher.reserve(owner._port, cancel, True)
            owner._dispatcher.abandon(cancel_ticket)
            owner._dispatcher.abandon(goal_ticket)
            owner._dispatcher.abandon(tickets.pop())
            await until(lambda: not server._status_retry_capacity and server._status_inflight_ticket is None)
            assert server._status_inflight_revision == 20 and server._status_work_pin is None
            assert owner._dispatcher.outstanding(owner._port) == baseline_tickets + len(tickets)
            assert owner._fault is None
        finally:
            for ticket in tickets:
                owner._dispatcher.abandon(ticket)
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


@pytest.mark.parametrize("scope", ["entity", "executor", "context"])
def test_status_waiting_for_capacity_releases_cleanup_pin_on_close(scope):
    async def run():
        context = Context(domain_id=224, resource_policy=ResourcePolicy(
            total_io_tickets=8, reserved_goal_cancel_tickets=4,
            reserved_cancel_tickets=1, reserved_cancel_operations=1,
        ))
        node = context.create_node("status_abandon", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        server = ActionServer(node, Fibonacci, "/status_abandon", lambda handle: Fibonacci.Result())
        owner.add_node(node)
        owner.start()
        owner._ensure_route()
        completion = native._Completion()
        completion.kind = native._JobKind.STATUS
        tickets = [owner._dispatcher.reserve(owner._port, completion, False) for _ in range(4)]
        try:
            server._publish_status()
            assert server._status_retry_capacity and server._status_work_pin is not None
            assert not server._native.quiescent()
            if scope == "entity":
                server.close()
            elif scope == "executor":
                owner.request_shutdown()
            else:
                context.request_shutdown()
            for ticket in tickets:
                owner._dispatcher.abandon(ticket)
            tickets.clear()
            if scope == "entity":
                await until(lambda: server.wait_closed(0))
            elif scope == "executor":
                await owner.shutdown_async(timeout=5)
                assert server._native.quiescent()
            else:
                await context.shutdown_async(timeout=5)
            assert not server._status_retry_capacity and server._status_work_pin is None
            assert owner._fault is None
        finally:
            for ticket in tickets:
                owner._dispatcher.abandon(ticket)
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_status_owned_storage_release_retries_without_using_control_reserve():
    async def run():
        policy = ResourcePolicy(
            total_io_tickets=4, reserved_goal_cancel_tickets=2,
            reserved_cancel_tickets=1, reserved_cancel_operations=1,
            reserved_control_operations=2, max_pending_operations=8,
            max_pending_operations_per_entity=4, max_sample_bytes=64,
            max_owned_payload_bytes=256, reserved_control_payload_bytes=128,
            max_control_sample_bytes=64, max_goal_records=1, max_goal_storage_bytes=128,
            max_goal_storage_bytes_per_server=64,
        )
        context = Context(domain_id=225, resource_policy=policy)
        node = context.create_node("status_control_bytes", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        server = ActionServer(node, Fibonacci, "/status_control_bytes", lambda handle: Fibonacci.Result())
        owner.add_node(node)
        owner.start()
        baseline_bytes = context.resource_usage()["owned_payload_bytes"].current
        first = context._bindings.snapshot(String, String(data="x" * 31))
        second = first.clone()
        try:
            with pytest.raises(ResourceExhaustedError):
                first.clone()
            assert context.resource_usage()["owned_payload_bytes"].current == baseline_bytes + 128
            server._publish_status()
            assert server._status_retry_capacity and server._status_work_pin is not None
            assert server._status_inflight_ticket is None
            assert context.resource_usage()["owned_payload_bytes"].current == baseline_bytes + 128
            first = None
            await until(lambda: not server._status_retry_capacity and server._status_inflight_ticket is None)
            assert context.resource_usage()["owned_payload_bytes"].current == baseline_bytes + 64
            assert context.resource_usage()["owned_payload_bytes"].high_watermark == baseline_bytes + 128
            assert owner._fault is None
        finally:
            del first, second
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())
