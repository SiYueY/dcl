"""Run against the separately built/installed resource_probe test Provider."""
import asyncio
import time

import pytest
from dcl_resource_probe_dclpy.action import ByteGoal

from dclpy import (
    ActionClient,
    ActionServer,
    AsyncIOExecutor,
    Context,
    DclpyTimeoutError,
    ResourcePolicy,
)


def test_dynamic_goal_over_limit_discards_original_request_and_recovers():
    async def until(predicate):
        deadline = time.monotonic() + 5
        while not predicate() and time.monotonic() < deadline:
            await asyncio.sleep(0.01)
        assert predicate()

    async def run():
        server_context = Context(domain_id=151, resource_policy=ResourcePolicy(
            max_sample_bytes=128, max_control_sample_bytes=64, max_goal_records=1))
        client_context = Context(domain_id=151)
        server_node = server_context.create_node("dynamic_goal_receive", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_node = client_context.create_node("dynamic_goal_sender", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_owner, client_owner = AsyncIOExecutor(server_context), AsyncIOExecutor(client_context)
        calls = []

        def execute(handle):
            calls.append(handle.request.data)
            handle.succeed(ByteGoal.Result(value=107))

        server = ActionServer(server_node, ByteGoal, "/dynamic_goal_receive", execute)
        client = ActionClient(client_node, ByteGoal, "/dynamic_goal_receive")
        server_owner.add_node(server_node)
        client_owner.add_node(client_node)
        server_owner.start()
        client_owner.start()
        try:
            await until(client.server_is_ready)
            large = client.send_goal_async(ByteGoal.Goal(data="x" * 512), operation_timeout_sec=0.3)
            with pytest.raises(DclpyTimeoutError):
                await asyncio.wait_for(large, 5)
            await until(lambda: not server._protocol and not server._lane_busy)
            usage = server_context.resource_usage()["goal_storage_bytes"]
            assert usage.drops == 1 and usage.current == 0
            assert not calls and not server._goals and not server._native.status_snapshot()
            assert server_owner._fault is None
            handle = await asyncio.wait_for(client.send_goal_async(ByteGoal.Goal(data="ok")), 5)
            assert handle.accepted
            result = await asyncio.wait_for(handle.get_result_async(), 5)
            assert result.result.value == 107 and calls == ["ok"]
            assert server_context.resource_usage()["goal_storage_bytes"].drops == 1
            assert server_owner._fault is None
        finally:
            await server_owner.shutdown_async(timeout=5)
            await client_owner.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)

    asyncio.run(run())
