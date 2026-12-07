import asyncio
import uuid

import pytest
from example_interfaces_dclpy.action import Fibonacci
from std_msgs_dclpy.msg import Int8
from std_srvs_dclpy.srv import Trigger

from dclpy import (ActionClient, AsyncIOExecutor, Context, ExecutorStoppedError,
                   InvalidStateError, SingleThreadedExecutor)


class Bindings:
    def __init__(self, original):
        self.original = original
        self.snapshots = 0

    def __getattr__(self, name):
        return getattr(self.original, name)

    def snapshot(self, *args):
        self.snapshots += 1
        raise AssertionError("Rejected admission must precede Provider snapshot")


def operations(node):
    publisher = node.create_publisher(Int8, "/admission_topic", 1)
    client = node.create_client(Trigger, "/admission_service")
    action = ActionClient(node, Fibonacci, "/admission_action")
    identifier = uuid.uuid4()
    return {
        "publish": lambda: publisher.publish_async(Int8()),
        "service": lambda: client.call_async(Trigger.Request()),
        "goal": lambda: action.send_goal_async(Fibonacci.Goal()),
        "result": lambda: action._get_result_async(identifier),
        "cancel": lambda: action._cancel_goal_async(identifier),
    }


@pytest.mark.parametrize("channel", ["publish", "service", "goal", "result", "cancel"])
@pytest.mark.parametrize("state", ["detached", "stopping", "stopped"])
def test_unavailable_owner_rejects_before_snapshot_or_goal_record(channel, state):
    context = Context(domain_id=179)
    node = context.create_node("outbound_admission", enable_parameter_services=False,
                               enable_parameter_events=False)
    calls = operations(node)
    owner = SingleThreadedExecutor(context)
    if state != "detached":
        owner.add_node(node)
        if state == "stopped":
            owner.shutdown(timeout=5)
        else:
            owner.request_shutdown()
    context._bindings = Bindings(context._bindings)
    try:
        expected = ExecutorStoppedError if state == "stopping" else InvalidStateError
        with pytest.raises(expected):
            calls[channel]()
        assert context._bindings.snapshots == 0
        assert not owner._operations
        for kind in ("owned_payload_bytes", "goal_records", "pending_operations", "io_tickets"):
            usage = context.resource_usage()[kind]
            assert usage.current == usage.high_watermark == 0
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


@pytest.mark.parametrize("channel", ["publish", "service", "goal", "result", "cancel"])
def test_async_owner_requires_start_before_snapshot(channel):
    async def run():
        context = Context(domain_id=180)
        node = context.create_node("outbound_async_unstarted", enable_parameter_services=False,
                                   enable_parameter_events=False)
        calls = operations(node)
        owner = AsyncIOExecutor(context)
        owner.add_node(node)
        context._bindings = Bindings(context._bindings)
        try:
            with pytest.raises(InvalidStateError, match="started executor"):
                calls[channel]()
            assert context._bindings.snapshots == 0
            assert not owner._operations and owner._dispatcher is None
            for kind in ("owned_payload_bytes", "goal_records", "pending_operations", "io_tickets"):
                usage = context.resource_usage()[kind]
                assert usage.current == usage.high_watermark == 0
        finally:
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


@pytest.mark.parametrize("channel", ["publish", "service", "goal", "result", "cancel"])
def test_single_threaded_created_owner_accepts_bounded_outbound_work(channel):
    context = Context(domain_id=181)
    node = context.create_node("outbound_single_created", enable_parameter_services=False,
                               enable_parameter_events=False)
    calls = operations(node)
    owner = SingleThreadedExecutor(context)
    owner.add_node(node)
    try:
        assert owner.state.name == "CREATED"
        future = calls[channel]()
        assert owner.state.name == "CREATED"
        assert context.resource_usage()["owned_payload_bytes"].high_watermark > 0
        future.cancel()
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)
    for kind in ("owned_payload_bytes", "goal_records", "pending_operations", "io_tickets"):
        assert context.resource_usage()[kind].current == 0


@pytest.mark.parametrize("channel", ["publish", "service", "result", "cancel"])
def test_snapshot_and_submission_share_attachment_admission_domain(channel):
    import threading

    context = Context(domain_id=182)
    node = context.create_node("outbound_atomic_snapshot", enable_parameter_services=False,
                               enable_parameter_events=False)
    calls = operations(node)
    owner = SingleThreadedExecutor(context)
    owner.add_node(node)
    original = context._bindings
    entered, release, observed = threading.Event(), threading.Event(), threading.Event()
    errors, futures, lock_available = [], [], []

    class PausedBindings:
        def __getattr__(self, name):
            return getattr(original, name)

        def snapshot(self, *args):
            entered.set()
            assert release.wait(5)
            return original.snapshot(*args)

    context._bindings = PausedBindings()

    def send():
        try:
            futures.append(calls[channel]())
        except BaseException as error:
            errors.append(error)

    def stop():
        try:
            assert entered.wait(5)
            acquired = owner._lock.acquire(blocking=False)
            lock_available.append(acquired)
            if acquired:
                owner._lock.release()
            observed.set()
            owner.request_shutdown()
        except BaseException as error:
            errors.append(error)

    sender, stopper = threading.Thread(target=send), threading.Thread(target=stop)
    sender.start()
    stopper.start()
    try:
        assert observed.wait(5)
        assert lock_available == [False]
    finally:
        release.set()
        sender.join(5)
        stopper.join(5)
        assert not sender.is_alive() and not stopper.is_alive()
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)
    assert not errors and len(futures) == 1 and futures[0].done()
    assert context.resource_usage()["owned_payload_bytes"].current == 0
    assert context.resource_usage()["pending_operations"].current == 0


def test_expired_idle_client_cache_is_retired_before_new_snapshot(monkeypatch):
    import dclpy._tracking as tracking
    from dclpy import ResourcePolicy

    context = Context(domain_id=183, resource_policy=ResourcePolicy(
        max_sample_bytes=128, max_control_sample_bytes=64, max_owned_payload_bytes=768,
        reserved_control_payload_bytes=256, total_io_tickets=8, reserved_goal_cancel_tickets=4,
        reserved_cancel_tickets=1, reserved_cancel_operations=1, tombstone_ttl_sec=1.0))
    node = context.create_node("outbound_expired_cache", enable_parameter_services=False,
                               enable_parameter_events=False)
    owner = SingleThreadedExecutor(context)
    client = node.create_client(Trigger, "/outbound_expired_cache")
    owner.add_node(node)
    now = [100.0]
    monkeypatch.setattr(tracking, "monotonic", lambda: now[0])
    for identifier in range(4):
        client._tombstone(identifier)
    used = context.resource_usage()["owned_payload_bytes"].current
    fillers = [context._bindings.snapshot(Int8, Int8()) for _ in range(512 - used)]
    try:
        assert context.resource_usage()["owned_payload_bytes"].current == 512
        now[0] = 102.0
        future = client.call_async(Trigger.Request())
        assert not future.done()
        assert context.resource_usage()["tombstones"].current == 0
        assert context.resource_usage()["owned_payload_bytes"].rejects == 0
        future.cancel()
    finally:
        fillers.clear()
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)
    assert context.resource_usage()["owned_payload_bytes"].current == 0
