import asyncio
import time

import pytest
from example_interfaces_dclpy.action import Fibonacci

from _peer_setup import peer_barrier
from dclpy import (ActionClient, ActionServer, AsyncIOExecutor, Context, GoalState,
                   ResourcePolicy)


async def until(predicate):
    deadline = time.monotonic() + 5
    while not predicate() and time.monotonic() < deadline:
        await asyncio.sleep(0.001)
    assert predicate()


@pytest.mark.parametrize("ending", ["complete", "close"])
def test_feedback_body_is_bounded_and_retained_through_actual_async_task(ending):
    async def run():
        policy = ResourcePolicy(max_sample_bytes=128, max_control_sample_bytes=64,
                                max_owned_payload_bytes=2048, reserved_control_payload_bytes=1024,
                                total_io_tickets=8, reserved_goal_cancel_tickets=4,
                                reserved_cancel_tickets=1, reserved_cancel_operations=1)
        context, remote = Context(domain_id=187, resource_policy=policy), Context(domain_id=187)
        receiver = context.create_node("feedback_receive_client", enable_parameter_services=False,
                                       enable_parameter_events=False)
        sender = remote.create_node("feedback_receive_server", enable_parameter_services=False,
                                     enable_parameter_events=False)
        owner, peer = AsyncIOExecutor(context), AsyncIOExecutor(remote)
        executing, release_execute = asyncio.Event(), asyncio.Event()
        entered, release_feedback = asyncio.Event(), asyncio.Event()
        server_handles, retained = [], []

        async def execute(handle):
            server_handles.append(handle)
            executing.set()
            await release_execute.wait()
            return Fibonacci.Result()

        async def feedback(message):
            retained.append(message)
            entered.set()
            await release_feedback.wait()

        ActionServer(sender, Fibonacci, "/feedback_receive", execute)
        client = ActionClient(receiver, Fibonacci, "/feedback_receive")
        establish = peer_barrier(sender, receiver, "/feedback_receive_setup")
        owner.add_node(receiver)
        peer.add_node(sender)
        owner.start()
        peer.start()
        try:
            await establish()
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(), feedback), 5)
            assert handle.accepted
            await asyncio.wait_for(executing.wait(), 5)
            await until(lambda: not owner._operations and handle.status == GoalState.EXECUTING)
            baseline = context.resource_usage()["owned_payload_bytes"].current
            server_handles[0].publish_feedback(Fibonacci.Feedback(sequence=list(range(128))))
            await until(lambda: context.resource_usage()["owned_payload_bytes"].drops == 1)
            assert not retained and context.resource_usage()["owned_payload_bytes"].current == baseline
            server_handles[0].publish_feedback(Fibonacci.Feedback(sequence=[1, 2]))
            await asyncio.wait_for(entered.wait(), 5)
            charge = context._bindings.measure(Fibonacci.Impl.FeedbackMessage, retained[0])
            assert context.resource_usage()["owned_payload_bytes"].current == baseline + charge
            assert context.resource_usage()["callback_tasks"].current == 1
            if ending == "close":
                client.close()
                await until(lambda: not owner._tasks and client._owner is None)
                assert context.resource_usage()["owned_payload_bytes"].current == 0
            else:
                release_feedback.set()
                await until(lambda: not owner._tasks)
                assert context.resource_usage()["owned_payload_bytes"].current == baseline
            assert retained[0].feedback.sequence == [1, 2]
            assert owner._fault is peer._fault is None
        finally:
            release_feedback.set()
            release_execute.set()
            await owner.shutdown_async(timeout=5)
            await peer.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)
            await remote.shutdown_async(timeout=5)
        assert context.resource_usage()["owned_payload_bytes"].current == 0
        assert retained[0].feedback.sequence == [1, 2]

    asyncio.run(run())


