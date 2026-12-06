"""S3-07 acceptance tests: typed Topic/Service/Action/Timer/Graph/Parameter, nested async service,
protocol lane, action cancel/reject/expiry, and ROS 2 wire interop smoke.
"""
from __future__ import annotations

import asyncio
import time
import uuid

import pytest
from dclpy.exceptions import EntityClosedError, InvalidArgumentError
from example_interfaces_dclpy.action import Fibonacci
from example_interfaces_dclpy.srv import AddTwoInts
from std_msgs_dclpy.msg import String

from dclpy import (
    ActionClient,
    ActionServer,
    AsyncIOExecutor,
    CancelResponse,
    Context,
    GoalResponse,
    Node,
    Parameter,
    SingleThreadedExecutor,
)


def test_nested_async_service_call_and_topic_roundtrip():
    """Service A awaits Service B on the same AsyncIOExecutor without deadlock (DCLPY §4.11)."""
    async def run():
        context = Context(domain_id=198)
        node = Node("s307_nested_srv", context=context)
        executor = AsyncIOExecutor(context)

        cli_inner = node.create_client(AddTwoInts, "/s307_inner_add")

        async def handle_inner(request, response):
            response.sum = request.a + request.b
            return response

        async def handle_outer(request, response):
            # Nested async service call inside another service coroutine!
            resp = await asyncio.wait_for(
                cli_inner.call_async(AddTwoInts.Request(a=request.a, b=request.b)), 5.0
            )
            response.sum = resp.sum * 2
            return response

        node.create_service(AddTwoInts, "/s307_inner_add", handle_inner)
        node.create_service(AddTwoInts, "/s307_outer_double_add", handle_outer)
        cli_outer = node.create_client(AddTwoInts, "/s307_outer_double_add")

        got_topic = asyncio.Event()
        received_text = []

        async def on_msg(msg):
            received_text.append(msg.data)
            got_topic.set()

        node.create_subscription(String, "/s307_chatter", on_msg, 10)
        pub = node.create_publisher(String, "/s307_chatter", 10)

        executor.add_node(node)
        executor.start()
        try:
            # Wait for both services to be available.
            deadline = time.monotonic() + 5.0
            while (not cli_inner.service_is_ready() or not cli_outer.service_is_ready()) and time.monotonic() < deadline:
                await asyncio.sleep(0.02)
            assert cli_inner.service_is_ready() and cli_outer.service_is_ready()

            outer_resp = await asyncio.wait_for(
                cli_outer.call_async(AddTwoInts.Request(a=10, b=11)), 5.0
            )
            assert outer_resp.sum == 42

            # Topic pub/sub check
            deadline2 = time.monotonic() + 5.0
            while not got_topic.is_set() and time.monotonic() < deadline2:
                await pub.publish_async(String(data="hello_s307"))
                await asyncio.sleep(0.05)
            assert got_topic.is_set() and "hello_s307" in received_text
        finally:
            await executor.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_action_full_protocol_lane_feedback_reject_cancel_and_abort():
    """Verify Fibonacci action: accept+feedback+succeed, reject, cancel, exception->abort."""
    async def run():
        context = Context(domain_id=199)
        srv_node = Node("s307_act_srv", context=context)
        cli_node = Node("s307_act_cli", context=context)
        executor = AsyncIOExecutor(context)

        cancel_seen = asyncio.Event()
        feedback_seen = asyncio.Event()

        def goal_cb(goal_request):
            if goal_request.order < 0:
                return GoalResponse.REJECT
            return GoalResponse.ACCEPT

        def cancel_cb(_handle):
            return CancelResponse.ACCEPT

        async def execute_cb(handle):
            order = handle.request.order
            if order == 77:
                raise RuntimeError("forced abort")
            if order == 99:
                # Wait until canceled
                deadline = time.monotonic() + 5.0
                while not handle.is_cancel_requested and time.monotonic() < deadline:
                    await asyncio.sleep(0.01)
                if handle.is_cancel_requested:
                    cancel_seen.set()
                    res = Fibonacci.Result(sequence=[0])
                    handle.canceled(res)
                    return res
                res = Fibonacci.Result(sequence=[])
                handle.abort(res)
                return res
            seq = [0, 1]
            handle.publish_feedback(Fibonacci.Feedback(sequence=list(seq)))
            for i in range(2, order + 1):
                seq.append(seq[i - 1] + seq[i - 2])
                handle.publish_feedback(Fibonacci.Feedback(sequence=list(seq)))
            # Feedback and Result use independent DDS channels. Prove
            # feedback delivery before terminating/removing goal tracking.
            await asyncio.wait_for(feedback_seen.wait(), 5.0)
            res = Fibonacci.Result(sequence=seq)
            handle.succeed(res)
            return res

        ActionServer(
            srv_node, Fibonacci, "/s307_fibonacci", execute_cb,
            goal_callback=goal_cb, cancel_callback=cancel_cb,
        )
        client = ActionClient(cli_node, Fibonacci, "/s307_fibonacci")

        executor.add_node(srv_node)
        executor.add_node(cli_node)
        executor.start()
        try:
            deadline = time.monotonic() + 5.0
            while not client.server_is_ready() and time.monotonic() < deadline:
                await asyncio.sleep(0.02)
            assert client.server_is_ready()

            # 1. Succeeding goal with feedback
            feedback_seqs = []
            def feedback_callback(feedback):
                feedback_seqs.append(list(feedback.feedback.sequence))
                feedback_seen.set()
            gh = await asyncio.wait_for(
                client.send_goal_async(
                    Fibonacci.Goal(order=5),
                    feedback_callback=feedback_callback,
                ),
                5.0,
            )
            assert gh.accepted
            wrapped = await asyncio.wait_for(gh.get_result_async(), 5.0)
            assert wrapped.status == 4  # SUCCEEDED
            assert list(wrapped.result.sequence) == [0, 1, 1, 2, 3, 5]
            assert len(feedback_seqs) >= 1

            # 2. Rejected goal
            gh_rej = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=-1)), 5.0)
            assert not gh_rej.accepted

            # 3. Cancelable goal
            gid = uuid.uuid4()
            pending_cancelable = client.send_goal_async(Fibonacci.Goal(order=99), goal_id=gid.bytes)
            with pytest.raises(InvalidArgumentError):
                client.send_goal_async(Fibonacci.Goal(order=99), goal_id=gid.bytes)
            gh_can = await asyncio.wait_for(pending_cancelable, 5.0)
            assert gh_can.accepted
            cancel_resp = await asyncio.wait_for(gh_can.cancel_goal_async(), 5.0)
            assert cancel_resp.return_code == 0
            assert len(cancel_resp.goals_canceling) == 1
            assert bytes(cancel_resp.goals_canceling[0].goal_id.uuid) == gid.bytes
            await asyncio.wait_for(cancel_seen.wait(), 5.0)
            can_res = await asyncio.wait_for(gh_can.get_result_async(), 5.0)
            assert can_res.status == 5  # CANCELED

            # 4. Exception in execute callback -> automatic ABORT (status 6)
            gh_ab = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=77)), 5.0)
            assert gh_ab.accepted
            ab_res = await asyncio.wait_for(gh_ab.get_result_async(), 5.0)
            assert ab_res.status == 6  # ABORTED

            # 5. Invalid goal_id and closed handle rejected
            with pytest.raises(InvalidArgumentError):
                client.send_goal_async(Fibonacci.Goal(order=1), goal_id=b"bad")
            client.close()
            with pytest.raises(EntityClosedError):
                gh.get_result_async()
        finally:
            await executor.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_timer_clock_graph_and_parameters_end_to_end():
    ctx = Context(domain_id=200)
    node = Node("s307_misc", namespace="/demo", context=ctx)
    exec_sync = SingleThreadedExecutor(ctx)
    exec_sync.add_node(node)
    try:
        # Parameters
        node.declare_parameter("gain", 1.5)
        assert node.get_parameter("gain").value == 1.5
        node.set_parameters([Parameter("gain", 2.5)])
        assert node.get_parameter("gain").value == 2.5

        # Timer + Clock
        ticks = []
        timer = node.create_timer(0.015, lambda: ticks.append(1))
        deadline = time.monotonic() + 1.0
        while not ticks and time.monotonic() < deadline:
            exec_sync.spin_once(0.05)
        assert len(ticks) >= 1
        timer.cancel()

        # Graph
        pub = node.create_publisher(String, "/s307_graph_probe", 10)
        deadline2 = time.monotonic() + 2.0
        while node.count_publishers("/s307_graph_probe") < 1 and time.monotonic() < deadline2:
            exec_sync.spin_once(0.05)
        assert node.count_publishers("/s307_graph_probe") >= 1
        assert any(name == "s307_misc" for name, _ns in node.get_node_names_and_namespaces())
        pub.close()
    finally:
        exec_sync.request_shutdown()
        exec_sync.shutdown(timeout=5)
        ctx.shutdown(timeout=5)
