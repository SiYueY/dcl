"""Establish a real bidirectional peer before testing resource saturation."""
import asyncio
import time

from std_srvs_dclpy.srv import Trigger

from dclpy import DclpyTimeoutError
from dclpy import _dclpy as native


def peer_barrier(client_node, server_node, name):
    # Graph availability proves a compatible candidate, not that a volatile
    # request sent during discovery has already reached the remote reader.
    # These bounded setup probes never invoke the request/action under test.
    service = server_node.create_service(Trigger, name,
                                         lambda request, response: Trigger.Response(success=True))
    client = client_node.create_client(Trigger, name)

    async def establish():
        deadline = time.monotonic() + 5
        try:
            while not client.service_is_ready() and time.monotonic() < deadline:
                await asyncio.sleep(0.01)
            assert client.service_is_ready(), "Peer setup discovery did not complete"
            for _ in range(4):
                try:
                    response = await client.call_async(Trigger.Request(), operation_timeout_sec=0.25)
                except DclpyTimeoutError:
                    continue
                assert response.success
                break
            else:
                raise AssertionError("Peer setup did not complete an actual round trip")
        finally:
            client.close()
            service.close()
            while ((client._native.state != native._EntityState.CLOSED or
                    service._native.state != native._EntityState.CLOSED or
                    client._owner is not None or service._owner is not None) and
                   time.monotonic() < deadline):
                await asyncio.sleep(0.01)
            assert client._native.state == service._native.state == native._EntityState.CLOSED
            assert client._owner is service._owner is None

    return establish
