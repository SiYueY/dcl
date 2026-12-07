"""Run against the separately installed variable-size resource_probe Provider."""
import pytest
from dcl_resource_probe_dclpy.action import ByteGoal

from dclpy import (ActionClient, Context, ResourceExhaustedError, ResourcePolicy,
                   SingleThreadedExecutor)
from dclpy import _dclpy as native


@pytest.mark.parametrize("offset", [-1, 0, 1, 384])
def test_dynamic_goal_envelope_boundary_is_measured_before_field_copy(offset, monkeypatch):
    context = Context(domain_id=197, resource_policy=ResourcePolicy(
        max_sample_bytes=128, max_control_sample_bytes=64, max_owned_payload_bytes=4096,
        reserved_control_payload_bytes=1024, total_io_tickets=8, reserved_goal_cancel_tickets=4,
        reserved_cancel_tickets=1, reserved_cancel_operations=1))
    node = context.create_node("dynamic_envelope_preflight", enable_parameter_services=False,
                               enable_parameter_events=False)
    client = ActionClient(node, ByteGoal, "/dynamic_envelope_preflight_absent")
    owner = SingleThreadedExecutor(context)
    owner.add_node(node)
    request_type = ByteGoal.Impl.SendGoalService.Request
    empty = request_type()
    default_bytes = context._bindings.measure(request_type, empty)
    default_goal_bytes = context._bindings.measure(ByteGoal.Goal, empty.goal)
    empty = None
    length = 128 - default_bytes + offset
    assert length >= 0
    goal = ByteGoal.Goal(data="x" * length)
    goal_bytes = context._bindings.measure(ByteGoal.Goal, goal)
    # Independent native constructor/measurement oracle, outside runtime work.
    direct = request_type(goal=goal)
    expected = context._bindings.measure(request_type, direct)
    direct = None
    assert expected == default_bytes - default_goal_bytes + goal_bytes
    original = request_type.goal
    copies = []

    def assign(self, value):
        copies.append(context.resource_usage()["owned_payload_bytes"].current)
        original.fset(self, value)

    monkeypatch.setattr(request_type, "goal", property(original.fget, assign))
    try:
        if expected > 128:
            with pytest.raises(ResourceExhaustedError) as retained:
                client.send_goal_async(goal)
            assert retained.value.__traceback__ is not None
            assert not copies and not client._records and not owner._operations
            assert owner._dispatcher is None
            assert context.resource_usage()["owned_payload_bytes"].current == 0
            assert context.resource_usage()["goal_records"].current == 0
        else:
            future = client.send_goal_async(goal)
            assert not future.done()
            assert copies == [native._CLIENT_GOAL_RECORD_BYTES + default_bytes + 2 * goal_bytes]
            assert context.resource_usage()["owned_payload_bytes"].current == (
                native._CLIENT_GOAL_RECORD_BYTES + expected + 128 + native._TOMBSTONE_BYTES)
            assert future.cancel()
        assert goal.data == "x" * length
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)
    assert context.resource_usage()["owned_payload_bytes"].current == 0
