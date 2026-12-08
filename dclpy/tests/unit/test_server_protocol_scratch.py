"""Regression tests for ActionServer protocol construction scratch prepayment (DI-R06ap)."""
from __future__ import annotations

import asyncio
import time
import uuid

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


async def until(predicate, timeout: float = 5.0) -> None:
    deadline = time.monotonic() + timeout
    while not predicate() and time.monotonic() < deadline:
        await asyncio.sleep(0.01)
    assert predicate()


def test_feedback_envelope_prepayment_rejects_oversized_and_mutated_safely():
    async def run():
        policy = ResourcePolicy(
            max_sample_bytes=96,
            max_control_sample_bytes=64,
            max_owned_payload_bytes=4096,
            reserved_control_payload_bytes=2048,
            max_goal_records=1,
        )
        ctx = Context(domain_id=171, resource_policy=policy)
        node = ctx.create_node("srv_fb_scratch", enable_parameter_services=False,
                               enable_parameter_events=False)
        owner = AsyncIOExecutor(ctx)
        goals = []
        received_fb = []
        release = asyncio.Event()

        async def execute(handle):
            goals.append(handle)
            await release.wait()
            handle.succeed(Fibonacci.Result(sequence=[1]))
            return Fibonacci.Result(sequence=[1])

        server = ActionServer(node, Fibonacci, "/srv_fb_scratch", execute)
        client = ActionClient(node, Fibonacci, "/srv_fb_scratch")
        owner.add_node(node)
        owner.start()
        try:
            await until(client.server_is_ready)
            gh = await asyncio.wait_for(
                client.send_goal_async(
                    Fibonacci.Goal(order=2),
                    feedback_callback=lambda fb: received_fb.append(list(fb.feedback.sequence)),
                ),
                5.0,
            )
            assert gh.accepted
            await until(lambda: bool(goals))

            # Oversized feedback (> 96 bytes envelope) must fail before publishing and leak zero bytes.
            before_bytes = ctx.resource_usage()["owned_payload_bytes"].current
            with pytest.raises(ResourceExhaustedError):
                goals[0].publish_feedback(Fibonacci.Feedback(sequence=list(range(30))))
            assert ctx.resource_usage()["owned_payload_bytes"].current == before_bytes
            assert received_fb == []

            # Small feedback succeeds and delivers intact even if caller mutates original afterward.
            fb = Fibonacci.Feedback(sequence=[1, 1, 2])
            goals[0].publish_feedback(fb)
            fb.sequence = [99, 99, 99]
            await until(lambda: len(received_fb) == 1)
            assert received_fb == [[1, 1, 2]]
            release.set()
            res = await asyncio.wait_for(gh.get_result_async(), 5.0)
            assert res.status == int(GoalState.SUCCEEDED)
        finally:
            release.set()
            await owner.shutdown_async(timeout=5.0)
            await ctx.shutdown_async(timeout=5.0)
        assert ctx.resource_usage()["owned_payload_bytes"].current == 0
        assert ctx.resource_usage()["goal_storage_bytes"].current == 0

    asyncio.run(run())


