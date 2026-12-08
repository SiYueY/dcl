"""One-shot cross-Context discovery qualification; no peer warmup or retries.

Run explicitly against an installed SDK. Resource regressions use a separate
established-peer precondition; this probe preserves the startup-wire question.
"""
import asyncio
import time

import pytest
from example_interfaces_dclpy.action import Fibonacci
from std_srvs_dclpy.srv import Trigger

from dclpy import ActionClient, ActionServer, AsyncIOExecutor, Context, GoalState, ResourcePolicy


@pytest.mark.parametrize("channel", ["service", "action"])
def test_first_request_after_graph_availability_completes_without_peer_warmup(channel):
    async def run():
        policy = ResourcePolicy(max_sample_bytes=128, max_control_sample_bytes=64,
                                max_owned_payload_bytes=4096, reserved_control_payload_bytes=1024,
                                total_io_tickets=8, reserved_goal_cancel_tickets=4,
                                reserved_cancel_tickets=1, reserved_cancel_operations=1, max_goal_records=1)
        client_context, server_context = Context(domain_id=162, resource_policy=policy), Context(domain_id=162)
        client_node = client_context.create_node("first_request_client", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_node = server_context.create_node("first_request_server", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_owner, server_owner = AsyncIOExecutor(client_context), AsyncIOExecutor(server_context)
        calls = []
        if channel == "service":
            server_node.create_service(Trigger, "/first_request_service",
                                       lambda request, response: calls.append(True) or response)
            client = client_node.create_client(Trigger, "/first_request_service")
            ready = client.service_is_ready
            send = lambda: client.call_async(Trigger.Request(), operation_timeout_sec=1)
        else:
            def execute_goal(handle):
                calls.append(True)
                result = Fibonacci.Result()
                handle.succeed(result)
                return result

            ActionServer(server_node, Fibonacci, "/first_request_action", execute_goal)
            client = ActionClient(client_node, Fibonacci, "/first_request_action")
            ready = client.server_is_ready
            send = lambda: client.send_goal_async(Fibonacci.Goal(order=1), operation_timeout_sec=1)
        client_owner.add_node(client_node)
        server_owner.add_node(server_node)
        client_owner.start()
        server_owner.start()
        try:
            deadline = time.monotonic() + 5
            while not ready() and time.monotonic() < deadline:
                await asyncio.sleep(0.01)
            assert ready()
            response = await asyncio.wait_for(send(), 3)
            if channel == "action":
                assert response.accepted
                result_response = await asyncio.wait_for(
                    response.get_result_async(operation_timeout_sec=1), 3
                )
                assert result_response.status == int(GoalState.SUCCEEDED)
            assert calls and client_owner._fault is None and server_owner._fault is None
        finally:
            await client_owner.shutdown_async(timeout=5)
            await server_owner.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)

    asyncio.run(run())
