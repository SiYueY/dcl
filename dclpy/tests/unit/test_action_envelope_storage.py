import asyncio
import uuid

import pytest
from example_interfaces_dclpy.action import Fibonacci
from std_msgs_dclpy.msg import String

from _peer_setup import peer_barrier
from dclpy import (ActionClient, ActionServer, AsyncIOExecutor, Context, GoalResponse,
                   ResourceExhaustedError, ResourcePolicy, SingleThreadedExecutor)
from dclpy import _dclpy as native


def policy(total=1024, sample=128):
    return ResourcePolicy(max_sample_bytes=sample, max_control_sample_bytes=min(64, sample),
                          max_owned_payload_bytes=total, reserved_control_payload_bytes=256,
                          total_io_tickets=8, reserved_goal_cancel_tickets=4,
                          reserved_cancel_tickets=1, reserved_cancel_operations=1)


def test_owned_materialization_charges_value_and_last_reference_without_provider_pin():
    context = Context(domain_id=191, resource_policy=policy())
    frozen = context._bindings.snapshot(String, String(data="owned materialization"))
    size = frozen.measure()
    value, storage = frozen.materialize_owned()
    assert storage.bytes == size
    assert context.resource_usage()["owned_payload_bytes"].current == 2 * size
    frozen = None
    retained = storage
    storage = None
    context.shutdown(timeout=5)
    assert context.resource_usage()["owned_payload_bytes"].current == size
    assert value.data == "owned materialization"
    retained = None
    assert context.resource_usage()["owned_payload_bytes"].current == 0
    assert value.data == "owned materialization"


def test_owned_materialization_reserves_commit_scratch_before_copy_and_rolls_back():
    context = Context(domain_id=192, resource_policy=policy(512))
    frozen = context._bindings.snapshot(String, String(data="x" * 67))
    try:
        assert frozen.measure() == 100
        with pytest.raises(ResourceExhaustedError) as retained:
            frozen.materialize_owned()
        assert retained.value.__traceback__ is not None
        usage = context.resource_usage()["owned_payload_bytes"]
        assert usage.current == 100 and usage.high_watermark == 228 and usage.rejects == 1
        assert frozen.materialize().data == "x" * 67
    finally:
        frozen = None
        context.shutdown(timeout=5)
    assert context.resource_usage()["owned_payload_bytes"].current == 0


@pytest.mark.parametrize("channel", ["goal", "result", "cancel"])
def test_action_envelope_constructor_is_prepaid_and_temporary_storage_retires(channel, monkeypatch):
    context = Context(domain_id=193, resource_policy=policy())
    node = context.create_node("envelope_storage", enable_parameter_services=False, enable_parameter_events=False)
    client = ActionClient(node, Fibonacci, "/envelope_storage_absent")
    owner = SingleThreadedExecutor(context)
    owner.add_node(node)
    request_type = {"goal": Fibonacci.Impl.SendGoalService.Request,
                    "result": Fibonacci.Impl.GetResultService.Request,
                    "cancel": Fibonacci.Impl.CancelGoalService.Request}[channel]
    request_bytes = context._bindings.measure(request_type, request_type())
    original = request_type.__init__
    observed = []

    def construct(self, *args, **kwargs):
        observed.append(context.resource_usage()["owned_payload_bytes"].current)
        original(self, *args, **kwargs)

    monkeypatch.setattr(request_type, "__init__", construct)
    try:
        if channel == "goal":
            future = client.send_goal_async(Fibonacci.Goal(order=7))
            record = native._CLIENT_GOAL_RECORD_BYTES
            goal_value = context._bindings.measure(Fibonacci.Goal, Fibonacci.Goal())
        else:
            future = (client._get_result_async(uuid.uuid4()) if channel == "result" else
                      client._cancel_goal_async(uuid.uuid4()))
            record = goal_value = 0
        assert observed == [128 + record + goal_value]
        assert not future.done()
        assert context.resource_usage()["owned_payload_bytes"].current == (
            request_bytes + 128 + native._TOMBSTONE_BYTES + record)
        future.cancel()
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)
    assert context.resource_usage()["owned_payload_bytes"].current == 0


