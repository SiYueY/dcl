"""S3-06 acceptance tests: leases, Future, SingleThreadedExecutor, AsyncIOExecutor, NativeIoDispatcher.

Compatible with CPython 3.10 (Humble) through 3.12+ (Jazzy).
"""
from __future__ import annotations

import asyncio
import threading
import time
import pytest

from dclpy import (
    ActionClient,
    ActionServer,
    AsyncIOExecutor,
    Context,
    Node,
    SingleThreadedExecutor,
)
from dclpy.executors import ExecutorState
from dclpy.exceptions import DclpyTimeoutError, InvalidStateError, ResourceExhaustedError
from example_interfaces_dclpy.action import Fibonacci
from std_msgs_dclpy.msg import String


def test_dynamic_subscription_lifecycle_retires_leases_and_records():
    async def run():
        context = Context(domain_id=191)
        node = Node(
            "s306_cleanup",
            context=context,
            enable_parameter_services=False,
            enable_parameter_events=False,
        )
        executor = AsyncIOExecutor(context)
        executor.add_node(node)
        executor.start()
        try:
            for _ in range(15):
                sub = node.create_subscription(String, "/s306_cleanup_topic", lambda _: None, 1)
                sub.close()
                deadline = time.monotonic() + 2.0
                while sub in executor._records and time.monotonic() < deadline:
                    await asyncio.sleep(0.01)
                assert sub.wait_closed(0)
                assert not node._entities and not executor._records
                assert sub._owner is None
        finally:
            await executor.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_owner_thread_affinity_and_self_shutdown_rejected():
    async def run():
        context = Context(domain_id=192)
        node = Node("s306_owner", context=context)
        executor = AsyncIOExecutor(context)
        received = asyncio.Event()
        callback_threads = []

        async def callback(message):
            callback_threads.append(threading.get_ident())
            with pytest.raises(InvalidStateError):
                await executor.shutdown_async()
            assert executor.state is ExecutorState.RUNNING
            with pytest.raises(InvalidStateError):
                await context.shutdown_async()
            assert context.ok()
            received.set()

        node.create_subscription(String, "/s306_owner_topic", callback, 10)
        pub = node.create_publisher(String, "/s306_owner_topic", 10)
        executor.add_node(node)
        executor.start()
        try:
            deadline = time.monotonic() + 5.0
            while not received.is_set() and time.monotonic() < deadline:
                await pub.publish_async(String(data="owner_loop"))
                await asyncio.sleep(0.05)
            assert received.is_set()
            assert set(callback_threads) == {threading.get_ident()}
            assert await executor.shutdown_async(timeout=5)
            assert executor._wait_thread.is_alive() is False
        finally:
            await executor.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_shutdown_timeout_keeps_work_lease_and_shielded_drain():
    async def run():
        context = Context(domain_id=193)
        node = Node("s306_drain", context=context)
        executor = AsyncIOExecutor(context, max_callback_tasks=1)
        started, cleaning, release = asyncio.Event(), asyncio.Event(), asyncio.Event()

        async def callback(_message):
            started.set()
            try:
                await asyncio.Event().wait()
            finally:
                cleaning.set()
                await release.wait()

        sub = node.create_subscription(String, "/s306_drain_topic", callback, 10)
        pub = node.create_publisher(String, "/s306_drain_topic", 10)
        executor.add_node(node)
        executor.start()
        try:
            deadline = time.monotonic() + 5.0
            while not started.is_set() and time.monotonic() < deadline:
                await pub.publish_async(String(data="task"))
                await asyncio.sleep(0.05)
            assert started.is_set()
            sub.close()
            with pytest.raises(DclpyTimeoutError):
                await executor.shutdown_async(timeout=0.02)
            await asyncio.wait_for(cleaning.wait(), 5.0)
            drain = executor._drain_task
            assert not sub.wait_closed(0)
            assert executor.state is ExecutorState.STOPPING
            release.set()
            assert await executor.shutdown_async(timeout=5)
            assert executor._drain_task is drain
            assert sub.wait_closed(1)
        finally:
            release.set()
            await executor.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_callback_saturation_does_not_block_native_io_completion():
    async def run():
        context = Context(domain_id=194)
        node = Node("s306_cap", context=context)
        executor = AsyncIOExecutor(context, max_callback_tasks=1)
        matched, first, release = asyncio.Event(), asyncio.Event(), asyncio.Event()
        messages = []

        async def callback(message):
            if message.data == "discovery":
                matched.set()
                return
            messages.append(message.data)
            first.set()
            await release.wait()

        node.create_subscription(String, "/s306_cap_topic", callback, 10)
        pub = node.create_publisher(String, "/s306_cap_topic", 10)
        executor.add_node(node)
        executor.start()
        try:
            deadline = time.monotonic() + 5.0
            while not matched.is_set() and time.monotonic() < deadline:
                await pub.publish_async(String(data="discovery"))
                await asyncio.sleep(0.05)
            assert matched.is_set()
            for v in ("one", "two", "three"):
                await pub.publish_async(String(data=v))
            await asyncio.wait_for(first.wait(), 5.0)
            await asyncio.sleep(0.05)
            assert messages == ["one"]
            # Blocked user task must NOT stall native I/O completion!
            assert await asyncio.wait_for(pub.publish_async(String(data="four")), 2.0) is None
            release.set()
            deadline2 = time.monotonic() + 5.0
            while len(messages) != 4 and time.monotonic() < deadline2:
                await asyncio.sleep(0.01)
            assert messages == ["one", "two", "three", "four"]
        finally:
            release.set()
            await executor.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_context_shutdown_joins_two_owners_on_separate_event_loops():
    async def run():
        foreign = asyncio.new_event_loop()
        ready = threading.Event()

        def foreign_main():
            asyncio.set_event_loop(foreign)
            foreign.call_soon(ready.set)
            foreign.run_forever()

        thread = threading.Thread(target=foreign_main, name="s306-foreign-loop")
        thread.start()
        await asyncio.to_thread(ready.wait)

        context = Context(domain_id=195)
        local_owner = AsyncIOExecutor(context)
        foreign_owner = AsyncIOExecutor(context, loop=foreign)
        local_node = Node("local_owner", context=context)
        foreign_node = Node("foreign_owner", context=context)
        local_pub = local_node.create_publisher(String, "/s306_local_topic", 10)
        foreign_pub = foreign_node.create_publisher(String, "/s306_foreign_topic", 10)
        local_owner.add_node(local_node)
        foreign_owner.add_node(foreign_node)
        local_owner.start()

        async def start_foreign():
            foreign_owner.start()

        await asyncio.wrap_future(asyncio.run_coroutine_threadsafe(start_foreign(), foreign))
        called = []
        try:
            lf = local_pub.publish_async(String(data="local"))
            ff = foreign_pub.publish_async(String(data="foreign"))
            lf.add_done_callback(lambda _f: called.append(("local", threading.get_ident())))
            ff.add_done_callback(lambda _f: called.append(("foreign", threading.get_ident())))
            assert await context.shutdown_async(timeout=5)
            assert lf.done() and ff.done()
            assert local_owner.state is foreign_owner.state is ExecutorState.STOPPED
            assert set(called) == {("local", threading.get_ident()), ("foreign", thread.ident)}
            assert local_pub.wait_closed(0) and foreign_pub.wait_closed(0)
        finally:
            await context.shutdown_async(timeout=5)
            foreign.call_soon_threadsafe(foreign.stop)
            await asyncio.to_thread(thread.join)
            foreign.close()

    asyncio.run(run())


