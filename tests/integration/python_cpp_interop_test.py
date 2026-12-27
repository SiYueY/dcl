import os
import subprocess
import sys
import time
import unittest
from pathlib import Path

import dclpy
import _dclpy_test_types as test_types

TestMessage = test_types.TestMessage
TestService = test_types.TestService

HELPER = os.environ.get("DCL_INTEROP_HELPER")
if not HELPER and len(sys.argv) > 1:
    HELPER = sys.argv[1]


def helper_command(*args):
    if not HELPER:
        raise RuntimeError("DCL_INTEROP_HELPER is not set")
    return [HELPER, *[str(arg) for arg in args]]


def wait_until(predicate, timeout=5.0, interval=0.005):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(interval)
    return predicate()


def wait_spin(executor, predicate, timeout=5.0, interval=0.005):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        executor.spin_once(timeout_sec=interval)
    return predicate()


def parse_value(output):
    for line in output.splitlines():
        if line.startswith("VALUE "):
            return int(line.split()[1])
    raise AssertionError(f"helper did not print VALUE: {output!r}")


class PythonCppInteropTest(unittest.TestCase):
    def test_cpp_publish_to_python_subscribe(self):
        with dclpy.Context(domain_id=42) as context:
            node = context.create_node("interop_py_sub")
            subscriber = node.create_subscriber(
                TestMessage, "rt/interop_cpp_to_py", None, dclpy.QoS.reliable(10)
            )
            process = subprocess.Popen(
                helper_command("publish", "rt/interop_cpp_to_py", 23),
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            try:
                message = TestMessage()
                self.assertTrue(subscriber.subscribe(message, 5.0))
                output, error = process.communicate(timeout=5.0)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait()
                if process.stdout:
                    process.stdout.close()
                if process.stderr:
                    process.stderr.close()
            self.assertEqual(process.returncode, 0, error)
            self.assertEqual(message.value, 23)
            subscriber.close()
            node.close()

    def test_python_publish_to_cpp_subscribe(self):
        process = subprocess.Popen(
            helper_command("subscribe", "rt/interop_py_to_cpp", 5000),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            with dclpy.Context(domain_id=42) as context:
                node = context.create_node("interop_py_pub")
                publisher = node.create_publisher(
                    TestMessage, "rt/interop_py_to_cpp", dclpy.QoS.reliable(10)
                )
                self.assertTrue(
                    wait_until(lambda: publisher.get_subscriber_count() > 0, 5.0)
                )
                publisher.publish(TestMessage(31))
                output, error = process.communicate(timeout=5.0)
                self.assertEqual(process.returncode, 0, error)
                self.assertEqual(parse_value(output), 31)
                publisher.close()
                node.close()
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()

    def test_python_client_to_cpp_server(self):
        process = subprocess.Popen(
            helper_command("serve", "rq/interop_py_client", "rr/interop_py_client", 100),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            with dclpy.Context(domain_id=42) as context:
                node = context.create_node("interop_py_client")
                client = node.create_client(
                    TestService,
                    "rq/interop_py_client",
                    "rr/interop_py_client",
                    options=dclpy.Client.Options(default_timeout=5.0),
                )
                self.assertTrue(client.wait_for_service(5.0))
                executor = dclpy.Executor(context)
                executor.add_node(node)
                future = client.call_async(TestMessage(5))
                self.assertTrue(wait_spin(executor, future.done, 5.0))
                self.assertEqual(future.result().value, 105)
                output, error = process.communicate(timeout=5.0)
                self.assertEqual(process.returncode, 0, error)
                client.close()
                executor.close()
                node.close()
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()

    def test_cpp_client_to_python_server(self):
        with dclpy.Context(domain_id=42) as context:
            node = context.create_node("interop_py_server")

            def handle(request, response):
                response.value = request.value + 200
                return response

            server = node.create_server(
                TestService,
                "rq/interop_cpp_client",
                "rr/interop_cpp_client",
                handle,
            )
            executor = dclpy.Executor(context)
            executor.add_node(node)
            process = subprocess.Popen(
                helper_command("call", "rq/interop_cpp_client", "rr/interop_cpp_client", 7),
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            try:
                deadline = time.monotonic() + 10.0
                while process.poll() is None and time.monotonic() < deadline:
                    executor.spin_once(timeout_sec=0.02)
                output, error = process.communicate(timeout=5.0)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait()
                if process.stdout:
                    process.stdout.close()
                if process.stderr:
                    process.stderr.close()
            self.assertEqual(process.returncode, 0, error)
            self.assertEqual(parse_value(output), 207)
            server.close()
            executor.close()
            node.close()


if __name__ == "__main__":
    unittest.main()
