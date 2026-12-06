import asyncio
import time

from example_interfaces_dclpy.action import Fibonacci

from dclpy import ActionClient, ActionServer, AsyncIOExecutor, Context, GoalState


def test_pending_result_reserves_protocol_map_entry_before_terminal_commit():
    async def until(predicate):
        deadline = time.monotonic() + 3
        while not predicate() and time.monotonic() < deadline:
            await asyncio.sleep(0.01)
        assert predicate()

    class ExistingEntriesOnly(dict):
        def __setitem__(self, key, value):
            if key not in self:
                raise MemoryError("No new protocol entry storage after terminal commit")
            return super().__setitem__(key, value)

    async def run():
        context = Context(domain_id=140)
        node = context.create_node("terminal_protocol_prepared", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        goals = []
        release = asyncio.Event()

        async def execute(handle):
            goals.append(handle)
            await release.wait()
            return Fibonacci.Result()

        server = ActionServer(node, Fibonacci, "/terminal_protocol_prepared", execute)
        client = ActionClient(node, Fibonacci, "/terminal_protocol_prepared")
        owner.add_node(node)
        owner.start()
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            await until(lambda: goals)
            result = handle.get_result_async()
            await until(lambda: server._pending_results)
            _, work = next(iter(server._pending_results.values()))
            assert server._protocol[work.ticket] == ("result_delivery", None)
            server._protocol = ExistingEntriesOnly(server._protocol)
            goals[0].succeed(Fibonacci.Result(sequence=[73]))
            response = await asyncio.wait_for(result, 3)
            assert response.status == int(GoalState.SUCCEEDED) and response.result.sequence == [73]
            await until(lambda: not server._protocol)
            assert not server._pending_results and owner._fault is None
        finally:
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_failed_native_terminal_transition_rolls_back_prepared_delivery_backing():
    import pytest

    from dclpy import InvalidStateError
    from dclpy import _dclpy as native

    async def run():
        context = Context(domain_id=141)
        node = context.create_node("terminal_native_rollback", enable_parameter_services=False,
                                   enable_parameter_events=False)
        owner = AsyncIOExecutor(context)
        goals = []
        release = asyncio.Event()

        async def execute(handle):
            goals.append(handle)
            await release.wait()
            return Fibonacci.Result()

        server = ActionServer(node, Fibonacci, "/terminal_native_rollback", execute)
        client = ActionClient(node, Fibonacci, "/terminal_native_rollback")
        owner.add_node(node)
        owner.start()
        try:
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            result = handle.get_result_async()
            deadline = time.monotonic() + 3
            while (not goals or not server._pending_results) and time.monotonic() < deadline:
                await asyncio.sleep(0.01)
            assert goals and server._pending_results
            record = server._goal_storage[goals[0]._identifier]
            _, work = next(iter(server._pending_results.values()))
            before = context.resource_usage()["goal_storage_bytes"].current
            payload = server._result_payload(native._GoalEvent.SUCCEED, Fibonacci.Result(sequence=[79]))
            record.prepare(payload, [work])
            with pytest.raises(InvalidStateError):
                record.commit(server._native, None, native._GoalEvent.EXECUTE)
            assert not record.committed and goals[0]._status == GoalState.EXECUTING
            record.rollback()
            payload = None
            assert context.resource_usage()["goal_storage_bytes"].current == before
            assert not result.done() and server._pending_results
            goals[0].succeed(Fibonacci.Result(sequence=[83]))
            response = await asyncio.wait_for(result, 3)
            assert response.status == int(GoalState.SUCCEEDED) and response.result.sequence == [83]
            assert owner._fault is None
        finally:
            release.set()
            await owner.shutdown_async(timeout=5)
            await context.shutdown_async(timeout=5)

    asyncio.run(run())


def test_native_terminal_owner_mismatch_retains_committed_work_in_child_process():
    import json
    import subprocess
    import sys
    import textwrap

    source = textwrap.dedent('''
        import asyncio, json, os, time
        from example_interfaces_dclpy.action import Fibonacci
        from dclpy import ActionClient, ActionServer, AsyncIOExecutor, Context, ProtocolFaultError, GoalState

        async def run():
            context = Context(domain_id=142)
            node = context.create_node("terminal_fault_native", enable_parameter_services=False,
                                       enable_parameter_events=False)
            owner = AsyncIOExecutor(context)
            goals = []
            async def execute(handle):
                goals.append(handle)
                await asyncio.Event().wait()
            server = ActionServer(node, Fibonacci, "/terminal_fault_native", execute)
            client = ActionClient(node, Fibonacci, "/terminal_fault_native")
            owner.add_node(node)
            owner.start()
            handle = await asyncio.wait_for(client.send_goal_async(Fibonacci.Goal(order=1)), 3)
            result = handle.get_result_async()
            deadline = time.monotonic() + 3
            while (not goals or not server._pending_results) and time.monotonic() < deadline:
                await asyncio.sleep(0.01)
            assert goals and server._pending_results
            record = server._goal_storage[goals[0]._identifier]
            class MissingDelivery:
                def __getattr__(self, name): return getattr(record, name)
                def prepare(self, payload, deliveries): record.prepare(payload, [])
            server._goal_storage[goals[0]._identifier] = MissingDelivery()
            try:
                goals[0].succeed(Fibonacci.Result(sequence=[89]))
                raise AssertionError("missing native ProtocolFault")
            except ProtocolFaultError:
                pass
            assert record.committed and record.state == GoalState.SUCCEEDED
            assert owner._fault is not None and result.done()
            try:
                result.result(0)
                raise AssertionError("fabricated Result response")
            except ProtocolFaultError:
                pass
            assert len(server._pending_results) == 1
            _, work = next(iter(server._pending_results.values()))
            assert server._protocol[work.ticket] == ("result_delivery", None)
            assert not server._native.quiescent() and not server.wait_closed(0)
            try:
                record.finish()
                raise AssertionError("faulted storage erased its owners")
            except ProtocolFaultError:
                pass
            print(json.dumps({"committed": True, "retained": True,
                              "bytes": context.resource_usage()["goal_storage_bytes"].current}), flush=True)
            # Deliberate conservative-retention case, not a clean-shutdown test.
            os._exit(0)
        asyncio.run(run())
    ''')
    completed = subprocess.run([sys.executable, "-c", source], check=False, capture_output=True, text=True, timeout=15)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    evidence = json.loads(completed.stdout.strip().splitlines()[-1])
    assert evidence["committed"] and evidence["retained"] and evidence["bytes"] > 64


def test_synchronous_owner_has_same_durable_protocol_fault_latch():
    import threading

    import pytest
    from dclpy.executors import _FAULTED_OWNERS, ExecutorState
    from dclpy.future import Future

    from dclpy import ProtocolFaultError, SingleThreadedExecutor

    owner = SingleThreadedExecutor.__new__(SingleThreadedExecutor)
    owner._lock = threading.RLock()
    owner._fault = owner._cause = None
    owner._state = ExecutorState.RUNNING
    owner._shutdown_barrier = Future()
    pending = Future()
    owner._futures = {pending}
    first = ProtocolFaultError("native terminal committed with missing owner")
    try:
        owner._record_fault(first)
        owner._record_fault(ProtocolFaultError("later error"))
        assert owner._fault is first and owner._cause is first
        assert owner.state is ExecutorState.STOPPING and owner in _FAULTED_OWNERS
        with pytest.raises(ProtocolFaultError, match="native terminal committed"):
            owner._shutdown_barrier.result(0)
        with pytest.raises(ProtocolFaultError, match="native terminal committed"):
            pending.result(0)
    finally:
        # This fixture owns no native work; remove only its deliberate retain.
        _FAULTED_OWNERS.discard(owner)
