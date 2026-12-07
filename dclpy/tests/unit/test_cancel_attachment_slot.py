import asyncio

import pytest
from example_interfaces_dclpy.action import Fibonacci

from dclpy import (
    ActionServer,
    AsyncIOExecutor,
    Context,
    ResourceExhaustedError,
    ResourcePolicy,
)


def test_cancel_attachment_exclusively_reserves_ticket_operation_and_max_payload_until_detach():
    async def run():
        policy = ResourcePolicy(reserved_cancel_tickets=1, reserved_cancel_operations=1)
        context = Context(domain_id=129, resource_policy=policy)
        first_node = context.create_node("cancel_attach_a", enable_parameter_services=False,
                                         enable_parameter_events=False)
        second_node = context.create_node("cancel_attach_b", enable_parameter_services=False,
                                          enable_parameter_events=False)
        first = ActionServer(first_node, Fibonacci, "/cancel_attach_a", lambda handle: Fibonacci.Result())
        second = ActionServer(second_node, Fibonacci, "/cancel_attach_b", lambda handle: Fibonacci.Result())
        first_owner, second_owner = AsyncIOExecutor(context), AsyncIOExecutor(context)
        try:
            first_owner.add_node(first_node)
            usage = context.resource_usage()
            assert usage["io_tickets"].current == usage["pending_operations"].current == 1
            assert usage["owned_payload_bytes"].current == policy.max_control_sample_bytes
            assert first._native.quiescent() and first._cancel_slot.idle
            with pytest.raises(ResourceExhaustedError):
                second_owner.add_node(second_node)
            assert second_node._owner is None and not second_owner._records
            assert second._cancel_slot is None
            assert context.resource_usage()["io_tickets"].current == 1
            assert context.resource_usage()["owned_payload_bytes"].current == policy.max_control_sample_bytes
            retained_slot = first._cancel_slot
            assert first_owner.remove_node(first_node)
            assert first._cancel_slot is None and retained_slot.idle
            usage = context.resource_usage()
            assert usage["io_tickets"].current == usage["pending_operations"].current == 0
            assert usage["owned_payload_bytes"].current == 0
            second_owner.add_node(second_node)
            assert second._cancel_slot.idle and second._native.quiescent()
            assert context.resource_usage()["io_tickets"].current == 1
        finally:
            await first_owner.shutdown_async(timeout=5)
            await second_owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_default_cancel_limit_rejects_ninth_attachment_and_rolls_back_whole_node():
    async def run():
        context = Context(domain_id=130)
        node = context.create_node("cancel_attach_rollback", enable_parameter_services=False,
                                   enable_parameter_events=False)
        servers = [ActionServer(node, Fibonacci, f"/cancel_attach_{index}", lambda handle: Fibonacci.Result())
                   for index in range(9)]
        owner = AsyncIOExecutor(context)
        try:
            with pytest.raises(ResourceExhaustedError):
                owner.add_node(node)
            assert node._owner is None and not owner._records and not owner._nodes
            assert all(server._cancel_slot is None and server._owner is None for server in servers)
            usage = context.resource_usage()
            assert usage["io_tickets"].current == usage["pending_operations"].current == 0
            assert usage["owned_payload_bytes"].current == 0
            assert usage["io_tickets"].high_watermark == 8
            assert usage["owned_payload_bytes"].high_watermark == 8 * context._resource_policy.max_control_sample_bytes
        finally:
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_server_goal_limit_matches_cancel_envelope_bound_before_goal_callback():
    from dclpy import ActionClient, GoalResponse

    async def run():
        context = Context(domain_id=133, resource_policy=ResourcePolicy(max_goal_records=1))
        node = context.create_node("cancel_envelope_goal_cap", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        release, entered = asyncio.Event(), asyncio.Event()
        callbacks = []

        async def execute(handle):
            entered.set()
            await release.wait()
            return Fibonacci.Result()

        def accept(goal):
            callbacks.append(goal.order)
            return GoalResponse.ACCEPT

        server = ActionServer(node, Fibonacci, "/cancel_envelope_goal_cap", execute, goal_callback=accept)
        client = ActionClient(node, Fibonacci, "/cancel_envelope_goal_cap")
        second_client = ActionClient(node, Fibonacci, "/cancel_envelope_goal_cap")
        owner.add_node(node)
        owner.start()
        try:
            first = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            await asyncio.wait_for(entered.wait(), 3)
            second = await asyncio.wait_for(second_client.send_goal_async(Fibonacci.Goal(order=2)), 3)
            assert first.accepted and not second.accepted
            assert callbacks == [1] and len(server._goals) == 1
            assert owner._fault is None
        finally:
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_cancel_reuses_prepaid_slot_when_all_other_io_tickets_are_reserved():
    import time

    from dclpy import ActionClient, CancelResponse
    from dclpy import _dclpy as native

    async def run():
        policy = ResourcePolicy(total_io_tickets=8, reserved_goal_cancel_tickets=4,
                                reserved_cancel_tickets=1, reserved_cancel_operations=1,
                                max_goal_records=3)
        context = Context(domain_id=131, resource_policy=policy)
        node = context.create_node("cancel_pinned_pressure", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        release = asyncio.Event()
        entered, tickets = [], []

        async def execute(handle):
            entered.append(handle.goal_id)
            await release.wait()
            return Fibonacci.Result()

        def cancel(handle):
            record = native._Completion()
            record.kind = native._JobKind.PUBLISH
            while owner._dispatcher.available(owner._port, record, False):
                tickets.append(owner._dispatcher.reserve(owner._port, record, False))
            record.kind = native._JobKind.GOAL_RESPONSE
            while owner._dispatcher.available(owner._port, record, True):
                tickets.append(owner._dispatcher.reserve(owner._port, record, True))
            assert owner._dispatcher.outstanding(owner._port) == 8
            return CancelResponse.ACCEPT

        server = ActionServer(node, Fibonacci, "/cancel_pinned_pressure", execute, cancel_callback=cancel)
        client = ActionClient(node, Fibonacci, "/cancel_pinned_pressure")
        owner.add_node(node)
        owner.start()
        try:
            slot = server._cancel_slot
            baseline_bytes = context.resource_usage()["owned_payload_bytes"].current
            assert baseline_bytes == policy.max_control_sample_bytes
            for index in range(3):
                handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=index)), 3)
                deadline = time.monotonic() + 3
                while handle.goal_id not in entered and time.monotonic() < deadline:
                    await asyncio.sleep(0.01)
                assert handle.goal_id in entered
                result = await asyncio.wait_for(handle.cancel_goal_async(), 3)
                assert result.return_code == result.ERROR_NONE
                assert [bytes(item.goal_id.uuid) for item in result.goals_canceling] == [handle.goal_id]
                while not slot.idle and time.monotonic() < deadline:
                    await asyncio.sleep(0.01)
                assert slot.idle and server._cancel_slot is slot
                assert owner._dispatcher.outstanding(owner._port) == 8
                for ticket in tickets:
                    owner._dispatcher.abandon(ticket)
                tickets.clear()
                assert owner._fault is None
            assert context.resource_usage()["owned_payload_bytes"].current >= baseline_bytes
        finally:
            for ticket in tickets:
                owner._dispatcher.abandon(ticket)
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_result_backpressure_masks_only_result_reader_and_cancel_still_progresses():
    import time

    from dclpy import ActionClient, CancelResponse, GoalState
    from dclpy import _dclpy as native

    async def run():
        policy = ResourcePolicy(total_io_tickets=8, reserved_goal_cancel_tickets=4,
                                reserved_cancel_tickets=1, reserved_cancel_operations=1)
        context = Context(domain_id=132, resource_policy=policy)
        node = context.create_node("cancel_result_interest", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        release, entered = asyncio.Event(), asyncio.Event()
        goals, tickets, calls = [], [], []

        async def execute(handle):
            goals.append(handle)
            entered.set()
            await release.wait()
            return Fibonacci.Result()

        server = ActionServer(node, Fibonacci, "/cancel_result_interest", execute,
                              cancel_callback=lambda handle: CancelResponse.ACCEPT)
        client = ActionClient(node, Fibonacci, "/cancel_result_interest")
        original = server._new_work
        take = server._take_ready
        injected = []

        def fill(executor, kind):
            if kind == native._ActionServerRequestKind.RESULT and not injected:
                injected.append(True)
                record = native._Completion()
                while owner._dispatcher.available(owner._port, record, False):
                    tickets.append(owner._dispatcher.reserve(owner._port, record, False))
            return original(executor, kind)

        def observe(pin, executor, mask):
            calls.append(mask)
            return take(pin, executor, mask)

        server._new_work, server._take_ready = fill, observe
        owner.add_node(node)
        owner.start()
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            await asyncio.wait_for(entered.wait(), 3)
            server._request_cursor = 2
            result = handle.get_result_async(operation_timeout_sec=3)
            deadline = time.monotonic() + 3
            while not server._suppressed_requests and time.monotonic() < deadline:
                await asyncio.sleep(0.01)
            assert server._suppressed_requests == native._ACTION_RESULT_REQUEST and tickets
            count = len(calls)
            await asyncio.sleep(0.15)
            assert len(calls) - count < 5  # Suppressed native condition must not busy-spin.
            owner._dispatcher.abandon(tickets.pop())
            canceled = await asyncio.wait_for(handle.cancel_goal_async(), 3)
            assert canceled.return_code == canceled.ERROR_NONE
            assert [bytes(item.goal_id.uuid) for item in canceled.goals_canceling] == [handle.goal_id]
            while not server._pending_results and time.monotonic() < deadline:
                await asyncio.sleep(0.01)
            assert server._pending_results and server._suppressed_requests == 0
            goals[0].canceled(Fibonacci.Result(sequence=[59]))
            response = await asyncio.wait_for(result, 3)
            assert response.status == int(GoalState.CANCELED) and response.result.sequence == [59]
            assert owner._fault is None
        finally:
            for ticket in tickets:
                owner._dispatcher.abandon(ticket)
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())
