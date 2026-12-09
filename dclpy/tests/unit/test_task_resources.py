import asyncio
import inspect
import struct

import pytest
from std_msgs_dclpy.msg import String
from std_srvs_dclpy.srv import Trigger

from dclpy import (
    AsyncIOExecutor,
    Context,
    InvalidArgumentError,
    InvalidStateError,
    ResourceExhaustedError,
    ResourcePolicy,
)


def test_task_limits_capture_policy_and_metrics_preserve_unobserved_peaks_across_owners():
    async def run():
        context = Context(domain_id=220, resource_policy=ResourcePolicy(
            max_callback_tasks=1, max_service_tasks_per_service=2, max_execute_tasks_per_server=3,
        ))
        first = AsyncIOExecutor(context, asyncio.get_running_loop())
        second = AsyncIOExecutor(context, None, 2, 4, 5)
        assert first._limits == {"general": 1, "service": 2, "execute": 3}
        assert second._limits == {"general": 2, "service": 4, "execute": 5}
        node = context.create_node("task_metrics", enable_parameter_services=False,
                                   enable_parameter_events=False)
        entity = node.create_subscription(String, "/task_metrics", lambda value: None, 1)
        release = asyncio.Event()

        async def callback():
            await release.wait()

        try:
            first._schedule_action_feedback(entity, callback())
            second._schedule_action_feedback(entity, callback())
            second._schedule_action_feedback(entity, callback())
            dropped = callback()
            first._schedule_action_feedback(entity, dropped)
            assert inspect.getcoroutinestate(dropped) == inspect.CORO_CLOSED
            # Do not query resource_usage while the slots are occupied: the
            # counter must retain the peak without relying on polling.
            release.set()
            while first._tasks or second._tasks:
                await asyncio.sleep(0)
            counter = context.resource_usage()["callback_tasks"]
            assert (counter.current, counter.high_watermark, counter.drops) == (0, 3, 1)
            assert not first._task_counts and not second._task_counts
        finally:
            release.set()
            await first.shutdown_async(timeout=5)
            await second.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


@pytest.mark.parametrize("value", [True, False, 0, -1, 1.0, 1 << (8 * struct.calcsize("P"))])
def test_task_capacity_rejects_non_size_t_values(value):
    async def run():
        context = Context(domain_id=221)
        try:
            for name in ("max_callback_tasks", "max_service_tasks_per_service", "max_execute_tasks_per_server"):
                with pytest.raises(InvalidArgumentError):
                    AsyncIOExecutor(context, **{name: value})
        finally:
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_task_factory_failure_and_cancel_before_first_step_release_slots_and_coroutines():
    async def run():
        context = Context(domain_id=222)
        owner = AsyncIOExecutor(context)
        node = context.create_node("task_retirement", enable_parameter_services=False,
                                   enable_parameter_events=False)
        entity = node.create_subscription(String, "/task_retirement", lambda value: None, 1)
        loop = asyncio.get_running_loop()
        original = loop.get_task_factory()
        entered = []

        async def callback():
            entered.append(True)

        def refused(*args, **kwargs):
            raise RuntimeError("factory refusal")

        try:
            failed = callback()
            loop.set_task_factory(refused)
            with pytest.raises(RuntimeError, match="factory refusal"):
                owner._schedule_action_feedback(entity, failed)
            loop.set_task_factory(original)
            assert inspect.getcoroutinestate(failed) == inspect.CORO_CLOSED
            assert not owner._tasks and not owner._task_counts
            assert context.resource_usage()["callback_tasks"].current == 0
            canceled = callback()
            owner._schedule_action_feedback(entity, canceled)
            task = next(iter(owner._tasks))
            task.cancel()
            while owner._tasks:
                await asyncio.sleep(0)
            owner._task_done(task)  # Late duplicate observation cannot refund twice.
            assert not entered
            assert inspect.getcoroutinestate(canceled) == inspect.CORO_CLOSED
            assert not owner._task_counts and entity._native.quiescent()
            counter = context.resource_usage()["callback_tasks"]
            assert counter.current == 0 and counter.high_watermark == 1
        finally:
            loop.set_task_factory(original)
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


