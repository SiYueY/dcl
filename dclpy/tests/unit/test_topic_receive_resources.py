import asyncio
import threading
import time

import pytest
from std_msgs_dclpy.msg import Int8, String

from _peer_setup import peer_barrier
from dclpy import AsyncIOExecutor, Context, ResourcePolicy, SingleThreadedExecutor


async def until(predicate):
    deadline = time.monotonic() + 5
    while not predicate() and time.monotonic() < deadline:
        await asyncio.sleep(0.001)
    assert predicate()


def policy(total=1024, control=256):
    return ResourcePolicy(max_sample_bytes=128, max_control_sample_bytes=64,
                          max_owned_payload_bytes=total, reserved_control_payload_bytes=control,
                          total_io_tickets=8, reserved_goal_cancel_tickets=4,
                          reserved_cancel_tickets=1, reserved_cancel_operations=1)


def node(context, name):
    return context.create_node(name, enable_parameter_services=False, enable_parameter_events=False)


@pytest.mark.parametrize("ending", ["complete", "raise", "close"])
def test_async_topic_body_is_charged_until_callback_retirement_with_retained_user_value(ending):
    async def run():
        context, remote = Context(domain_id=184, resource_policy=policy()), Context(domain_id=184)
        receiver, sender = node(context, "topic_storage_receiver"), node(remote, "topic_storage_sender")
        owner, peer = AsyncIOExecutor(context), AsyncIOExecutor(remote)
        entered, release = asyncio.Event(), asyncio.Event()
        retained, infos = [], []

        async def callback(message, info):
            retained.append(message)
            infos.append(info)
            entered.set()
            await release.wait()
            if ending == "raise":
                raise RuntimeError("expected topic callback failure")

        subscription = receiver.create_subscription(String, "/topic_storage", callback, 2,
                                                      with_message_info=True)
        publisher = sender.create_publisher(String, "/topic_storage", 2)
        establish = peer_barrier(sender, receiver, "/topic_storage_setup")
        owner.add_node(receiver)
        peer.add_node(sender)
        owner.start()
        peer.start()
        try:
            await establish()
            await until(lambda: publisher.matched_subscriber_count() == 1)
            publisher.publish(String(data="owned callback"))
            await asyncio.wait_for(entered.wait(), 5)
            charged = context._bindings.measure(String, retained[0])
            assert context.resource_usage()["owned_payload_bytes"].current == charged
            assert context.resource_usage()["callback_tasks"].current == 1
            assert infos[0].reader_timestamp_valid
            if ending == "close":
                subscription.close()
            else:
                release.set()
            await until(lambda: not owner._tasks)
            assert context.resource_usage()["owned_payload_bytes"].current == 0
            assert retained[0].data == "owned callback"
            assert owner._fault is peer._fault is None
        finally:
            release.set()
            await owner.shutdown_async(timeout=5)
            await peer.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)
            await remote.shutdown_async(timeout=5)
        assert retained[0].data == "owned callback"

    asyncio.run(run())


def test_oversized_topic_is_dropped_and_next_valid_sample_uses_same_reader():
    async def run():
        context, remote = Context(domain_id=185, resource_policy=policy()), Context(domain_id=185)
        receiver, sender = node(context, "topic_limit_receiver"), node(remote, "topic_limit_sender")
        owner, peer = AsyncIOExecutor(context), AsyncIOExecutor(remote)
        received = []
        subscription = receiver.create_subscription(String, "/topic_limit", received.append, 2)
        publisher = sender.create_publisher(String, "/topic_limit", 2)
        establish = peer_barrier(sender, receiver, "/topic_limit_setup")
        owner.add_node(receiver)
        peer.add_node(sender)
        owner.start()
        peer.start()
        try:
            await establish()
            await until(lambda: publisher.matched_subscriber_count() == 1)
            publisher.publish(String(data="x" * 512))
            await until(lambda: context.resource_usage()["owned_payload_bytes"].drops == 1)
            assert not received and not subscription.is_closed()
            assert context.resource_usage()["owned_payload_bytes"].current == 0
            publisher.publish(String(data="valid"))
            await until(lambda: bool(received) and not owner._tasks)
            assert received[0].data == "valid"
            assert context.resource_usage()["owned_payload_bytes"].current == 0
            assert owner._fault is peer._fault is None
        finally:
            await owner.shutdown_async(timeout=5)
            await peer.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)
            await remote.shutdown_async(timeout=5)

    asyncio.run(run())


@pytest.mark.parametrize("mode", ["single", "async"])
def test_topic_capacity_pause_restores_on_last_release_without_another_publication(mode):
    async def run():
        context, remote = Context(domain_id=186, resource_policy=policy(512)), Context(domain_id=186)
        receiver, sender = node(context, "topic_resume_receiver"), node(remote, "topic_resume_sender")
        owner = SingleThreadedExecutor(context) if mode == "single" else AsyncIOExecutor(context)
        peer = AsyncIOExecutor(remote)
        received, errors = [], []
        subscription = receiver.create_subscription(String, "/topic_resume", received.append, 2)
        publisher = sender.create_publisher(String, "/topic_resume", 2)
        establish = peer_barrier(sender, receiver, "/topic_resume_setup")
        owner.add_node(receiver)
        peer.add_node(sender)
        worker = None
        if mode == "single":
            def spin():
                try:
                    owner.spin()  # Infinite native wait, no periodic spin timeout.
                except BaseException as error:
                    errors.append(error)
            worker = threading.Thread(target=spin)
            worker.start()
        else:
            owner.start()
        peer.start()
        fillers = []
        try:
            await establish()
            await until(lambda: publisher.matched_subscriber_count() == 1)
            fillers = [context._bindings.snapshot(String, String(data="x" * 95)),
                       context._bindings.snapshot(Int8, Int8())]
            assert context.resource_usage()["owned_payload_bytes"].current == 129
            publisher.publish(String(data="resume"))
            await until(lambda: owner._records[subscription].registration is None)
            assert owner._records[subscription].payload_paused and not received
            assert context.resource_usage()["owned_payload_bytes"].rejects == 1
            assert context.resource_usage()["callback_tasks"].current == 0
            fillers.clear()
            await until(lambda: bool(received))
            await until(lambda: context.resource_usage()["owned_payload_bytes"].current == 0)
            assert received[0].data == "resume" and not errors
            assert not subscription.is_closed() and owner._fault is peer._fault is None
            assert context.resource_usage()["io_tickets"].current == 0
        finally:
            fillers.clear()
            if worker is not None:
                owner.request_shutdown()
                await asyncio.to_thread(worker.join, 5)
                assert not worker.is_alive() and not errors
                owner.shutdown(timeout=5)
            else:
                await owner.shutdown_async(timeout=5)
            await peer.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)
            await remote.shutdown_async(timeout=5)

    asyncio.run(run())