def test_sync_shutdown_after_single_threaded_executor_and_async_action_work_lease():
    # 1. Synchronous Context.shutdown() with SingleThreadedExecutor idle.
    ctx = Context(domain_id=196)
    node = Node("s306_sync_shutdown", context=ctx)
    exec_sync = SingleThreadedExecutor(ctx)
    exec_sync.add_node(node)
    pub = node.create_publisher(String, "/s306_sync_topic", 10)
    fut = pub.publish_async(String(data="queued"))
    assert ctx.shutdown(timeout=5)
    assert fut.done()
    assert exec_sync.state is ExecutorState.STOPPED
    assert pub.wait_closed(0)

    # 2. Async action execution retains work lease until terminal cleanup.
    async def run_action():
        context = Context(domain_id=197)
        srv_node = Node("s306_fib_srv", context=context)
        cli_node = Node("s306_fib_cli", context=context)
        release = asyncio.Event()

        async def execute(handle):
            await release.wait()
            handle.succeed(Fibonacci.Result(sequence=[0, 1, 1]))
            return Fibonacci.Result(sequence=[0, 1, 1])

        ActionServer(srv_node, Fibonacci, "/s306_fib", execute)
        client = ActionClient(cli_node, Fibonacci, "/s306_fib")
        executor = AsyncIOExecutor(context)
        executor.add_node(srv_node)
        executor.add_node(cli_node)
        executor.start()
        try:
            goal = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=2)), 5.0)
            res_fut = goal.get_result_async()
            await asyncio.sleep(0.05)
            assert not res_fut.done()
            release.set()
            wrapped = await asyncio.wait_for(res_fut, 5.0)
            assert wrapped.status == 4  # SUCCEEDED
            assert list(wrapped.result.sequence) == [0, 1, 1]
            assert await executor.shutdown_async(timeout=5)
        finally:
            release.set()
            await executor.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run_action())