def test_status_publication_prepayment_blocks_envelope_allocation_when_ordinary_full():
    async def run():
        policy = ResourcePolicy(
            total_io_tickets=4,
            reserved_goal_cancel_tickets=2,
            reserved_cancel_tickets=1,
            reserved_cancel_operations=1,
            reserved_control_operations=2,
            max_pending_operations=8,
            max_pending_operations_per_entity=4,
            max_sample_bytes=64,
            max_owned_payload_bytes=256,
            reserved_control_payload_bytes=128,
            max_control_sample_bytes=64,
            max_goal_records=1,
            max_goal_storage_bytes=128,
            max_goal_storage_bytes_per_server=64,
        )
        ctx = Context(domain_id=172, resource_policy=policy)
        node = ctx.create_node("srv_status_scratch", enable_parameter_services=False,
                               enable_parameter_events=False)
        owner = AsyncIOExecutor(ctx)
        server = ActionServer(node, Fibonacci, "/srv_status_scratch", lambda h: Fibonacci.Result())
        owner.add_node(node)
        owner.start()
        first = ctx._bindings.snapshot(String, String(data="x" * 31))
        second = first.clone()
        try:
            # Ordinary pool is now 128/128 full; _publish_status must fail before calling status_snapshot_with_work.
            before_rejects = ctx.resource_usage()["owned_payload_bytes"].rejects
            server._publish_status()
            assert server._status_retry_capacity
            assert ctx.resource_usage()["owned_payload_bytes"].rejects == before_rejects + 1
            first = None
            await until(lambda: not server._status_retry_capacity and server._status_inflight_ticket is None)
            assert owner._fault is None
        finally:
            del first, second
            await owner.shutdown_async(timeout=5.0)
            await ctx.shutdown_async(timeout=5.0)
        assert ctx.resource_usage()["owned_payload_bytes"].current == 0

    asyncio.run(run())


def test_result_payload_scratch_and_unknown_result_prepayment():
    async def run():
        policy = ResourcePolicy(
            total_io_tickets=16,
            reserved_goal_cancel_tickets=8,
            reserved_cancel_tickets=2,
            reserved_cancel_operations=2,
            reserved_control_operations=8,
            max_sample_bytes=96,
            max_control_sample_bytes=64,
            max_owned_payload_bytes=4096,
            reserved_control_payload_bytes=2048,
            max_goal_records=1,
            max_goal_storage_bytes=1024,
            max_goal_storage_bytes_per_server=1024,
        )
        ctx = Context(domain_id=173, resource_policy=policy)
        node = ctx.create_node("srv_res_scratch", enable_parameter_services=False,
                               enable_parameter_events=False)
        owner = AsyncIOExecutor(ctx)
        goals = []
        release = asyncio.Event()

        async def execute(handle):
            goals.append(handle)
            await release.wait()
            return Fibonacci.Result()

        server = ActionServer(node, Fibonacci, "/srv_res_scratch", execute)
        client = ActionClient(node, Fibonacci, "/srv_res_scratch")
        owner.add_node(node)
        owner.start()
        try:
            await until(client.server_is_ready)
            # Unknown goal result uses ordinary sample prepayment and returns UNKNOWN cleanly.
            unknown_resp = await asyncio.wait_for(
                client._get_result_async(uuid.uuid4(), None), 5.0
            )
            assert unknown_resp.status == int(GoalState.UNKNOWN)

            gh = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 5.0)
            assert gh.accepted
            await until(lambda: bool(goals))

            # Oversized Result (> max_sample_bytes=96) is rejected before _ActionResultPayload without touching owned_payload_bytes.
            owned_before = ctx.resource_usage()["owned_payload_bytes"].current
            goal_before = ctx.resource_usage()["goal_storage_bytes"].current
            with pytest.raises(ResourceExhaustedError):
                goals[0].succeed(Fibonacci.Result(sequence=list(range(30))))
            assert ctx.resource_usage()["owned_payload_bytes"].current == owned_before
            assert ctx.resource_usage()["goal_storage_bytes"].current == goal_before
            assert goals[0]._status == GoalState.EXECUTING

            # Valid Result succeeds cleanly and releases scratch immediately.
            goals[0].succeed(Fibonacci.Result(sequence=[0, 1]))
            release.set()
            res = await asyncio.wait_for(gh.get_result_async(), 5.0)
            assert res.status == int(GoalState.SUCCEEDED)
            assert list(res.result.sequence) == [0, 1]
        finally:
            release.set()
            await owner.shutdown_async(timeout=5.0)
            await ctx.shutdown_async(timeout=5.0)
        assert ctx.resource_usage()["owned_payload_bytes"].current == 0
        assert ctx.resource_usage()["goal_storage_bytes"].current == 0

    asyncio.run(run())
