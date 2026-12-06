import time

import pytest
from std_srvs_dclpy.srv import Trigger

from dclpy import (
    Context,
    ResourceExhaustedError,
    ResourcePolicy,
    SingleThreadedExecutor,
)


def test_pending_response_counts_after_ticket_ack_and_shares_context_capacity():
    policy = ResourcePolicy(
        total_io_tickets=8, reserved_goal_cancel_tickets=4,
        reserved_cancel_tickets=1, reserved_cancel_operations=1,
        reserved_control_operations=4, max_pending_operations=6,
        max_pending_operations_per_entity=1,
    )
    context = Context(domain_id=202, resource_policy=policy)
    a = context.create_node("operation_budget_a", enable_parameter_services=False,
                            enable_parameter_events=False)
    b = context.create_node("operation_budget_b", enable_parameter_services=False,
                            enable_parameter_events=False)
    first_client = a.create_client(Trigger, "/operation_budget_absent_a")
    second_client = b.create_client(Trigger, "/operation_budget_absent_b")
    third_client = b.create_client(Trigger, "/operation_budget_absent_c")
    first_owner = SingleThreadedExecutor(context)
    second_owner = SingleThreadedExecutor(context)
    first_owner.add_node(a)
    second_owner.add_node(b)
    try:
        first = first_client.call_async(Trigger.Request())
        per_entity_rejected = first_client.call_async(Trigger.Request())
        with pytest.raises(ResourceExhaustedError):
            per_entity_rejected.result(0)
        second = second_client.call_async(Trigger.Request())
        aggregate_rejected = third_client.call_async(Trigger.Request())
        with pytest.raises(ResourceExhaustedError):
            aggregate_rejected.result(0)
        end = time.monotonic() + 3
        while context.resource_usage()["io_tickets"].current and time.monotonic() < end:
            first_owner.spin_once(0.01)
            second_owner.spin_once(0.01)
        assert context.resource_usage()["io_tickets"].current == 0
        assert not first.done() and not second.done()
        assert context.resource_usage()["pending_operations"].current == 2
        assert context.resource_usage()["pending_operations"].rejects == 2
        assert first.cancel()
        first_owner.spin_once(0)
        assert context.resource_usage()["pending_operations"].current == 1
        third = third_client.call_async(Trigger.Request())
        assert not third.done()
        second.cancel()
        third.cancel()
        end = time.monotonic() + 3
        while context.resource_usage()["pending_operations"].current and time.monotonic() < end:
            first_owner.spin_once(0.01)
            second_owner.spin_once(0.01)
        assert context.resource_usage()["pending_operations"].current == 0
    finally:
        first_owner.shutdown(timeout=5)
        second_owner.shutdown(timeout=5)
        context.shutdown(timeout=5)
