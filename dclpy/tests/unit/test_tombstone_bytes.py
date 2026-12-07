import asyncio
import threading
import time

import pytest
from std_msgs_dclpy.msg import Int8
from std_srvs_dclpy.srv import Trigger

from _peer_setup import peer_barrier
from dclpy import (AsyncIOExecutor, Context, ResourceExhaustedError, ResourcePolicy,
                   SingleThreadedExecutor)
from dclpy import _dclpy as native
from dclpy._tracking import _Tombstones
import dclpy._tracking as tracking


def test_tombstone_expiry_eviction_and_last_storage_reference(monkeypatch):
    context = Context(domain_id=174, resource_policy=ResourcePolicy(
        max_tombstones=2, tombstone_ttl_sec=0.5))
    cache = _Tombstones(context)
    now = [100.0]
    monkeypatch.setattr(tracking, "monotonic", lambda: now[0])
    retained = context._sample_budget.reserve_tombstone()
    try:
        cache.remember(1, retained)
        cache.remember(2)
        cache.remember(3)
        assert not cache.contains_active(1)
        assert context.resource_usage()["tombstones"].drops == 1
        assert context.resource_usage()["owned_payload_bytes"].current == 3 * native._TOMBSTONE_BYTES
        now[0] = 100.6
        cache.prune()
        assert context.resource_usage()["tombstones"].current == 0
        assert context.resource_usage()["owned_payload_bytes"].current == retained.bytes
        context.shutdown(timeout=5)
        assert retained.bytes == native._TOMBSTONE_BYTES
    finally:
        cache.clear()
        context.shutdown(timeout=5)
    del retained
    assert context.resource_usage()["owned_payload_bytes"].current == 0


def test_tombstone_publication_failure_retires_unpublished_storage_with_traceback():
    class FailingEntries(dict):
        def __setitem__(self, key, value):
            value = None  # Builtin insertion failure has no Python argument owner.
            raise MemoryError("tombstone publication")

    context = Context(domain_id=175)
    cache = _Tombstones(context)
    cache._entries = FailingEntries()
    retained = None
    try:
        try:
            cache.remember(1)
        except MemoryError as error:
            retained = error
        assert str(retained) == "tombstone publication"
        assert context.resource_usage()["tombstones"].current == 0
        assert context.resource_usage()["owned_payload_bytes"].current == 0
    finally:
        context.shutdown(timeout=5)


def test_far_future_tombstone_uses_representable_owner_wait():
    context = Context(domain_id=176, resource_policy=ResourcePolicy(tombstone_ttl_sec=1e308))
    node = context.create_node("tombstone_far_future", enable_parameter_services=False,
                               enable_parameter_events=False)
    client = node.create_client(Trigger, "/tombstone_far_future")
    owner = SingleThreadedExecutor(context)
    owner.add_node(node)
    try:
        client._tombstone(1)
        assert owner._operation_wait_timeout(None) == 4_000_000_000.0
        owner.remove_node(node)
        assert context.resource_usage()["owned_payload_bytes"].current == 0
        assert context.resource_usage()["tombstones"].current == 0
        assert node._owner is None and client._owner is None
    finally:
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)


