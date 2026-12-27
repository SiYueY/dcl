import threading
import time
import unittest

import dclpy
import _dclpy_test_types as test_types
from python_support import wait_spin, wait_until

TestMessage = test_types.TestMessage
TestService = test_types.TestService


class PythonConcurrencyTest(unittest.TestCase):
    def test_concurrent_publish(self):
        with dclpy.Context() as context:
            node = context.create_node("python_concurrent_publish")
            received = []
            subscriber = node.create_subscriber(
                TestMessage,
                "rt/python_concurrent_publish",
                lambda message: received.append(message.value),
                dclpy.QoS.reliable(200),
            )
            publisher = node.create_publisher(
                TestMessage,
                "rt/python_concurrent_publish",
                dclpy.QoS.reliable(200),
            )
            executor = dclpy.Executor(context)
            executor.add_node(node)
            self.assertTrue(
                wait_spin(
                    executor,
                    lambda: publisher.get_subscriber_count() > 0
                    and subscriber.get_publisher_count() > 0,
                )
            )
            errors = []
            lock = threading.Lock()

            def writer(worker):
                for index in range(25):
                    try:
                        publisher.publish(TestMessage(worker * 1000 + index))
                    except BaseException as error:  # pragma: no cover
                        with lock:
                            errors.append(error)

            threads = [threading.Thread(target=writer, args=(index,)) for index in range(4)]
            for thread in threads:
                thread.start()
            self.assertTrue(
                wait_spin(executor, lambda: len(received) >= 100, 5.0)
            )
            for thread in threads:
                thread.join(timeout=2.0)
                self.assertFalse(thread.is_alive())
            self.assertEqual(errors, [])
            self.assertEqual(len(received), 100)
            self.assertEqual(len(set(received)), 100)
            publisher.close()
            subscriber.close()
            executor.close()
            node.close()

    def test_concurrent_publish_close_race(self):
        with dclpy.Context() as context:
            node = context.create_node("python_close_race")
            publisher = node.create_publisher(
                TestMessage, "rt/python_close_race", dclpy.QoS.reliable(10)
            )
            attempts = [0]
            saw_closed = [False]
            unexpected = []

            def writer():
                for index in range(5000):
                    try:
                        publisher.publish(TestMessage(index))
                        attempts[0] += 1
                    except dclpy.DclpyError as error:
                        if error.code in (
                            dclpy.ErrorCode.ALREADY_DELETED,
                            dclpy.ErrorCode.PRECONDITION_NOT_MET,
                        ):
                            saw_closed[0] = True
                            return
                        unexpected.append(error)
                        return

            thread = threading.Thread(target=writer)
            thread.start()
            self.assertTrue(wait_until(lambda: attempts[0] >= 5))
            publisher.close()
            thread.join(timeout=2.0)
            self.assertFalse(thread.is_alive())
            self.assertEqual(unexpected, [])
            self.assertTrue(saw_closed[0] or attempts[0] == 5000)
            node.close()

    def test_concurrent_client_requests(self):
        with dclpy.Context() as context:
            node = context.create_node("python_concurrent_clients")

            def handle(request, response):
                response.value = request.value + 1000
                return response

            server = node.create_server(
                TestService,
                "rq/python_concurrent_req",
                "rr/python_concurrent_resp",
                handle,
                qos=dclpy.QoS.reliable(200),
            )
            clients = [
                node.create_client(
                    TestService,
                    "rq/python_concurrent_req",
                    "rr/python_concurrent_resp",
                    options=dclpy.Client.Options(
                        qos=dclpy.QoS.reliable(200), pending=32, default_timeout=5.0
                    ),
                )
                for _ in range(4)
            ]
            executor = dclpy.Executor(context)
            executor.add_node(node)
            self.assertTrue(
                wait_spin(
                    executor,
                    lambda: all(client.service_is_ready() for client in clients),
                    5.0,
                )
            )
            futures = []
            lock = threading.Lock()
            unexpected = []

            def worker(index):
                try:
                    local = []
                    for request_index in range(10):
                        value = index * 100 + request_index
                        future = clients[index].call_async(TestMessage(value))
                        local.append((future, value + 1000))
                    with lock:
                        futures.extend(local)
                except BaseException as error:  # pragma: no cover
                    with lock:
                        unexpected.append(error)

            threads = [threading.Thread(target=worker, args=(index,)) for index in range(4)]
            for thread in threads:
                thread.start()
            for thread in threads:
                thread.join(timeout=2.0)
                self.assertFalse(thread.is_alive())
            self.assertEqual(unexpected, [])
            self.assertEqual(len(futures), 40)
            self.assertTrue(
                wait_spin(
                    executor,
                    lambda: all(
                        future.state() != dclpy.RequestState.PENDING
                        for future, _ in futures
                    ),
                    10.0,
                )
            )
            for future, expected in futures:
                self.assertEqual(future.state(), dclpy.RequestState.SUCCEEDED)
                self.assertEqual(future.result().value, expected)
            for client in clients:
                client.close()
            server.close()
            executor.close()
            node.close()


if __name__ == "__main__":
    unittest.main()