def test_goal_materialization_quota_failure_precedes_envelope_and_retires_record(monkeypatch):
    context = Context(domain_id=194, resource_policy=policy(512))
    node = context.create_node("envelope_preflight_failure", enable_parameter_services=False,
                               enable_parameter_events=False)
    client = ActionClient(node, Fibonacci, "/envelope_preflight_failure")
    owner = SingleThreadedExecutor(context)
    owner.add_node(node)
    filler = context._bindings.snapshot(String, String(data="x" * 31))

    def forbidden(*args, **kwargs):
        raise AssertionError("Envelope construction must follow paid Goal materialization")

    monkeypatch.setattr(Fibonacci.Impl.SendGoalService.Request, "__init__", forbidden)
    try:
        with pytest.raises(ResourceExhaustedError) as retained:
            client.send_goal_async(Fibonacci.Goal(), feedback_callback=lambda value: None)
        assert retained.value.__traceback__ is not None
        assert not client._records and not client._feedback_callbacks and not owner._operations
        assert owner._dispatcher is None
        usage = context.resource_usage()
        assert usage["owned_payload_bytes"].current == 64
        assert usage["goal_records"].current == 0 and usage["goal_records"].high_watermark == 1
        assert usage["io_tickets"].current == usage["pending_operations"].current == 0
    finally:
        filler = None
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_default_envelope_over_sample_limit_rejects_before_goal_field_copy(monkeypatch):
    context = Context(domain_id=195, resource_policy=policy(512, 16))
    node = context.create_node("envelope_limit", enable_parameter_services=False, enable_parameter_events=False)
    client = ActionClient(node, Fibonacci, "/envelope_limit")
    owner = SingleThreadedExecutor(context)
    owner.add_node(node)
    request_type = Fibonacci.Impl.SendGoalService.Request
    original = request_type.goal
    assignments = []

    def assign(self, value):
        assignments.append(True)
        original.fset(self, value)

    monkeypatch.setattr(request_type, "goal", property(original.fget, assign))
    try:
        with pytest.raises(ResourceExhaustedError):
            client.send_goal_async(Fibonacci.Goal())
        assert not assignments and not owner._operations and owner._dispatcher is None
        assert context.resource_usage()["owned_payload_bytes"].current == 0
        assert context.resource_usage()["goal_records"].current == 0
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_goal_input_is_captured_before_envelope_conversion_and_caller_mutation():
    async def run():
        context, remote = Context(domain_id=196, resource_policy=policy()), Context(domain_id=196)
        receiver = context.create_node("envelope_snapshot_client", enable_parameter_services=False,
                                       enable_parameter_events=False)
        sender = remote.create_node("envelope_snapshot_server", enable_parameter_services=False,
                                     enable_parameter_events=False)
        owner, peer = AsyncIOExecutor(context), AsyncIOExecutor(remote)
        seen = []

        def reject(goal):
            seen.append(goal.order)
            return GoalResponse.REJECT

        ActionServer(sender, Fibonacci, "/envelope_snapshot", lambda handle: Fibonacci.Result(), goal_callback=reject)
        client = ActionClient(receiver, Fibonacci, "/envelope_snapshot")
        establish = peer_barrier(receiver, sender, "/envelope_snapshot_setup")
        owner.add_node(receiver)
        peer.add_node(sender)
        owner.start()
        peer.start()
        try:
            await establish()
            goal = Fibonacci.Goal(order=7)
            future = client.send_goal_async(goal)
            goal.order = 99
            handle = await asyncio.wait_for(future, 5)
            assert not handle.accepted and seen == [7]
            assert context.resource_usage()["goal_records"].current == 0
            assert context.resource_usage()["owned_payload_bytes"].current == native._TOMBSTONE_BYTES
            assert owner._fault is peer._fault is None
        finally:
            await owner.shutdown_async(timeout=5)
            await peer.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)
            await remote.shutdown_async(timeout=5)

    asyncio.run(run())


@pytest.mark.parametrize("phase", ["constructor", "field", "snapshot"])
def test_envelope_failure_preserves_original_error_and_clears_all_internal_storage(phase, monkeypatch):
    context = Context(domain_id=198, resource_policy=policy())
    node = context.create_node("envelope_failure_cleanup", enable_parameter_services=False,
                               enable_parameter_events=False)
    client = ActionClient(node, Fibonacci, "/envelope_failure_cleanup")
    owner = SingleThreadedExecutor(context)
    owner.add_node(node)
    request_type = Fibonacci.Impl.SendGoalService.Request

    def fail(*args, **kwargs):
        raise MemoryError("envelope " + phase)

    if phase == "constructor":
        monkeypatch.setattr(request_type, "__init__", fail)
    elif phase == "field":
        original = request_type.goal
        monkeypatch.setattr(request_type, "goal", property(original.fget, fail))
    else:
        original = context._bindings

        class Bindings:
            def __getattr__(self, name):
                return getattr(original, name)

            def snapshot(self, message_type, value):
                if message_type is request_type:
                    fail()
                return original.snapshot(message_type, value)

        context._bindings = Bindings()
    try:
        with pytest.raises(MemoryError, match="envelope " + phase) as retained:
            client.send_goal_async(Fibonacci.Goal(), feedback_callback=lambda value: None)
        assert retained.value.__traceback__ is not None
        assert not client._records and not client._feedback_callbacks and not owner._operations
        assert owner._dispatcher is None
        for kind in ("owned_payload_bytes", "goal_records", "pending_operations", "io_tickets"):
            assert context.resource_usage()[kind].current == 0
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)
