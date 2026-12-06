import asyncio

import pytest
from example_interfaces_dclpy.action import Fibonacci
from std_msgs_dclpy.msg import Int8, String

from dclpy import (
    ActionClient,
    ActionServer,
    AsyncIOExecutor,
    CancelResponse,
    Context,
    DclpyTimeoutError,
    GoalState,
    ResourceExhaustedError,
    ResourcePolicy,
)
from dclpy import _dclpy as native


@pytest.mark.parametrize("mode", ["ordinary_full", "prepare_failure", "callback_terminal"])
def test_cancel_control_snapshot_precedes_fsm_and_progresses_under_ordinary_saturation(mode):
    async def run():
        policy = ResourcePolicy(
            total_io_tickets=8, reserved_goal_cancel_tickets=4,
            reserved_cancel_tickets=1, reserved_cancel_operations=1,
            reserved_control_operations=4, max_pending_operations=32,
            max_pending_operations_per_entity=16, max_sample_bytes=512,
            max_owned_payload_bytes=2048, reserved_control_payload_bytes=1024,
            max_control_sample_bytes=256, max_goal_records=1,
        )
        context = Context(domain_id=226, resource_policy=policy)
        node = context.create_node("cancel_control", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        entered, release = asyncio.Event(), asyncio.Event()
        goals, fillers = [], []

        async def execute(handle):
            goals.append(handle)
            entered.set()
            await release.wait()
            return Fibonacci.Result()

        def cancel(handle):
            if mode == "ordinary_full":
                limit = (policy.max_owned_payload_bytes - policy.reserved_control_payload_bytes +
                         policy.max_control_sample_bytes)
                while limit - context.resource_usage()["owned_payload_bytes"].current >= 33:
                    size = min(policy.max_sample_bytes,
                               limit - context.resource_usage()["owned_payload_bytes"].current)
                    fillers.append(context._bindings.snapshot(String, String(data="x" * (size - 33))))
                while context.resource_usage()["owned_payload_bytes"].current < limit:
                    fillers.append(context._bindings.snapshot(Int8, Int8(data=1)))
                with pytest.raises(ResourceExhaustedError):
                    context._bindings.snapshot(Int8, Int8(data=1))
            elif mode == "callback_terminal":
                handle.succeed(Fibonacci.Result(sequence=[43]))
            return CancelResponse.ACCEPT

        server = ActionServer(node, Fibonacci, "/cancel_control", execute, cancel_callback=cancel)
        client = ActionClient(node, Fibonacci, "/cancel_control")
        if mode == "prepare_failure":
            create_work = server._new_work

            class Work:
                def __init__(self, work):
                    self.work = work

                def __getattr__(self, name):
                    return getattr(self.work, name)

                def prepare_response(self, *args):
                    raise ResourceExhaustedError("injected response preparation failure")

            def wrap(executor, kind):
                work = create_work(executor, kind)
                return Work(work) if kind == native._ActionServerRequestKind.CANCEL else work

            server._new_work = wrap
        owner.add_node(node)
        owner.start()
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            assert handle.accepted
            await asyncio.wait_for(entered.wait(), 3)
            future = handle.cancel_goal_async(operation_timeout_sec=0.3)
            if mode == "prepare_failure":
                with pytest.raises(DclpyTimeoutError):
                    await asyncio.wait_for(future, 3)
                assert goals[0]._status == GoalState.EXECUTING and not goals[0].is_cancel_requested
                assert server._native.goal_state(server._native_goal_id(goals[0]._identifier)) == GoalState.EXECUTING
                assert not server._lane_busy and not server._protocol
            else:
                response = await asyncio.wait_for(future, 3)
                if mode == "ordinary_full":
                    assert response.return_code == response.ERROR_NONE
                    assert [bytes(info.goal_id.uuid) for info in response.goals_canceling] == [handle.goal_id]
                    assert goals[0].is_cancel_requested
                    assert goals[0]._status == GoalState.CANCELING
                else:
                    assert response.return_code == response.ERROR_REJECTED and not response.goals_canceling
                    result = await asyncio.wait_for(handle.get_result_async(), 3)
                    assert result.status == int(GoalState.SUCCEEDED) and result.result.sequence == [43]
            assert owner._fault is None
        finally:
            fillers.clear()
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_native_cancel_commit_mismatch_retains_original_job_and_payload_in_child_process():
    import json
    import subprocess
    import sys
    import textwrap

    source = textwrap.dedent('''
        import asyncio, json, os, time
        from example_interfaces_dclpy.action import Fibonacci
        from dclpy import ActionClient, ActionServer, AsyncIOExecutor, CancelResponse, Context, ProtocolFaultError
        from dclpy import _dclpy as native

        async def run():
            context = Context(domain_id=122)
            node = context.create_node("cancel_fault_native", enable_parameter_services=False,
                                       enable_parameter_events=False)
            owner = AsyncIOExecutor(context)
            entered = asyncio.Event()
            async def execute(handle):
                entered.set()
                await asyncio.Event().wait()
            server = ActionServer(node, Fibonacci, "/cancel_fault_native", execute,
                                  cancel_callback=lambda handle: CancelResponse.ACCEPT)
            client = ActionClient(node, Fibonacci, "/cancel_fault_native")
            original = server._new_work
            class Work:
                def __init__(self, work): self.work = work
                def __getattr__(self, name): return getattr(self.work, name)
                def commit_cancel_prepared(self, ids):
                    foreign = native._GoalId()
                    foreign.data = [127] * 16
                    self.work.commit_cancel_prepared([*ids, foreign])
            def wrap(executor, kind):
                work = original(executor, kind)
                return Work(work) if kind == native._ActionServerRequestKind.CANCEL else work
            server._new_work = wrap
            owner.add_node(node)
            owner.start()
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            await asyncio.wait_for(entered.wait(), 3)
            request = handle.cancel_goal_async()
            deadline = time.monotonic() + 3
            while owner._fault is None and time.monotonic() < deadline:
                await asyncio.sleep(0.01)
            assert isinstance(owner._fault, ProtocolFaultError)
            assert owner._dispatcher.outstanding(owner._port) >= 1
            assert context.resource_usage()["owned_payload_bytes"].current > 0
            assert server._closing and not server.wait_closed(0)
            assert request.done()
            try:
                request.result(0)
                raise AssertionError("fabricated Cancel response")
            except ProtocolFaultError:
                pass  # Local owner failure, never a successful wire response.
            print(json.dumps({"retained_protocol_fault": True}), flush=True)
            # This test deliberately verifies unsafe-work retention, not clean
            # shutdown. Terminate its isolated process after the assertions.
            os._exit(0)
        asyncio.run(run())
    ''')
    result = subprocess.run([sys.executable, "-u", "-c", source], capture_output=True, text=True, timeout=15, check=False)
    assert result.returncode == 0, result.stdout + result.stderr
    assert json.loads(result.stdout.strip()) == {"retained_protocol_fault": True}


def test_goal_response_uses_control_storage_after_prepared_fallback_and_goal_callback():
    from dclpy import GoalResponse

    async def run():
        policy = ResourcePolicy(
            total_io_tickets=8, reserved_goal_cancel_tickets=4,
            reserved_cancel_tickets=1, reserved_cancel_operations=1,
            reserved_control_operations=4, max_pending_operations=32,
            max_pending_operations_per_entity=16, max_sample_bytes=512,
            max_owned_payload_bytes=2048, reserved_control_payload_bytes=1024,
            max_control_sample_bytes=256, max_goal_records=1,
        )
        context = Context(domain_id=123, resource_policy=policy)
        node = context.create_node("goal_control", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        fillers, prepared = [], []
        entered, release = asyncio.Event(), asyncio.Event()

        def decide(request):
            assert len(owner._tasks) == 1
            limit = (policy.max_owned_payload_bytes - policy.reserved_control_payload_bytes +
                         policy.max_control_sample_bytes)
            while limit - context.resource_usage()["owned_payload_bytes"].current >= 33:
                size = min(policy.max_sample_bytes,
                           limit - context.resource_usage()["owned_payload_bytes"].current)
                fillers.append(context._bindings.snapshot(String, String(data="x" * (size - 33))))
            while context.resource_usage()["owned_payload_bytes"].current < limit:
                fillers.append(context._bindings.snapshot(Int8, Int8(data=1)))
            with pytest.raises(ResourceExhaustedError):
                context._bindings.snapshot(Int8, Int8(data=1))
            prepared.append(True)
            return GoalResponse.ACCEPT

        async def execute(handle):
            entered.set()
            await release.wait()
            return Fibonacci.Result()

        ActionServer(node, Fibonacci, "/goal_control", execute, goal_callback=decide)
        client = ActionClient(node, Fibonacci, "/goal_control")
        owner.add_node(node)
        owner.start()
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            assert handle.accepted and prepared == [True]
            await asyncio.wait_for(entered.wait(), 3)
            assert owner._fault is None
        finally:
            fillers.clear()
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())
