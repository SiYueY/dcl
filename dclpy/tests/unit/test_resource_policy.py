from dataclasses import FrozenInstanceError, fields, replace

import pytest

from dclpy import InvalidArgumentError, ResourcePolicy


@pytest.mark.parametrize("value", [0, -1, True, 1.5, 1 << 100])
def test_integer_capacity_fields_are_positive_size_t(value):
    for item in fields(ResourcePolicy):
        if item.name != "tombstone_ttl_sec":
            with pytest.raises(InvalidArgumentError):
                ResourcePolicy(**{item.name: value})


@pytest.mark.parametrize("value", [0, -1, True, float("nan"), float("inf"), "60"])
def test_tombstone_ttl_is_finite_positive_numeric(value):
    with pytest.raises(InvalidArgumentError):
        ResourcePolicy(tombstone_ttl_sec=value)


@pytest.mark.parametrize("changed", [
    {"total_io_tickets": 32},
    {"reserved_cancel_tickets": 32},
    {"reserved_cancel_operations": 7},
    {"max_pending_operations": 32},
    {"max_pending_operations_per_entity": 4097},
    {"max_owned_payload_bytes": 16},
    {"max_control_sample_bytes": 16777217},
    {"max_goal_storage_bytes_per_server": 134217729},
    {"reserved_control_payload_bytes": 134217728},
    {"reserved_control_payload_bytes": 1048576},
])
def test_aggregate_and_dedicated_control_reserves_are_consistent(changed):
    with pytest.raises(InvalidArgumentError):
        ResourcePolicy(**changed)


def test_policy_is_immutable_and_capturable_as_a_value():
    policy = ResourcePolicy()
    assert replace(policy) == policy
    with pytest.raises(FrozenInstanceError):
        policy.total_io_tickets = 512
