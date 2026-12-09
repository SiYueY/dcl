import asyncio
import time

import pytest
from example_interfaces_dclpy.action import Fibonacci

from dclpy import (
    ActionClient,
    ActionServer,
    AsyncIOExecutor,
    Context,
    GoalState,
)
from dclpy.executors import ExecutorState


@pytest.mark.parametrize("scope", ["executor", "entity", "context"])
def test_active_execute_cleanup_survives_user_admission_close(scope):
    async def run():
        context = Context(domain_id=227)
        server_node = context.create_node("active_cleanup_server", enable_parameter_services=False,
                                          enable_parameter_events=False)
        client_node = context.create_node("active_cleanup_client", enable_parameter_services=False,
                                          enable_parameter_events=False)
        server_owner, client_owner = AsyncIOExecutor(context), AsyncIOExecutor(context)
        entered = asyncio.Event()
        canceled = asyncio.Event()

        async def execute(handle):
            entered.set()
            try:
                await asyncio.Event().wait()
            except asyncio.CancelledError:
                canceled.set()
                raise

        server = ActionServer(server_node, Fibonacci, "/active_cleanup", execute)
        client = ActionClient(client_node, Fibonacci, "/active_cleanup")
        server_owner.add_node(server_node)
        client_owner.add_node(client_node)
        server_owner.start()
        client_owner.start()
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            assert handle.accepted
            await asyncio.wait_for(entered.wait(), 3)
            result = handle.get_result_async()
            deadline = time.monotonic() + 3
            while not server._pending_results and time.monotonic() < deadline:
                await asyncio.sleep(0.01)
            assert server._pending_results
            if scope == "executor":
                await server_owner.shutdown_async(timeout=5)
                assert server_owner.state is ExecutorState.STOPPED
                assert (await asyncio.wait_for(result, 3)).status == int(GoalState.ABORTED)
            elif scope == "entity":
                server.close()
                while not server.wait_closed(0) and time.monotonic() < deadline + 5:
                    await asyncio.sleep(0.01)
                assert server.wait_closed(0)
                assert (await asyncio.wait_for(result, 3)).status == int(GoalState.ABORTED)
            else:
                await context.shutdown_async(timeout=5)
                assert result.done()
            assert canceled.is_set()
            assert not server_owner._tasks and not server_owner._task_counts
            assert not server_owner._cancel_requested and server_owner._fault is None
        finally:
            await server_owner.shutdown_async(timeout=5)
            await client_owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_execute_shutdown_without_cancel_allows_started_callback_to_finish():
    async def run():
        context = Context(domain_id=228)
        server_node = context.create_node("natural_server", enable_parameter_services=False,
                                          enable_parameter_events=False)
        client_node = context.create_node("natural_client", enable_parameter_services=False,
                                          enable_parameter_events=False)
        server_owner, client_owner = AsyncIOExecutor(context), AsyncIOExecutor(context)
        entered, release = asyncio.Event(), asyncio.Event()
        canceled = []

        async def execute(handle):
            entered.set()
            try:
                await release.wait()
            except asyncio.CancelledError:
                canceled.append(True)
                raise
            return Fibonacci.Result(sequence=[17])

        server = ActionServer(server_node, Fibonacci, "/natural_cleanup", execute)
        client = ActionClient(client_node, Fibonacci, "/natural_cleanup")
        server_owner.add_node(server_node)
        client_owner.add_node(client_node)
        server_owner.start()
        client_owner.start()
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            await asyncio.wait_for(entered.wait(), 3)
            result = handle.get_result_async()
            deadline = time.monotonic() + 3
            while not server._pending_results and time.monotonic() < deadline:
                await asyncio.sleep(0.01)
            assert server._pending_results
            shutdown = asyncio.create_task(server_owner.shutdown_async(cancel_tasks=False, timeout=5))
            while server_owner.state is ExecutorState.RUNNING:
                await asyncio.sleep(0)
            assert not shutdown.done() and not canceled
            release.set()
            await shutdown
            response = await asyncio.wait_for(result, 3)
            assert response.status == int(GoalState.ABORTED)
            assert response.result.sequence == [17]
            assert not canceled and not server_owner._tasks and server_owner._fault is None
        finally:
            release.set()
            await server_owner.shutdown_async(timeout=5)
            await client_owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


@pytest.mark.parametrize("method", ["update_goal_state_with_work", "terminal_commit",
                                    "status_snapshot_with_work"])
@pytest.mark.parametrize("released", [False, True])
def test_cleanup_work_pin_rejects_foreign_or_retired_ownership(method, released):
    from dclpy import TypeMismatchError
    from dclpy import _dclpy as native

    context = Context(domain_id=229)
    node = context.create_node("cleanup_ownership", enable_parameter_services=False,
                               enable_parameter_events=False)
    first = ActionServer(node, Fibonacci, "/cleanup_first", lambda handle: Fibonacci.Result())
    second = ActionServer(node, Fibonacci, "/cleanup_second", lambda handle: Fibonacci.Result())
    pin = first._native.work_lease()
    storage = payload = None
    try:
        target = first if released else second
        if released:
            pin.release()
        if method == "terminal_commit":
            storage = native._ActionGoalStorage(target._native, Fibonacci.Goal(), native._GoalId(), 1)
            payload = native._ActionResultPayload(target._native, Fibonacci.Impl.GetResultService.Response())
            storage.prepare(payload, [])
            with pytest.raises(TypeMismatchError):
                storage.commit(target._native, pin, native._GoalEvent.ABORT)
            storage.rollback()
            return
        arguments = [pin]
        if method != "status_snapshot_with_work":
            arguments.append(native._GoalId())
        if method == "update_goal_state_with_work":
            arguments.append(native._GoalEvent.ABORT)
        with pytest.raises(TypeMismatchError):
            getattr(target._native, method)(*arguments)
    finally:
        pin.release()
        storage = payload = None
        context.shutdown()


def test_shutdown_without_cancel_does_not_start_task_waiting_for_entry():
    async def run():
        context = Context(domain_id=230)
        node = context.create_node("cleanup_gate", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        server = ActionServer(node, Fibonacci, "/cleanup_gate", lambda handle: Fibonacci.Result())
        entered, completed = [], []
        server._finish_execute = lambda handle, result, error, **kwargs: completed.append(error)

        async def execute():
            entered.append(True)

        try:
            from types import SimpleNamespace

            handle = SimpleNamespace()
            server._execute_callback = lambda handle: execute()
            resolve = owner._prepare_action_execute(server, handle, server._native.work_lease())
            resolve(True)
            owner.request_shutdown(cancel_tasks=False)
            await owner.shutdown_async(cancel_tasks=False, timeout=5)
            assert not entered and len(completed) == 1
            assert isinstance(completed[0], asyncio.CancelledError)
            assert not owner._tasks and not owner._task_counts and owner._fault is None
        finally:
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())
