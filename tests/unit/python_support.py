import time

import dclpy


def wait_until(predicate, timeout=3.0, interval=0.005):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(interval)
    return predicate()


def wait_spin(executor, predicate, timeout=3.0, interval=0.005):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        executor.spin_once(timeout_sec=interval)
    return predicate()


def expect_dclpy_error(expected_code, callback):
    try:
        callback()
    except dclpy.DclpyError as error:
        assert error.code == expected_code, (error.code, expected_code, str(error))
        return error
    raise AssertionError(f"expected DclpyError({expected_code}) was not raised")
