import asyncio
import time

import pytest
from example_interfaces_dclpy.action import Fibonacci

from dclpy import (
    ActionClient,
    ActionServer,
    AsyncIOExecutor,
    Context,
    DclpyTimeoutError,
    GoalResponse,
    GoalState,
    ResourcePolicy,
)


@pytest.mark.parametrize("eager", [False, True])
@pytest.mark.parametrize("scope", ["entity", "executor", "context"])
def test_close_after_preparation_reconciles_native_outcome_without_entering_user_callback(scope, eager):
    if eager and not hasattr(asyncio, "eager_task_factory"):
        pytest.skip("official asyncio eager factory requires Python 3.12")
    async def run():
        context = Context(domain_id=231)
        node = context.create_node("prepared_server", enable_parameter_services=False,
                                   enable_parameter_events=False)
        peer = context.create_node("prepared_client", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner, client_owner = AsyncIOExecutor(context), AsyncIOExecutor(context)
        entered, cleaned, skipped = [], [], []

        def goal_callback(request):
            assert len(owner._tasks) == 1
            assert context.resource_usage()["execute_tasks"].current == 1
            if scope == "entity":
                server.close()
            elif scope == "executor":
                owner.request_shutdown(cancel_tasks=False)
            else:
                context.request_shutdown()
            return GoalResponse.ACCEPT

        server = ActionServer(node, Fibonacci, "/prepared_close", lambda handle: entered.append(handle),
                              goal_callback=goal_callback)
        finish = server._finish_execute

        def observe(handle, result, error, **kwargs):
            finish(handle, result, error, **kwargs)
            cleaned.append(handle._status)

        server._finish_execute = observe
        reconcile = server._protocol_completion

        def observe_completion(ticket, completion, executor):
            if server._protocol[ticket][0] == "accept":
                skipped.append(completion.skipped)
            reconcile(ticket, completion, executor)

        server._protocol_completion = observe_completion
        client = ActionClient(peer, Fibonacci, "/prepared_close")
        owner.add_node(node)
        client_owner.add_node(peer)
        owner.start()
        client_owner.start()
        loop = asyncio.get_running_loop()
        factory = loop.get_task_factory()
        if eager:
            loop.set_task_factory(asyncio.eager_task_factory)
        try:
            future = client.send_goal_async(Fibonacci.Goal(order=2), operation_timeout_sec=0.3)
            deadline = time.monotonic() + 4
            while (not skipped or owner._tasks or server._protocol or not future.done()) and time.monotonic() < deadline:
                await asyncio.sleep(0.01)
            assert len(skipped) == 1 and not entered
            if skipped[0]:
                assert not cleaned and not server._goals and not server._results
                if scope == "executor":
                    assert not server._native.status_snapshot()
            else:
                assert cleaned == [GoalState.ABORTED]
            # STOPPING occurs before enqueue in this case, so the queued job
            # must discard without ever sending an accepted response.
            if scope == "executor":
                assert skipped == [True]
            assert not owner._tasks and not owner._task_counts and owner._fault is None
            assert not server._lane_busy
            if scope == "entity":
                while not server.wait_closed(0) and time.monotonic() < deadline:
                    await asyncio.sleep(0.01)
                assert server.wait_closed(0)
            assert future.done()
        finally:
            loop.set_task_factory(factory)
            await owner.shutdown_async(timeout=5)
            await client_owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_execute_capacity_is_reserved_before_goal_callback_and_rejects_extra_goal():
    async def run():
        context = Context(domain_id=232, resource_policy=ResourcePolicy(max_execute_tasks_per_server=1))
        node = context.create_node("prepared_capacity", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        entered, release = asyncio.Event(), asyncio.Event()
        decisions = []

        def decide(request):
            decisions.append(request.order)
            assert context.resource_usage()["execute_tasks"].current == 1
            return GoalResponse.ACCEPT

        async def execute(handle):
            entered.set()
            await release.wait()
            return Fibonacci.Result()

        server = ActionServer(node, Fibonacci, "/prepared_capacity", execute, goal_callback=decide)
        client = ActionClient(node, Fibonacci, "/prepared_capacity")
        owner.add_node(node)
        owner.start()
        try:
            first = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            assert first.accepted
            await asyncio.wait_for(entered.wait(), 3)
            second = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=2)), 3)
            assert not second.accepted and decisions == [1]
            assert len(owner._tasks) == 1 and owner._fault is None
            assert len(server._goals) == 1
            assert context.resource_usage()["execute_tasks"].rejects == 1
        finally:
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_task_factory_failure_before_accept_discards_request_and_restores_lane():
    async def run():
        context = Context(domain_id=221)
        node = context.create_node("prepared_factory", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        entered = []
        server = ActionServer(node, Fibonacci, "/prepared_factory", lambda handle: entered.append(handle))
        client = ActionClient(node, Fibonacci, "/prepared_factory")
        owner.add_node(node)
        owner.start()
        original = owner._start_task

        def fail(*args, **kwargs):
            # A real loop factory failure is covered separately; this injection
            # isolates the Action transaction's preparation rollback boundary.
            args[3].close()
            raise RuntimeError("injected preparation failure")

        owner._start_task = fail
        try:
            future = client.send_goal_async(Fibonacci.Goal(order=1), operation_timeout_sec=0.3)
            with pytest.raises(DclpyTimeoutError):
                await asyncio.wait_for(future, 3)
            assert not entered and not server._goals and not server._results
            assert not server._native.status_snapshot()
            assert not server._lane_busy and not server._protocol
            assert not owner._tasks and not owner._task_counts and owner._fault is None
            owner._start_task = original
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=2)), 3)
            assert handle.accepted
        finally:
            owner._start_task = original
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


