import asyncio
import gc
import weakref

import pytest

from dclpy import (
    Context,
    ExecutorStoppedError,
    Future,
    ResourceExhaustedError,
    ResourcePolicy,
    SingleThreadedExecutor,
)


def test_callback_slots_span_capture_and_owner_delivery_and_are_shared():
    context = Context(domain_id=203, resource_policy=ResourcePolicy(max_future_callbacks=2))
    owner = SingleThreadedExecutor(context)
    try:
        first, second = Future(executor=owner), Future(executor=owner)
        called = []

        def callback(done):
            called.append(done.result())

        first.add_done_callback(callback)
        first.add_done_callback(callback)
        with pytest.raises(ResourceExhaustedError):
            second.add_done_callback(callback)
        assert first.remove_done_callback(callback) == 2
        assert context.resource_usage()["future_callbacks"].current == 0
        first.add_done_callback(callback)
        second.add_done_callback(callback)
        first.set_result(1)
        second.set_result(2)
        assert not owner._futures
        assert called == []
        assert first.remove_done_callback(callback) == 0
        assert context.resource_usage()["future_callbacks"].current == 2
        with pytest.raises(ResourceExhaustedError):
            first.add_done_callback(callback)
        owner.spin_once(0)
        assert called == [1, 2]
        count = context.resource_usage()["future_callbacks"]
        assert (count.current, count.high_watermark, count.rejects) == (0, 2, 2)

        def failing(done):
            raise RuntimeError("application callback failed")

        first.add_done_callback(failing)
        owner.spin_once(0)
        assert context.resource_usage()["future_callbacks"].current == 0
        owner.shutdown(timeout=5)
        with pytest.raises(ExecutorStoppedError):
            first.add_done_callback(callback)
        assert context.resource_usage()["future_callbacks"].current == 0
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_owner_retires_terminal_futures_without_retaining_results():
    context = Context(domain_id=204)
    owner = SingleThreadedExecutor(context)
    try:
        for number in range(100):
            future = Future(executor=owner)
            future.set_result(number)
        reference = weakref.ref(future)
        del future
        gc.collect()
        assert reference() is None
        assert not owner._futures
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_await_bridge_limits_share_operation_capacity_and_retire_independently():
    context = Context(domain_id=205, resource_policy=ResourcePolicy(
        max_await_bridges_per_future=1, max_pending_operations=6,
        max_pending_operations_per_entity=1, reserved_control_operations=4,
        reserved_cancel_operations=1, total_io_tickets=8,
        reserved_goal_cancel_tickets=4, reserved_cancel_tickets=1,
    ))
    owner = SingleThreadedExecutor(context)

    async def run():
        first, second, third = (Future(executor=owner) for _ in range(3))
        one = asyncio.create_task(first._wait_async())
        await asyncio.sleep(0)
        with pytest.raises(ResourceExhaustedError):
            await first
        two = asyncio.create_task(second._wait_async())
        await asyncio.sleep(0)
        with pytest.raises(ResourceExhaustedError):
            await third
        assert context.resource_usage()["await_bridges"].current == 2
        assert context.resource_usage()["pending_operations"].current == 2
        one.cancel()
        with pytest.raises(asyncio.CancelledError):
            await one
        assert not first.done()
        assert context.resource_usage()["pending_operations"].current == 1
        three = asyncio.create_task(third._wait_async())
        await asyncio.sleep(0)
        second.set_result("response")
        assert await two == "response"
        third.set_exception(ValueError("failed operation"))
        with pytest.raises(ValueError, match="failed operation"):
            await three
        first.cancel()
        usage = context.resource_usage()
        assert usage["await_bridges"].current == 0
        assert usage["await_bridges"].high_watermark == 2
        assert usage["await_bridges"].rejects == 2
        assert usage["pending_operations"].current == 0
        assert usage["pending_operations"].rejects == 1

    try:
        asyncio.run(run())
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_closed_bridge_scheduling_retires_once_before_waiter_cleanup():
    context = Context(domain_id=206)
    owner = SingleThreadedExecutor(context)
    future = Future(executor=owner)
    loop = asyncio.new_event_loop()
    waiter = loop.create_task(future._wait_async())
    loop.run_until_complete(asyncio.sleep(0))
    original = loop.call_soon_threadsafe

    def closed(*args, **kwargs):
        raise RuntimeError("Event loop is closed")

    try:
        loop.call_soon_threadsafe = closed
        future.set_result(9)
        assert context.resource_usage()["await_bridges"].current == 0
        assert context.resource_usage()["pending_operations"].current == 0
    finally:
        loop.call_soon_threadsafe = original
        waiter.cancel()
        loop.run_until_complete(asyncio.gather(waiter, return_exceptions=True))
        loop.close()
        assert context.resource_usage()["await_bridges"].current == 0
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_cleared_late_delivery_handle_retires_before_waiting_task():
    context = Context(domain_id=207)
    owner = SingleThreadedExecutor(context)
    future = Future(executor=owner)
    loop = asyncio.new_event_loop()
    waiter = loop.create_task(future._wait_async())
    loop.run_until_complete(asyncio.sleep(0))
    original = loop.call_soon_threadsafe
    handles = []

    def capture(*args, **kwargs):
        handle = original(*args, **kwargs)
        handles.append(handle)
        return handle

    try:
        loop.call_soon_threadsafe = capture
        future.set_result(9)
        assert not waiter.done()
        assert context.resource_usage()["pending_operations"].current == 1
        # loop.close() clears queued Handles in the same way. Keep the loop
        # usable to clean up the deliberately still-pending application Task.
        handles.pop().cancel()
        gc.collect()
        assert not waiter.done()
        assert context.resource_usage()["await_bridges"].current == 0
        assert context.resource_usage()["pending_operations"].current == 0
    finally:
        loop.call_soon_threadsafe = original
        waiter.cancel()
        loop.run_until_complete(asyncio.gather(waiter, return_exceptions=True))
        loop.close()
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_await_bridge_competes_with_native_response_wait_not_just_other_bridges():
    from std_srvs_dclpy.srv import Trigger

    context = Context(domain_id=208, resource_policy=ResourcePolicy(
        max_pending_operations=6, max_pending_operations_per_entity=1,
        reserved_control_operations=4, reserved_cancel_operations=1,
        total_io_tickets=8, reserved_goal_cancel_tickets=4, reserved_cancel_tickets=1,
    ))
    node = context.create_node("bridge_operation_budget", enable_parameter_services=False,
                               enable_parameter_events=False)
    client = node.create_client(Trigger, "/bridge_operation_absent")
    owner = SingleThreadedExecutor(context)
    owner.add_node(node)
    response = client.call_async(Trigger.Request())

    async def run():
        awaiting = asyncio.create_task(response._wait_async())
        await asyncio.sleep(0)
        other = Future(executor=owner)
        with pytest.raises(ResourceExhaustedError):
            await other
        assert not response.done()
        assert context.resource_usage()["pending_operations"].current == 2
        awaiting.cancel()
        with pytest.raises(asyncio.CancelledError):
            await awaiting
        assert not response.done()
        assert context.resource_usage()["pending_operations"].current == 1
        response.cancel()
        other.cancel()

    try:
        asyncio.run(run())
    finally:
        owner.shutdown(timeout=5)
        assert context.resource_usage()["pending_operations"].current == 0
        context.shutdown(timeout=5)
