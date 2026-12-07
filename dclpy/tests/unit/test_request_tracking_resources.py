import asyncio
import inspect
import time

import pytest
from example_interfaces_dclpy.action import Fibonacci
from std_msgs_dclpy.msg import String
from std_srvs_dclpy.srv import Trigger

from dclpy import (ActionClient, AsyncIOExecutor, Context, ResourceExhaustedError,
                   ResourcePolicy, SingleThreadedExecutor)
import dclpy._tracking as tracking


async def until(predicate):
    deadline = time.monotonic() + 5
    while not predicate() and time.monotonic() < deadline:
        await asyncio.sleep(0.01)
    assert predicate()


def test_tombstones_capture_entity_limit_ttl_and_report_context_aggregate(monkeypatch):
    policy = ResourcePolicy(max_tombstones=2, tombstone_ttl_sec=0.5)
    context = Context(domain_id=163, resource_policy=policy)
    node = context.create_node("tombstone_metrics", enable_parameter_services=False,
                               enable_parameter_events=False)
    first = node.create_client(Trigger, "/tombstone_first")
    second = node.create_client(Trigger, "/tombstone_second")
    now = [100.0]
    monkeypatch.setattr(tracking, "monotonic", lambda: now[0])
    object.__setattr__(policy, "max_tombstones", 99)
    try:
        first._tombstone(1)
        first._tombstone(2)
        second._tombstone(3)
        second._tombstone(4)
        usage = context.resource_usage()["tombstones"]
        assert usage.current == usage.high_watermark == 4
        now[0] = 100.25
        first._tombstone(5)
        assert not first._tombstones.contains_active(1)
        assert first._tombstones.contains_active(2) and first._tombstones.contains_active(5)
        assert context.resource_usage()["tombstones"].drops == 1
        now[0] = 100.6
        assert not first._tombstones.contains_active(2) and first._tombstones.contains_active(5)
        assert not second._tombstones.contains_active(3)
        assert context.resource_usage()["tombstones"].current == 1
        now[0] = 100.8
        assert not first._tombstones.contains_active(5)
        assert context.resource_usage()["tombstones"].current == 0
    finally:
        context.shutdown(timeout=5)
    assert context.resource_usage()["tombstones"].current == 0


def test_goal_records_follow_captured_policy_across_owners_and_cancel_retirement():
    context = Context(domain_id=164, resource_policy=ResourcePolicy(max_goal_records=1))
    nodes = [context.create_node(name, enable_parameter_services=False, enable_parameter_events=False)
             for name in ("goal_tracking_first", "goal_tracking_second")]
    owners = [SingleThreadedExecutor(context), SingleThreadedExecutor(context)]
    clients = [ActionClient(node, Fibonacci, "/goal_tracking_absent") for node in nodes]
    for owner, node in zip(owners, nodes):
        owner.add_node(node)
    try:
        assert "max_goal_records" not in inspect.signature(ActionClient).parameters
        futures = [client.send_goal_async(Fibonacci.Goal()) for client in clients]
        usage = context.resource_usage()["goal_records"]
        assert usage.current == usage.high_watermark == 2
        with pytest.raises(ResourceExhaustedError):
            clients[0].send_goal_async(Fibonacci.Goal())
        assert context.resource_usage()["goal_records"].rejects == 1
        for future in futures:
            assert future.cancel()
        deadline = time.monotonic() + 5
        while context.resource_usage()["goal_records"].current and time.monotonic() < deadline:
            for owner in owners:
                owner.spin_once(0.01)
        assert context.resource_usage()["goal_records"].current == 0
        assert all(not client._records and not client._feedback_callbacks for client in clients)
    finally:
        for owner in owners:
            owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_goal_record_and_snapshot_roll_back_when_response_reservation_rejects_before_send():
    context = Context(domain_id=165, resource_policy=ResourcePolicy(
        max_sample_bytes=128, max_control_sample_bytes=64, max_owned_payload_bytes=512,
        reserved_control_payload_bytes=256, total_io_tickets=8, reserved_goal_cancel_tickets=4,
        reserved_cancel_tickets=1, reserved_cancel_operations=1, max_goal_records=1))
    node = context.create_node("goal_tracking_rollback", enable_parameter_services=False,
                               enable_parameter_events=False)
    owner = SingleThreadedExecutor(context)
    client = ActionClient(node, Fibonacci, "/goal_tracking_rollback")
    owner.add_node(node)
    # Goal record + envelope + tombstone fit; the response max-sample does not.
    # Keep the original 256-byte ordinary capacity to target that exact phase.
    fillers = []
    try:
        assert context.resource_usage()["owned_payload_bytes"].current == 0
        future = client.send_goal_async(Fibonacci.Goal(), feedback_callback=lambda feedback: None)
        with pytest.raises(ResourceExhaustedError):
            future.result(0)
        assert not owner._operations and not client._records and not client._feedback_callbacks
        assert context.resource_usage()["owned_payload_bytes"].current == 0
        assert context.resource_usage()["goal_records"].current == 0
        assert context.resource_usage()["goal_records"].high_watermark == 1
        assert context.resource_usage()["pending_operations"].current == 0
    finally:
        fillers.clear()
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_early_response_limit_is_per_client_with_aggregate_counts_and_original_send_cleanup():
    async def run():
        context = Context(domain_id=166, resource_policy=ResourcePolicy(
            max_early_responses=1, max_sample_bytes=512, max_control_sample_bytes=64))
        client_node = context.create_node("early_tracking_clients", enable_parameter_services=False,
                                          enable_parameter_events=False)
        server_node = context.create_node("early_tracking_server", enable_parameter_services=False,
                                          enable_parameter_events=False)
        client_owner, server_owner = AsyncIOExecutor(context), AsyncIOExecutor(context)
        server_node.create_service(Trigger, "/early_tracking", lambda request, response: response)
        first = client_node.create_client(Trigger, "/early_tracking")
        second = client_node.create_client(Trigger, "/early_tracking")
        client_owner.add_node(client_node)
        server_owner.add_node(server_node)
        original = client_owner._drain_completions
        client_owner._drain_completions = lambda: None
        client_owner.start()
        server_owner.start()
        try:
            await until(first.service_is_ready)
            first_future = first.call_async(Trigger.Request())
            second_future = second.call_async(Trigger.Request())
            await until(lambda: len(first._early) == len(second._early) == 1)
            usage = context.resource_usage()["early_responses"]
            assert usage.current == usage.high_watermark == 2
            exhausted = first.call_async(Trigger.Request())
            await until(lambda: first_future.done() and exhausted.done())
            for future in (first_future, exhausted):
                with pytest.raises(ResourceExhaustedError):
                    future.result(0)
            assert first._closing and not second._closing and not second_future.done()
            usage = context.resource_usage()["early_responses"]
            assert usage.current == 1 and usage.high_watermark == 2 and usage.rejects == 1
            assert context.resource_usage()["owned_payload_bytes"].current > 0
            client_owner._drain_completions = original
            client_owner._wake_control()
            await until(lambda: second_future.done() and not client_owner._operations)
            assert isinstance(second_future.result(0), Trigger.Response)
            assert context.resource_usage()["early_responses"].current == 0
            assert client_owner._fault is None and server_owner._fault is None
        finally:
            client_owner._drain_completions = original
            client_owner._wake_control()
            await client_owner.shutdown_async(timeout=5)
            await server_owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)
        assert all(context.resource_usage()[kind].current == 0 for kind in ("early_responses", "tombstones"))

    asyncio.run(run())
