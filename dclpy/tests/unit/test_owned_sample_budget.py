import gc

import pytest
from std_msgs_dclpy.msg import String

from dclpy import Context, ResourceExhaustedError, ResourcePolicy


def small_policy():
    return ResourcePolicy(
        total_io_tickets=4, reserved_goal_cancel_tickets=2,
        reserved_cancel_tickets=1, reserved_cancel_operations=1,
        reserved_control_operations=2, max_pending_operations=8,
        max_pending_operations_per_entity=4, max_sample_bytes=64,
        max_owned_payload_bytes=256, reserved_control_payload_bytes=128,
        max_control_sample_bytes=64, max_goal_storage_bytes=128,
        max_goal_storage_bytes_per_server=64,
    )


def test_context_budget_counts_each_backing_and_releases_last_python_alias():
    context = Context(domain_id=188, resource_policy=small_policy())
    try:
        source = context._bindings.snapshot(String, String(data="x" * 31))
        assert source.measure() == 64
        assert context.resource_usage()["owned_payload_bytes"].current == 64
        copy = source.clone()
        aliases = [copy, copy]
        counter = context.resource_usage()["owned_payload_bytes"]
        assert counter.current == 128
        assert counter.high_watermark == 128
        with pytest.raises(ResourceExhaustedError):
            context._bindings.snapshot(String, String(data="x" * 31))
        assert context.resource_usage()["owned_payload_bytes"].rejects == 1
        del source
        gc.collect()
        assert context.resource_usage()["owned_payload_bytes"].current == 64
        del copy
        gc.collect()
        assert context.resource_usage()["owned_payload_bytes"].current == 64
        aliases.clear()
        gc.collect()
        assert context.resource_usage()["owned_payload_bytes"].current == 0
        again = context._bindings.snapshot(String, String(data="x" * 31))
        assert again.measure() == 64
        del again
    finally:
        context.shutdown(timeout=5)


def test_single_sample_rejection_preserves_capacity_and_snapshot_is_immutable():
    context = Context(domain_id=189, resource_policy=small_policy())
    try:
        with pytest.raises(ResourceExhaustedError):
            context._bindings.snapshot(String, String(data="x" * 1000))
        usage = context.resource_usage()
        assert usage["owned_payload_bytes"].current == 0
        assert usage["owned_payload_bytes"].high_watermark == 0
        assert usage["owned_payload_bytes"].rejects == 1
        with pytest.raises(TypeError):
            usage["owned_payload_bytes"] = usage["pending_operations"]
        accepted = context._bindings.snapshot(String, String())
        assert usage["owned_payload_bytes"].current == 0
        assert context.resource_usage()["owned_payload_bytes"].current == accepted.measure()
        del accepted
    finally:
        context.shutdown(timeout=5)


def test_distinct_contexts_have_independent_storage_budget():
    first = Context(domain_id=190, resource_policy=small_policy())
    second = Context(domain_id=191, resource_policy=small_policy())
    try:
        a = first._bindings.snapshot(String, String(data="x" * 31))
        b = first._bindings.snapshot(String, String(data="x" * 31))
        with pytest.raises(ResourceExhaustedError):
            first._bindings.snapshot(String, String())
        c = second._bindings.snapshot(String, String(data="y" * 31))
        assert first.resource_usage()["owned_payload_bytes"].current == 128
        assert second.resource_usage()["owned_payload_bytes"].current == 64
        del a, b, c
    finally:
        first.shutdown(timeout=5)
        second.shutdown(timeout=5)
