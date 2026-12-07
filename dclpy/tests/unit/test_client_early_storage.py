import asyncio
import time

from std_srvs_dclpy.srv import Trigger

from dclpy import _dclpy as native
from dclpy import AsyncIOExecutor, Context, ResourcePolicy


def test_real_early_response_keeps_original_backing_until_candidate_and_send_retire():
    async def until(predicate):
        deadline = time.monotonic() + 5
        while not predicate() and time.monotonic() < deadline:
            await asyncio.sleep(0.01)
        assert predicate()

    async def run():
        context = Context(domain_id=156, resource_policy=ResourcePolicy(
            max_sample_bytes=128, max_control_sample_bytes=64, max_owned_payload_bytes=8192,
            reserved_control_payload_bytes=2048))
        node = context.create_node("early_response_backing", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        owner.add_node(node)
        original = owner._drain_completions
        # Delay only reconciliation of the client's actual SendCommit. Service
        # response delivery still needs its original completion ACK, so use a
        # separate owner for the server on the same Context.
        server_node = context.create_node("early_response_backing_server", enable_parameter_services=False,
                                          enable_parameter_events=False)
        server_node.create_service(Trigger, "/early_response_separate", lambda request, response: response)
        client = node.create_client(Trigger, "/early_response_separate")
        server_owner = AsyncIOExecutor(context)
        server_owner.add_node(server_node)
        owner._drain_completions = lambda: None
        owner.start()
        server_owner.start()
        try:
            await until(client.service_is_ready)
            future = client.call_async(Trigger.Request())
            await until(lambda: bool(client._early))
            assert not future.done() and len(client._unreconciled) == 1
            early = next(iter(client._early.values()))
            work = next(operation.native_work for operation in owner._operations.values())
            assert early.storage is not None and work.response_storage.try_loan() is None
            metadata_bytes = early.candidates.bytes
            del early, work
            assert context.resource_usage()["owned_payload_bytes"].current == 129 + metadata_bytes + native._TOMBSTONE_BYTES
            assert future.cancel()
            await until(lambda: not client._early and not client._unreconciled)
            # Future cancellation retires candidates, but the native send owner
            # and its response reservation remain until the delayed ACK.
            assert context.resource_usage()["owned_payload_bytes"].current == 129 + native._TOMBSTONE_BYTES
            owner._drain_completions = original
            owner._wake_control()
            await until(lambda: not owner._operations)
            assert context.resource_usage()["owned_payload_bytes"].current == native._TOMBSTONE_BYTES
            assert owner._fault is None and server_owner._fault is None
        finally:
            owner._drain_completions = original
            owner._wake_control()
            await owner.shutdown_async(timeout=5)
            await server_owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())
