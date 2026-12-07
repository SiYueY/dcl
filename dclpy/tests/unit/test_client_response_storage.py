import asyncio
import time

import pytest

from _peer_setup import peer_barrier
from std_msgs_dclpy.msg import Int8, String
from std_srvs_dclpy.srv import Trigger

from dclpy import _dclpy as native
from dclpy import AsyncIOExecutor, Context, ResourceExhaustedError, ResourcePolicy, SingleThreadedExecutor


async def until(predicate):
    deadline = time.monotonic() + 5
    while not predicate() and time.monotonic() < deadline:
        await asyncio.sleep(0.01)
    assert predicate()


def policy():
    return ResourcePolicy(max_sample_bytes=128, max_control_sample_bytes=64,
                          max_owned_payload_bytes=2048, reserved_control_payload_bytes=1024,
                          total_io_tickets=8, reserved_goal_cancel_tickets=4,
                          reserved_cancel_tickets=1, reserved_cancel_operations=1)


def fill(context, limit):
    result = []
    while limit - context.resource_usage()["owned_payload_bytes"].current >= 33:
        size = min(128, limit - context.resource_usage()["owned_payload_bytes"].current)
        result.append(context._bindings.snapshot(String, String(data="x" * (size - 33))))
    while context.resource_usage()["owned_payload_bytes"].current < limit:
        result.append(context._bindings.snapshot(Int8, Int8(data=1)))
    return result


def test_service_response_uses_send_reservation_when_ordinary_bytes_are_full():
    async def run():
        client_context, server_context = Context(domain_id=152, resource_policy=policy()), Context(domain_id=152)
        client_node = client_context.create_node("response_prepaid_client", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_node = server_context.create_node("response_prepaid_server", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_owner, server_owner = AsyncIOExecutor(client_context), AsyncIOExecutor(server_context)
        entered, release = asyncio.Event(), asyncio.Event()

        async def callback(request, response):
            entered.set()
            await release.wait()
            response.success, response.message = True, "prepaid"
            return response

        server_node.create_service(Trigger, "/response_prepaid", callback)
        client = client_node.create_client(Trigger, "/response_prepaid")
        establish = peer_barrier(client_node, server_node, "/resource_peer_setup")
        client_owner.add_node(client_node)
        server_owner.add_node(server_node)
        client_owner.start()
        server_owner.start()
        fillers = []
        try:
            await establish()
            await until(client.service_is_ready)
            future = client.call_async(Trigger.Request())
            await asyncio.wait_for(entered.wait(), 5)
            await until(lambda: client_context.resource_usage()["io_tickets"].current == 0)
            assert client_context.resource_usage()["owned_payload_bytes"].current == 129 + native._TOMBSTONE_BYTES
            fillers = fill(client_context, 1024)
            assert client_context.resource_usage()["owned_payload_bytes"].current == 1024
            before = client_context.resource_usage()["owned_payload_bytes"].rejects
            release.set()
            await until(future.done)
            result = future.result(0)
            assert result.success and result.message == "prepaid"
            assert client_context.resource_usage()["owned_payload_bytes"].rejects == before
            assert client_context.resource_usage()["pending_operations"].current == 0
            assert client_owner._fault is None
            fillers.clear()
            assert client_context.resource_usage()["owned_payload_bytes"].current == native._TOMBSTONE_BYTES
            assert result.message == "prepaid"  # Terminal user value is independent of pending storage.
        finally:
            release.set()
            fillers.clear()
            await client_owner.shutdown_async(timeout=5)
            await server_owner.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_response_over_sample_limit_fails_original_future_and_closes_only_client():
    async def run():
        client_context, server_context = Context(domain_id=153, resource_policy=policy()), Context(domain_id=153)
        client_node = client_context.create_node("response_oversized_client", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_node = server_context.create_node("response_oversized_server", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_owner, server_owner = AsyncIOExecutor(client_context), AsyncIOExecutor(server_context)
        server_node.create_service(Trigger, "/response_oversized",
                                   lambda request, response: Trigger.Response(success=True, message="x" * 512))
        client = client_node.create_client(Trigger, "/response_oversized")
        establish = peer_barrier(client_node, server_node, "/resource_peer_setup")
        client_owner.add_node(client_node)
        server_owner.add_node(server_node)
        client_owner.start()
        server_owner.start()
        try:
            await establish()
            await until(client.service_is_ready)
            future = client.call_async(Trigger.Request())
            await until(future.done)
            with pytest.raises(ResourceExhaustedError):
                future.result(0)
            await until(lambda: client_context.resource_usage()["owned_payload_bytes"].current == 0)
            assert client_context.resource_usage()["owned_payload_bytes"].drops == 1
            assert client._closing and client_owner._fault is None and server_owner._fault is None
        finally:
            await client_owner.shutdown_async(timeout=5)
            await server_owner.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_response_reservation_failure_rolls_back_request_before_native_send():
    context = Context(domain_id=154, resource_policy=policy())
    node = context.create_node("response_pre_admission", enable_parameter_services=False,
                               enable_parameter_events=False)
    owner = SingleThreadedExecutor(context)
    client = node.create_client(Trigger, "/response_pre_admission")
    owner.add_node(node)
    fillers = fill(context, 900)
    try:
        future = client.call_async(Trigger.Request())
        with pytest.raises(ResourceExhaustedError):
            future.result(0)
        assert not owner._operations and not client._unreconciled
        assert context.resource_usage()["owned_payload_bytes"].current == 900
        assert context.resource_usage()["io_tickets"].current == 0
        assert context.resource_usage()["pending_operations"].current == 0
    finally:
        fillers.clear()
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_response_loan_is_exclusive_and_keeps_prepaid_backing_after_shutdown():
    context = Context(domain_id=155, resource_policy=policy())
    node = context.create_node("response_loan_lifetime", enable_parameter_services=False,
                               enable_parameter_events=False)
    client = node.create_client(Trigger, "/response_loan_lifetime")
    storage = client._native.response_storage()
    loan = storage.try_loan()
    assert loan is not None and storage.try_loan() is None
    assert context.resource_usage()["owned_payload_bytes"].current == 128
    del loan
    loan = storage.try_loan()
    assert loan is not None
    del storage
    context.shutdown(timeout=5)
    assert context.resource_usage()["owned_payload_bytes"].current == 128
    del loan
    assert context.resource_usage()["owned_payload_bytes"].current == 0