def test_tombstone_deadline_wakes_infinite_spin_and_restores_suspended_service():
    async def run():
        policy = ResourcePolicy(max_sample_bytes=128, max_control_sample_bytes=64,
                                max_owned_payload_bytes=512, reserved_control_payload_bytes=256,
                                total_io_tickets=8, reserved_goal_cancel_tickets=4,
                                reserved_cancel_tickets=1, reserved_cancel_operations=1,
                                tombstone_ttl_sec=0.5)
        context, remote = Context(domain_id=177, resource_policy=policy), Context(domain_id=177)
        node = context.create_node("tombstone_expiry_owner", enable_parameter_services=False,
                                   enable_parameter_events=False)
        peer = remote.create_node("tombstone_expiry_peer", enable_parameter_services=False,
                                  enable_parameter_events=False)
        owner, peer_owner = SingleThreadedExecutor(context), AsyncIOExecutor(remote)
        source = node.create_client(Trigger, "/tombstone_expiry_source")
        async def source_response(request, response):
            # This test targets registered-response expiry. Early staging has
            # its own quota tests and cannot fit this deliberate 256-byte pool.
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                with owner._lock:
                    reconciled = any(operation.entity is source and operation.send_reconciled
                                     for operation in owner._operations.values())
                if reconciled:
                    return response
                await asyncio.sleep(0.001)
            raise AssertionError("Source SendCommit did not reconcile")

        peer.create_service(Trigger, "/tombstone_expiry_source", source_response)
        service = node.create_service(Trigger, "/tombstone_expiry_waiting",
                                      lambda request, response: Trigger.Response(success=True))
        reverse = peer.create_client(Trigger, "/tombstone_expiry_waiting")
        establish = peer_barrier(peer, node, "/tombstone_expiry_setup")
        owner.add_node(node)
        peer_owner.add_node(peer)
        errors = []
        waits = []
        waiting = threading.Event()
        owner._ensure_route()
        original_wait_set = owner._wait_set

        class WaitSet:
            def __getattr__(self, name):
                return getattr(original_wait_set, name)

            def wait(self, timeout):
                waits.append(timeout)
                waiting.set()
                try:
                    return original_wait_set.wait(timeout)
                finally:
                    waiting.clear()

        owner._wait_set = WaitSet()

        def spin():
            try:
                while owner.state.name != "STOPPED":
                    owner.spin_once()
            except BaseException as error:
                errors.append(error)

        worker = threading.Thread(target=spin)
        worker.start()
        peer_owner.start()
        fillers = []
        try:
            await establish()
            future = source.call_async(Trigger.Request())
            await asyncio.wait_for(future, 5)
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                if (not owner._operations and waiting.is_set() and
                        context.resource_usage()["owned_payload_bytes"].current == native._TOMBSTONE_BYTES):
                    break
                await asyncio.sleep(0.001)
            assert waiting.is_set() and not owner._operations
            assert context.resource_usage()["owned_payload_bytes"].current == native._TOMBSTONE_BYTES
            # Exactly 129 ordinary bytes held: the next max-sample receive
            # cannot fit. Only TTL retirement can restore it while fillers live.
            fillers = [context._bindings.snapshot(Int8, Int8())
                       for _ in range(129 - native._TOMBSTONE_BYTES)]
            pending = reverse.call_async(Trigger.Request())
            deadline = time.monotonic() + 0.4
            while owner._records[service].registration is not None and time.monotonic() < deadline:
                await asyncio.sleep(0.001)
            assert owner._records[service].registration is None
            response = await asyncio.wait_for(pending, 5)
            assert response.success and not errors
            assert context.resource_usage()["tombstones"].current == 0
            assert any(value is None for value in waits)
            assert any(value is not None and 0 < value <= 0.5 for value in waits)
            assert owner._fault is peer_owner._fault is None
        finally:
            fillers.clear()
            owner.request_shutdown()
            await asyncio.to_thread(worker.join, 5)
            assert not worker.is_alive(), errors
            assert not errors
            owner.shutdown(timeout=5)
            await peer_owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)
            await remote.shutdown_async(timeout=5)

    asyncio.run(run())


def test_tombstone_quota_failure_precedes_native_work_and_retires_reservation(monkeypatch):
    context = Context(domain_id=178, resource_policy=ResourcePolicy(
        max_sample_bytes=128, max_control_sample_bytes=64, max_owned_payload_bytes=512,
        reserved_control_payload_bytes=256, total_io_tickets=8, reserved_goal_cancel_tickets=4,
        reserved_cancel_tickets=1, reserved_cancel_operations=1))
    node = context.create_node("tombstone_preflight", enable_parameter_services=False,
                               enable_parameter_events=False)
    owner = SingleThreadedExecutor(context)
    client = node.create_client(Trigger, "/tombstone_preflight")
    owner.add_node(node)
    fillers = [context._bindings.snapshot(Int8, Int8()) for _ in range(200)]

    def forbidden(*args):
        raise AssertionError("Native work must not be constructed before metadata fits")

    monkeypatch.setattr(native, "_ClientRequestWork", forbidden)
    try:
        future = client.call_async(Trigger.Request())
        with pytest.raises(ResourceExhaustedError):
            future.result(0)
        assert not owner._operations and not client._unreconciled
        assert context.resource_usage()["owned_payload_bytes"].current == 200
        assert context.resource_usage()["owned_payload_bytes"].rejects == 1
        assert context.resource_usage()["pending_operations"].current == 0
        assert context.resource_usage()["io_tickets"].current == 0
    finally:
        fillers.clear()
        owner.shutdown(timeout=5)
        context.shutdown(timeout=5)
