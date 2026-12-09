import asyncio
import threading
import time

import pytest
from rcl_interfaces_dclpy.srv import ListParameters
from std_msgs_dclpy.msg import Int8, String

from dclpy import (
    AsyncIOExecutor,
    Context,
    DclpyTimeoutError,
    ResourcePolicy,
    SingleThreadedExecutor,
)
from dclpy.executors import ExecutorState


async def until(predicate):
    deadline = time.monotonic() + 5
    while not predicate() and time.monotonic() < deadline:
        await asyncio.sleep(0.01)
    assert predicate()


def server_policy():
    return ResourcePolicy(max_sample_bytes=128, max_control_sample_bytes=64,
                          max_owned_payload_bytes=8192, reserved_control_payload_bytes=2048)


def test_service_receive_reserves_before_take_then_shrinks_and_holds_actual_request():
    async def run():
        server_context = Context(domain_id=145, resource_policy=server_policy())
        client_context = Context(domain_id=145)
        server_node = server_context.create_node("receive_bounded", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_node = client_context.create_node("receive_sender", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_owner, client_owner = AsyncIOExecutor(server_context), AsyncIOExecutor(client_context)
        entered, release = asyncio.Event(), asyncio.Event()
        calls = []

        async def callback(request, response):
            calls.append(request.depth)
            entered.set()
            await release.wait()
            return response

        server_node.create_service(ListParameters, "/bounded_service_receive", callback)
        client = client_node.create_client(ListParameters, "/bounded_service_receive")
        server_owner.add_node(server_node)
        client_owner.add_node(client_node)
        server_owner.start()
        client_owner.start()
        try:
            await until(client.service_is_ready)
            request = ListParameters.Request(depth=1)
            expected = server_context._bindings.measure(ListParameters.Request, request)
            future = client.call_async(request)
            await asyncio.wait_for(entered.wait(), 5)
            usage = server_context.resource_usage()["owned_payload_bytes"]
            assert usage.current == expected and usage.high_watermark >= 128
            release.set()
            await asyncio.wait_for(future, 5)
            await until(lambda: server_context.resource_usage()["owned_payload_bytes"].current == 0)
            assert calls == [1] and server_owner._fault is None
        finally:
            release.set()
            await server_owner.shutdown_async(timeout=5)
            await client_owner.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_oversized_service_receive_discards_original_request_and_next_request_progresses():
    async def run():
        server_context = Context(domain_id=146, resource_policy=server_policy())
        client_context = Context(domain_id=146)
        server_node = server_context.create_node("receive_drop", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_node = client_context.create_node("receive_drop_sender", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_owner, client_owner = AsyncIOExecutor(server_context), AsyncIOExecutor(client_context)
        calls = []
        server_node.create_service(ListParameters, "/oversized_service_receive",
                                   lambda request, response: calls.append(request.depth) or response)
        client = client_node.create_client(ListParameters, "/oversized_service_receive")
        server_owner.add_node(server_node)
        client_owner.add_node(client_node)
        server_owner.start()
        client_owner.start()
        try:
            await until(client.service_is_ready)
            oversized = client.call_async(ListParameters.Request(prefixes=["x" * 200], depth=1),
                                          operation_timeout_sec=0.3)
            with pytest.raises(DclpyTimeoutError):
                await asyncio.wait_for(oversized, 5)
            await until(lambda: server_context.resource_usage()["io_tickets"].current == 0)
            assert not calls and server_owner._fault is None
            assert server_context.resource_usage()["owned_payload_bytes"].drops == 1
            await asyncio.wait_for(client.call_async(ListParameters.Request(depth=2)), 5)
            assert calls == [2] and server_owner._fault is None
        finally:
            await server_owner.shutdown_async(timeout=5)
            await client_owner.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_sync_service_backpressure_wakes_indefinite_wait_when_receive_bytes_return():
    async def run():
        server_context = Context(domain_id=147, resource_policy=server_policy())
        client_context = Context(domain_id=147)
        server_node = server_context.create_node("receive_wake", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_node = client_context.create_node("receive_wake_sender", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_owner, client_owner = SingleThreadedExecutor(server_context), AsyncIOExecutor(client_context)
        calls, failures, fillers = [], [], []
        service = server_node.create_service(ListParameters, "/wake_service_receive",
                                             lambda request, response: calls.append(request.depth) or response)
        client = client_node.create_client(ListParameters, "/wake_service_receive")
        limit = 8192 - 2048
        while limit - server_context.resource_usage()["owned_payload_bytes"].current >= 33:
            size = min(128, limit - server_context.resource_usage()["owned_payload_bytes"].current)
            fillers.append(server_context._bindings.snapshot(String, String(data="x" * (size - 33))))
        while server_context.resource_usage()["owned_payload_bytes"].current < limit:
            fillers.append(server_context._bindings.snapshot(Int8, Int8(data=1)))
        server_owner.add_node(server_node)
        client_owner.add_node(client_node)
        client_owner.start()

        def spin():
            try:
                while server_owner.state is not ExecutorState.STOPPED:
                    server_owner.spin_once()  # Infinite wait, no polling deadline.
            except BaseException as error:  # noqa: BLE001 - Surface every owner-thread failure.
                failures.append(error)

        worker = threading.Thread(target=spin)
        worker.start()
        try:
            await until(client.service_is_ready)
            future = client.call_async(ListParameters.Request(depth=3))
            await until(lambda: server_owner._records[service].registration is None)
            assert not calls and not future.done()
            await asyncio.sleep(0.15)
            assert server_owner._records[service].registration is None and not failures
            fillers.clear()  # Native quota wake must unblock the infinite wait.
            await asyncio.wait_for(future, 5)
            assert calls == [3] and not failures and server_owner._fault is None
        finally:
            fillers.clear()
            server_owner.request_shutdown()
            worker.join(5)
            assert not worker.is_alive(), "Service owner did not wake/retire"
            assert not failures
            await client_owner.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)

    asyncio.run(run())
