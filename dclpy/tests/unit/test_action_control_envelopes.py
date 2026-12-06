import struct

import pytest
from action_msgs_dclpy.msg import GoalStatus
from example_interfaces_dclpy.action import Fibonacci
from std_msgs_dclpy.msg import String

from dclpy import (
    ActionServer,
    Context,
    InvalidArgumentError,
    ResourcePolicy,
    TypeMismatchError,
)


@pytest.mark.parametrize("records", [2, 4096, (1 << (8 * struct.calcsize("P"))) - 1])
def test_action_creation_rejects_unrepresentable_control_envelope_before_native_entity(records):
    context = Context(domain_id=125, resource_policy=ResourcePolicy(
        max_goal_records=records, max_control_sample_bytes=1,
    ))
    node = context.create_node("control_envelope_reject", enable_parameter_services=False,
                               enable_parameter_events=False)
    try:
        with pytest.raises(InvalidArgumentError, match="control envelope") as failure:
            ActionServer(node, Fibonacci, "/control_envelope_reject", lambda handle: Fibonacci.Result())
        # Retain the exception to expose accidental backing/lease retention.
        assert failure.value and not node._entities
        assert context.resource_usage()["owned_payload_bytes"].current == 0
        assert context.resource_usage()["owned_payload_bytes"].high_watermark == 0
    finally:
        context.shutdown(timeout=5)


def test_envelope_limit_accepts_exact_provider_owned_size_and_rejects_one_byte_less():
    context = Context(domain_id=126)
    try:
        info = GoalStatus()
        cancel = Fibonacci.Impl.CancelGoalService.Response()
        cancel.goals_canceling = [info.goal_info, info.goal_info]
        status = Fibonacci.Impl.GoalStatusMessage()
        status.status_list = [info, info]
        cancel_sample = context._bindings.snapshot(type(cancel), cancel)
        status_sample = context._bindings.snapshot(type(status), status)
        limit = max(cancel_sample.measure(), status_sample.measure())
        del cancel_sample, status_sample
    finally:
        context.shutdown(timeout=5)
    for delta in (0, -1):
        context = Context(domain_id=127, resource_policy=ResourcePolicy(
            max_goal_records=2, max_control_sample_bytes=limit + delta,
        ))
        node = context.create_node("control_envelope_boundary", enable_parameter_services=False,
                                   enable_parameter_events=False)
        try:
            if delta:
                with pytest.raises(InvalidArgumentError, match="control envelope"):
                    ActionServer(node, Fibonacci, "/control_envelope_boundary", lambda handle: Fibonacci.Result())
            else:
                server = ActionServer(node, Fibonacci, "/control_envelope_boundary", lambda handle: Fibonacci.Result())
                assert server in node._entities
            assert context.resource_usage()["owned_payload_bytes"].current == 0
        finally:
            context.shutdown(timeout=5)


def test_provider_measure_does_not_clone_or_charge_and_rejects_wrong_message_type():
    context = Context(domain_id=128)
    try:
        value = String(data="x" * 100000)
        assert context._bindings.measure(String, value) > 100000
        with pytest.raises(TypeMismatchError):
            context._bindings.measure(String, Fibonacci.Goal())
        assert context.resource_usage()["owned_payload_bytes"].current == 0
        assert context.resource_usage()["owned_payload_bytes"].high_watermark == 0
    finally:
        context.shutdown(timeout=5)
