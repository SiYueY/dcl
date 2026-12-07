import asyncio
import struct
import time
import threading
from types import SimpleNamespace

import pytest
from std_msgs_dclpy.msg import Int8, String
from std_srvs_dclpy.srv import Trigger

from _peer_setup import peer_barrier
from dclpy import AsyncIOExecutor, Context, ProtocolFaultError, ResourceExhaustedError, ResourcePolicy
from dclpy import _dclpy as native


def test_candidate_storage_is_charged_before_allocation_and_keeps_capacity_until_last_reference():
    budget = native._OwnedSampleBudget(1, 512, 128, 1, 8)
    storage = native._EarlyResponseStorage(budget, 2)
    charged = storage.bytes
    assert charged > 1 and budget.snapshot()[0] == charged
    storage.append(10)
    storage.append(20)
    assert len(storage) == 2 and 10 in storage and 20 in storage
    with pytest.raises(ProtocolFaultError):
        storage.append(30)
    storage.discard(10)
    assert len(storage) == 1 and 10 not in storage and list(storage) == [20]
    assert budget.snapshot()[0] == charged  # Removal does not free the fixed native array.
    iterator = iter(storage)
    del storage
    assert list(iterator) == [20] and budget.snapshot()[0] == charged
    del iterator
    assert budget.snapshot()[0] == 0


def test_candidate_storage_checked_size_and_ordinary_reserve_rollback():
    budget = native._OwnedSampleBudget(1, 192, 64, 1, 8)
    for capacity in (0, (1 << (8 * struct.calcsize("P"))) - 1):
        with pytest.raises(ResourceExhaustedError):
            native._EarlyResponseStorage(budget, capacity)
        assert budget.snapshot()[0] == 0
    first = native._EarlyResponseStorage(budget, 1)
    assert first.bytes <= 128
    with pytest.raises(ResourceExhaustedError):
        native._EarlyResponseStorage(budget, 1)
    assert budget.snapshot()[0] == first.bytes and budget.snapshot()[2] == 1
    del first
    assert budget.snapshot()[0] == 0


def test_candidate_storage_survives_context_shutdown_without_retaining_provider():
    context = Context(domain_id=167)
    candidates = native._EarlyResponseStorage(context._sample_budget, 2)
    candidates.append(37)
    charged = candidates.bytes
    context.shutdown(timeout=5)
    assert 37 in candidates and context.resource_usage()["owned_payload_bytes"].current == charged
    del candidates
    assert context.resource_usage()["owned_payload_bytes"].current == 0


def test_metadata_admission_failure_closes_client_but_keeps_original_unreconciled_send():
    async def until(predicate):
        deadline = time.monotonic() + 5
        while not predicate() and time.monotonic() < deadline:
            await asyncio.sleep(0.01)
        assert predicate()

    async def run():
        policy = ResourcePolicy(max_sample_bytes=128, max_control_sample_bytes=64,
                                max_owned_payload_bytes=2048, reserved_control_payload_bytes=1024,
                                total_io_tickets=8, reserved_goal_cancel_tickets=4,
                                reserved_cancel_tickets=1, reserved_cancel_operations=1)
        client_context, server_context = Context(domain_id=168, resource_policy=policy), Context(domain_id=168)
        client_node = client_context.create_node("early_metadata_client", enable_parameter_services=False,
                                                enable_parameter_events=False)
        server_node = server_context.create_node("early_metadata_server", enable_parameter_services=False,
                                                enable_parameter_events=False)
        client_owner, server_owner = AsyncIOExecutor(client_context), AsyncIOExecutor(server_context)
        server_node.create_service(Trigger, "/early_metadata", lambda request, response: response)
        client = client_node.create_client(Trigger, "/early_metadata")
        establish = peer_barrier(client_node, server_node, "/early_metadata_setup")
        client_owner.add_node(client_node)
        server_owner.add_node(server_node)
        original_drain, original_loan = client_owner._drain_completions, client._response_loan
        fillers = []

        def saturated_loan():
            loan = original_loan()
            if not fillers:
                while 1024 - client_context.resource_usage()["owned_payload_bytes"].current >= 33:
                    size = min(128, 1024 - client_context.resource_usage()["owned_payload_bytes"].current)
                    fillers.append(client_context._bindings.snapshot(String, String(data="x" * (size - 33))))
                while client_context.resource_usage()["owned_payload_bytes"].current < 1024:
                    fillers.append(client_context._bindings.snapshot(Int8, Int8(data=1)))
            return loan

        client_owner.start()
        server_owner.start()
        try:
            await establish()
            await until(client.service_is_ready)
            client_owner._drain_completions = lambda: None
            client._response_loan = saturated_loan
            future = client.call_async(Trigger.Request())
            await until(future.done)
            with pytest.raises(ResourceExhaustedError):
                future.result(0)
            assert client._closing and client_owner._operations
            assert not client._early and client_context.resource_usage()["early_responses"].current == 0
            assert client_context.resource_usage()["early_responses"].rejects == 1
            assert client_context.resource_usage()["owned_payload_bytes"].current == 1024
            assert client_owner._fault is None
            client_owner._drain_completions = original_drain
            client_owner._wake_control()
            await until(lambda: not client_owner._operations)
            fillers.clear()
            assert client_context.resource_usage()["owned_payload_bytes"].current == 0
        finally:
            client._response_loan = original_loan
            client_owner._drain_completions = original_drain
            client_owner._wake_control()
            fillers.clear()
            await client_owner.shutdown_async(timeout=5)
            await server_owner.shutdown_async(timeout=5)
            await client_context.shutdown_async(timeout=5)
            await server_context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_candidate_capture_releases_owner_domain_and_excludes_sends_admitted_during_allocation(monkeypatch):
    import dclpy._tracking as tracking

    budget = native._OwnedSampleBudget(1, 4096, 1024, 1, 8)
    owner = SimpleNamespace(_lock=threading.RLock(), _next_operation=2,
                            _operations={1: SimpleNamespace(native_work=SimpleNamespace(send_started=True))})
    entity = SimpleNamespace(_owner=owner, _early={}, _unreconciled={1},
                             context=SimpleNamespace(_sample_budget=budget, _resource_policy=ResourcePolicy()))
    original = native._EarlyResponseStorage

    def intervening_send(pool, capacity):
        assert not owner._lock._is_owned()
        owner._operations[2] = SimpleNamespace(native_work=SimpleNamespace(send_started=True))
        entity._unreconciled.add(2)
        owner._next_operation = 3
        return original(pool, capacity)

    monkeypatch.setattr(native, "_EarlyResponseStorage", intervening_send)
    first = tracking._capture_candidates(entity)
    assert list(first) == [1] and 2 not in first
    monkeypatch.setattr(native, "_EarlyResponseStorage", original)
    later = tracking._capture_candidates(entity)
    assert set(later) == {1, 2}
    assert budget.snapshot()[0] == first.bytes + later.bytes
    del first, later
    assert budget.snapshot()[0] == 0
