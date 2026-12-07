import asyncio

import pytest
from example_interfaces_dclpy.action import Fibonacci
from std_msgs_dclpy.msg import Int8, String

from _peer_setup import peer_barrier
from dclpy import (ActionClient, ActionServer, AsyncIOExecutor, Context, GoalResponse,
                   ResourceExhaustedError, ResourcePolicy, SingleThreadedExecutor)
from dclpy import _dclpy as native


def test_record_byte_budget_is_aggregate_and_rejects_before_snapshot_or_send():
    policy = ResourcePolicy(max_sample_bytes=128, max_control_sample_bytes=64,
                            max_owned_payload_bytes=1024, reserved_control_payload_bytes=256,
                            total_io_tickets=8, reserved_goal_cancel_tickets=4,
                            reserved_cancel_tickets=1, reserved_cancel_operations=1, max_goal_records=1)
    context = Context(domain_id=169, resource_policy=policy)
    node = context.create_node("goal_record_aggregate_bytes", enable_parameter_services=False,
                               enable_parameter_events=False)
    clients = [ActionClient(node, Fibonacci, "/goal_record_aggregate_absent") for _ in range(3)]
    owner = SingleThreadedExecutor(context)
    owner.add_node(node)
    fillers, futures = [], []
    try:
        futures = [client.send_goal_async(Fibonacci.Goal()) for client in clients[:2]]
        assert context.resource_usage()["goal_records"].current == 2
        target = max(768 - native._CLIENT_GOAL_RECORD_BYTES + 1,
                     context.resource_usage()["owned_payload_bytes"].current)
        while target - context.resource_usage()["owned_payload_bytes"].current >= 33:
            size = min(128, target - context.resource_usage()["owned_payload_bytes"].current)
            fillers.append(context._bindings.snapshot(String, String(data="x" * (size - 33))))
        while context.resource_usage()["owned_payload_bytes"].current < target:
            fillers.append(context._bindings.snapshot(Int8, Int8(data=1)))
        before_operations = len(owner._operations)
        with pytest.raises(ResourceExhaustedError):
            clients[2].send_goal_async(Fibonacci.Goal())
        assert len(owner._operations) == before_operations and not clients[2]._records
        assert context.resource_usage()["owned_payload_bytes"].current == target
        usage = context.resource_usage()["goal_records"]
        assert usage.current == 2 and usage.high_watermark == 3 and usage.rejects == 1
    finally:
        fillers.clear()
        for future in futures:
            future.cancel()
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)
    assert context.resource_usage()["owned_payload_bytes"].current == 0


def test_rejected_user_handle_does_not_keep_internal_goal_record_bytes():
    async def run():
        client_context, server_context = Context(domain_id=170), Context(domain_id=170)
        client_node = client_context.create_node("goal_record_rejected_client", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_node = server_context.create_node("goal_record_rejected_server", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_owner, server_owner = AsyncIOExecutor(client_context), AsyncIOExecutor(server_context)
        ActionServer(server_node, Fibonacci, "/goal_record_rejected", lambda handle: Fibonacci.Result(),
                     goal_callback=lambda goal: GoalResponse.REJECT)
        client = ActionClient(client_node, Fibonacci, "/goal_record_rejected")
        establish = peer_barrier(client_node, server_node, "/goal_record_rejected_setup")
        client_owner.add_node(client_node)
        server_owner.add_node(server_node)
        client_owner.start()
        server_owner.start()
        try:
            await establish()
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal()), 5)
            assert not handle.accepted
            assert client_context.resource_usage()["goal_records"].current == 0
            assert client_context.resource_usage()["owned_payload_bytes"].current == native._TOMBSTONE_BYTES
            assert client_context.resource_usage()["owned_payload_bytes"].high_watermark >= native._CLIENT_GOAL_RECORD_BYTES
            assert not client._records and not client._records._storage
            assert client_owner._fault is None and server_owner._fault is None
        finally:
            await client_owner.shutdown_async(timeout=5)
            await server_owner.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_record_reservation_outlives_shutdown_without_provider_or_entity_pin():
    context = Context(domain_id=171)
    reservation = context._sample_budget.reserve_goal_record()
    assert reservation.bytes == native._CLIENT_GOAL_RECORD_BYTES
    context.shutdown(timeout=5)
    assert context.resource_usage()["owned_payload_bytes"].current == reservation.bytes
    del reservation
    assert context.resource_usage()["owned_payload_bytes"].current == 0


def test_record_publication_memory_error_rolls_back_bytes_and_preserves_retained_traceback():
    context = Context(domain_id=172)
    node = context.create_node("goal_record_publication_failure", enable_parameter_services=False,
                               enable_parameter_events=False)
    owner = SingleThreadedExecutor(context)
    client = ActionClient(node, Fibonacci, "/goal_record_publication_failure")
    owner.add_node(node)

    class RejectStorage(dict):
        def __setitem__(self, key, value):
            value = None  # Model builtin insertion failure without an artificial test-frame owner.
            raise MemoryError("goal record metadata publication")

    client._records._storage = RejectStorage()
    try:
        with pytest.raises(MemoryError, match="metadata publication") as retained:
            client.send_goal_async(Fibonacci.Goal(), feedback_callback=lambda feedback: None)
        assert retained.value.__traceback__ is not None
        assert not client._records and not client._records._storage and not client._feedback_callbacks
        assert context.resource_usage()["owned_payload_bytes"].current == 0
        assert context.resource_usage()["goal_records"].current == 0
        assert context.resource_usage()["goal_records"].high_watermark == 1
        assert not owner._operations
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_record_counter_allocation_failure_preserves_memory_error_without_publishing_storage():
    context = Context(domain_id=173)
    node = context.create_node("goal_record_counter_failure", enable_parameter_services=False,
                               enable_parameter_events=False)
    owner = SingleThreadedExecutor(context)
    client = ActionClient(node, Fibonacci, "/goal_record_counter_failure")
    owner.add_node(node)
    original = context._resource_acquired

    def failed_counter(kind):
        if kind == "goal_records":
            raise MemoryError("goal record counter publication")
        original(kind)

    context._resource_acquired = failed_counter
    try:
        with pytest.raises(MemoryError, match="counter publication") as retained:
            client.send_goal_async(Fibonacci.Goal())
        assert retained.value.__traceback__ is not None
        assert not client._records and not client._records._storage and not owner._operations
        assert context.resource_usage()["owned_payload_bytes"].current == 0
        assert context.resource_usage()["goal_records"].current == 0
    finally:
        context._resource_acquired = original
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)