@pytest.mark.parametrize("owner_kind", ["single", "async"])
@pytest.mark.parametrize("behavior", ["raises", "wrong_result", "already_terminal"])
def test_prepared_fallback_settles_callback_failure_and_preserves_committed_result(owner_kind, behavior):
    from dclpy import SingleThreadedExecutor

    async def run():
        context = Context(domain_id=222)
        node = context.create_node("prepared_fallback", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context) if owner_kind == "async" else SingleThreadedExecutor(context)
        retained = []

        def execute(handle):
            retained.append(handle)
            if behavior == "raises":
                raise RuntimeError("injected execute failure")
            if behavior == "already_terminal":
                handle.succeed(Fibonacci.Result(sequence=[31]))
            return object()

        async def execute_async(handle):
            await asyncio.sleep(0)
            return execute(handle)

        server = ActionServer(node, Fibonacci, "/prepared_fallback",
                              execute_async if owner_kind == "async" else execute)
        client = ActionClient(node, Fibonacci, "/prepared_fallback")
        owner.add_node(node)
        if owner_kind == "async":
            owner.start()

        async def drive(future):
            if owner_kind == "single":
                deadline = time.monotonic() + 3
                while not future.done() and time.monotonic() < deadline:
                    owner.spin_once(0.01)
                    await asyncio.sleep(0)
            return await asyncio.wait_for(future, 3)

        try:
            handle = await drive(client.send_goal_async(Fibonacci.Goal(order=1)))
            response = await drive(handle.get_result_async())
            expected = GoalState.SUCCEEDED if behavior == "already_terminal" else GoalState.ABORTED
            assert response.status == int(expected)
            assert response.result.sequence == ([31] if behavior == "already_terminal" else [])
            assert server._goals and retained
            assert retained[0]._cleanup_pin is None and retained[0]._fallback_payload is None
            if owner_kind == "async":
                assert owner._fault is None and not owner._tasks
        finally:
            if owner_kind == "async":
                await owner.shutdown_async(timeout=5)
            else:
                await asyncio.to_thread(owner.shutdown, timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())
