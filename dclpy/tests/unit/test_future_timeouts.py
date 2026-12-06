import asyncio
from concurrent.futures import ThreadPoolExecutor

import pytest
from dclpy._time import _timeout

from dclpy import (
    DclpyTimeoutError,
    Future,
    InvalidArgumentError,
    InvalidStateError,
    ResourcePolicy,
)


@pytest.mark.parametrize("value", [True, False, -1, float("nan"), float("inf"), -float("inf"), 1e30, "1"])
def test_timeout_rejects_invalid_values_even_for_terminal_future(value):
    future = Future()
    future.set_result(7)
    for query in (future.result, future.exception):
        with pytest.raises(InvalidArgumentError):
            query(value)


def test_timeout_rounds_positive_values_up_to_nanoseconds():
    assert _timeout(None) is None
    assert _timeout(0) == 0
    assert _timeout(1e-12) == 1e-9
    assert _timeout(1.1e-9) == 2e-9


def test_caller_timeout_keeps_future_pending_and_later_result_visible():
    future = Future()
    with pytest.raises(DclpyTimeoutError):
        future.result(0)
    with pytest.raises(DclpyTimeoutError):
        future.exception(0.001)
    assert not future.done()
    future.set_result(42)
    assert future.result(0) == 42
    assert future.exception(0) is None


def test_pending_result_and_exception_wait_for_independent_producer():
    with ThreadPoolExecutor(max_workers=1) as pool:
        future = Future()
        waiting = pool.submit(future.result, 2)
        future.set_result("ready")
        assert waiting.result(3) == "ready"
        failed = Future()
        waiting_error = pool.submit(failed.exception, 2)
        error = RuntimeError("remote failed")
        failed.set_exception(error)
        assert waiting_error.result(3) is error
        with pytest.raises(RuntimeError, match="remote failed"):
            failed.result(0)
    canceled = Future()
    canceled.cancel()
    for query in (canceled.result, canceled.exception):
        with pytest.raises(asyncio.CancelledError):
            query(0)


def test_pending_owner_wait_is_rejected_but_terminal_and_poll_are_safe():
    class Context:
        _resource_policy = ResourcePolicy()

        def _reject_blocking_owner_wait(self):
            raise InvalidStateError("same Context owner")

    class Owner:
        context = Context()

        def _register_future(self, future):
            pass

        def _retire_future(self, future):
            pass

        def _begin_future_notification(self):
            pass

        def _end_future_notification(self):
            pass

    owner = Owner()
    future = Future(executor=owner)
    with pytest.raises(InvalidStateError, match="same Context"):
        future.result()
    with pytest.raises(InvalidStateError, match="same Context"):
        future.exception(1)
    with pytest.raises(DclpyTimeoutError):
        future.result(0)
    future.set_result(9)
    assert future.result() == 9