def test_oversized_status_is_dropped_before_tracking_update_and_valid_status_recovers():
    import uuid
    from action_msgs_dclpy.msg import GoalStatus
    from dclpy.action import ClientGoalHandle
    from dclpy.qos import qos_profile_action_status_default

    async def run():
        policy = ResourcePolicy(max_sample_bytes=128, max_control_sample_bytes=64,
                                max_owned_payload_bytes=2048, reserved_control_payload_bytes=1024,
                                total_io_tickets=8, reserved_goal_cancel_tickets=4,
                                reserved_cancel_tickets=1, reserved_cancel_operations=1)
        context, remote = Context(domain_id=188, resource_policy=policy), Context(domain_id=188)
        receiver = context.create_node("status_receive_client", enable_parameter_services=False,
                                       enable_parameter_events=False)
        sender = remote.create_node("status_receive_peer", enable_parameter_services=False,
                                     enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        client = ActionClient(receiver, Fibonacci, "/status_receive")
        publisher = sender.create_publisher(Fibonacci.Impl.GoalStatusMessage,
                                            "/status_receive/_action/status",
                                            qos_profile_action_status_default)
        identifier = uuid.uuid4()
        # Seed the existing accepted Client record; the actual Status delivery
        # is a separate Provider-based DDS writer using the real action topic.
        handle = ClientGoalHandle._create(client, identifier, True, GoalState.ACCEPTED)
        client._records[identifier] = handle
        owner.add_node(receiver)
        owner.start()

        def snapshot(state, count=1):
            status = GoalStatus()
            status.goal_info.goal_id.uuid = list(identifier.bytes)
            status.status = int(state)
            message = Fibonacci.Impl.GoalStatusMessage()
            message.status_list = [status for _ in range(count)]
            return message

        try:
            await until(lambda: publisher.matched_subscriber_count() == 1)
            baseline = context.resource_usage()["owned_payload_bytes"].current
            publisher.publish(snapshot(GoalState.SUCCEEDED, 16))
            await until(lambda: context.resource_usage()["owned_payload_bytes"].drops == 1)
            assert handle.status == GoalState.ACCEPTED and identifier in client._records
            assert context.resource_usage()["owned_payload_bytes"].current == baseline
            publisher.publish(snapshot(GoalState.EXECUTING))
            await until(lambda: handle.status == GoalState.EXECUTING)
            publisher.publish(snapshot(GoalState.SUCCEEDED))
            await until(lambda: handle.status == GoalState.SUCCEEDED)
            assert not client._records and context.resource_usage()["goal_records"].current == 0
            assert context.resource_usage()["owned_payload_bytes"].current == 0
            assert not client.is_closed() and owner._fault is None
        finally:
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)
            await remote.shutdown_async(timeout=5)

    asyncio.run(run())


def test_full_pool_feedback_discards_with_original_result_loan_and_does_not_block_result():
    from std_msgs_dclpy.msg import Int8, String

    async def run():
        policy = ResourcePolicy(max_sample_bytes=128, max_control_sample_bytes=64,
                                max_owned_payload_bytes=1024, reserved_control_payload_bytes=256,
                                total_io_tickets=8, reserved_goal_cancel_tickets=4,
                                reserved_cancel_tickets=1, reserved_cancel_operations=1)
        context, remote = Context(domain_id=189, resource_policy=policy), Context(domain_id=189)
        receiver = context.create_node("feedback_full_client", enable_parameter_services=False,
                                       enable_parameter_events=False)
        sender = remote.create_node("feedback_full_server", enable_parameter_services=False,
                                     enable_parameter_events=False)
        owner, peer = AsyncIOExecutor(context), AsyncIOExecutor(remote)
        executing, release = asyncio.Event(), asyncio.Event()
        handles, delivered, fillers = [], [], []

        async def execute(handle):
            handles.append(handle)
            executing.set()
            await release.wait()
            handle.succeed(Fibonacci.Result(sequence=[7]))

        server = ActionServer(sender, Fibonacci, "/feedback_full", execute)
        client = ActionClient(receiver, Fibonacci, "/feedback_full")
        establish = peer_barrier(sender, receiver, "/feedback_full_setup")
        owner.add_node(receiver)
        peer.add_node(sender)
        owner.start()
        peer.start()
        try:
            await establish()
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(), delivered.append), 5)
            assert handle.accepted
            await asyncio.wait_for(executing.wait(), 5)
            result = handle.get_result_async()
            await until(lambda: bool(server._pending_results))
            await until(lambda: context.resource_usage()["io_tickets"].current == 0)
            while 768 - context.resource_usage()["owned_payload_bytes"].current >= 33:
                size = min(128, 768 - context.resource_usage()["owned_payload_bytes"].current)
                fillers.append(context._bindings.snapshot(String, String(data="x" * (size - 33))))
            while context.resource_usage()["owned_payload_bytes"].current < 768:
                fillers.append(context._bindings.snapshot(Int8, Int8()))
            handles[0].publish_feedback(Fibonacci.Feedback(sequence=[1, 2]))
            await until(lambda: context.resource_usage()["owned_payload_bytes"].drops == 1)
            assert not delivered and not result.done() and not client.is_closed()
            assert context.resource_usage()["owned_payload_bytes"].current == 768
            work = next(operation.native_work for operation in owner._operations.values()
                        if operation.entity is client)
            loan = work.response_storage.try_loan()
            assert loan is not None  # Feedback cannot retain the critical slot.
            del loan, work
            release.set()
            response = await asyncio.wait_for(result, 5)
            assert response.status == int(GoalState.SUCCEEDED) and response.result.sequence == [7]
            assert not client.is_closed() and owner._fault is peer._fault is None
        finally:
            fillers.clear()
            release.set()
            await owner.shutdown_async(timeout=5)
            await peer.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)
            await remote.shutdown_async(timeout=5)
        assert context.resource_usage()["owned_payload_bytes"].current == 0

    asyncio.run(run())