@pytest.mark.skipif(not hasattr(asyncio, "eager_task_factory"), reason="CPython 3.12 eager Task factory")
def test_eager_task_does_not_enter_user_code_before_registry_and_done_observer():
    async def run():
        context = Context(domain_id=223)
        owner = AsyncIOExecutor(context)
        node = context.create_node("eager_task", enable_parameter_services=False,
                                   enable_parameter_events=False)
        entity = node.create_subscription(String, "/eager_task", lambda value: None, 1)
        loop = asyncio.get_running_loop()
        original = loop.get_task_factory()
        entered = asyncio.Event()

        async def callback():
            assert owner._is_managed_current_task()
            with pytest.raises(InvalidStateError, match="Managed Task"):
                await owner.shutdown_async(timeout=0)
            entered.set()

        try:
            loop.set_task_factory(asyncio.eager_task_factory)
            owner._schedule_action_feedback(entity, callback())
            assert not entered.is_set()
            await asyncio.wait_for(entered.wait(), 2)
            while owner._tasks:
                await asyncio.sleep(0)
            assert not owner._task_counts
        finally:
            loop.set_task_factory(original)
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_saturated_service_is_not_restored_using_general_callback_capacity():
    async def run():
        context = Context(domain_id=224, resource_policy=ResourcePolicy(max_service_tasks_per_service=1))
        node = context.create_node("service_task_limit", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        started, release = asyncio.Event(), asyncio.Event()
        calls = []

        async def callback(request, response):
            calls.append(True)
            started.set()
            await release.wait()
            response.success = True
            return response

        server = node.create_service(Trigger, "/service_task_limit", callback)
        client = node.create_client(Trigger, "/service_task_limit")
        owner.add_node(node)
        owner.start()
        try:
            first = client.call_async(Trigger.Request())
            second = client.call_async(Trigger.Request())
            await asyncio.wait_for(started.wait(), 3)
            await asyncio.sleep(0.03)
            assert calls == [True]
            record = owner._records[server]
            assert record.registration is None
            owner._restore_registrations()
            assert record.registration is None
            assert context.resource_usage()["service_tasks"].current == 1
            release.set()
            assert (await asyncio.wait_for(first, 3)).success
            assert (await asyncio.wait_for(second, 3)).success
            while owner._tasks:
                await asyncio.sleep(0)
            counter = context.resource_usage()["service_tasks"]
            assert counter.current == 0 and counter.high_watermark == 1
            assert not owner._task_counts
        finally:
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_execute_task_cancel_before_start_retires_registry_and_execute_counter():
    from example_interfaces_dclpy.action import Fibonacci as Move

    from dclpy import ActionServer

    async def run():
        context = Context(domain_id=225, resource_policy=ResourcePolicy(max_execute_tasks_per_server=1))
        node = context.create_node("execute_slot", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        server = ActionServer(node, Move, "/execute_slot", lambda handle: Move.Result())
        completed = []
        server._finish_execute = lambda handle, result, error, **kwargs: completed.append((handle, error))
        entered = []

        async def execute():
            entered.append(True)

        try:
            from types import SimpleNamespace

            handle = SimpleNamespace()
            server._execute_callback = lambda handle: execute()
            resolve = owner._prepare_action_execute(server, handle, server._native.work_lease())
            first = next(iter(owner._tasks.values()))[3]
            resolve(True)
            with pytest.raises(ResourceExhaustedError):
                owner._prepare_action_execute(server, SimpleNamespace(), server._native.work_lease())
            task = next(iter(owner._tasks))
            owner._cancel_requested.add(task)
            task.cancel()
            while owner._tasks:
                await asyncio.sleep(0)
            assert not entered and not owner._cancel_requested and not owner._task_counts
            assert inspect.getcoroutinestate(first) == inspect.CORO_CLOSED
            assert completed[0][0] is handle and isinstance(completed[0][1], asyncio.CancelledError)
            counter = context.resource_usage()["execute_tasks"]
            assert (counter.current, counter.high_watermark, counter.rejects) == (0, 1, 1)
            assert server._native.quiescent()
        finally:
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())
