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
            work = next(iter(server._pending_results.values()))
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
