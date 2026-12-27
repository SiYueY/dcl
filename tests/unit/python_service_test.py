import unittest

import dclpy
import _dclpy_test_types as test_types
from python_support import expect_dclpy_error, wait_spin

TestMessage = test_types.TestMessage
TestService = test_types.TestService


class PythonServiceTest(unittest.TestCase):
    def test_multiple_clients_and_payloads(self):
        with dclpy.Context() as context:
            node = context.create_node("python_service_multi")

            def handle(request, response):
                response.value = request.value * 2
                return response

            server = node.create_server(
                TestService,
                "rq/python_multi_req",
                "rr/python_multi_resp",
                handle,
            )
            client_a = node.create_client(
                TestService,
                "rq/python_multi_req",
                "rr/python_multi_resp",
                options=dclpy.Client.Options(pending=8, default_timeout=1.0),
            )
            client_b = node.create_client(
                TestService,
                "rq/python_multi_req",
                "rr/python_multi_resp",
                options=dclpy.Client.Options(pending=8, default_timeout=1.0),
            )
            executor = dclpy.Executor(context)
            executor.add_node(node)
            self.assertTrue(
                wait_spin(
                    executor,
                    lambda: client_a.service_is_ready() and client_b.service_is_ready(),
                )
            )
            self.assertEqual(client_a.get_request_topic_name(), "rq/python_multi_req")
            self.assertEqual(server.get_response_topic_name(), "rr/python_multi_resp")

            futures = []
            for value in range(4):
                futures.append((client_a.call_async(TestMessage(value)), value * 2))
                futures.append((client_b.call_async(TestMessage(value + 50)), (value + 50) * 2))
            self.assertTrue(
                wait_spin(
                    executor,
                    lambda: all(future.done() for future, _ in futures),
                )
            )
            for future, expected in futures:
                self.assertEqual(future.state(), dclpy.RequestState.SUCCEEDED)
                self.assertEqual(future.result().value, expected)
                self.assertIsNone(future.exception())

            client_a.close()
            client_b.close()
            server.close()
            executor.close()
            node.close()

    def test_pending_timeout_cancel_stop_and_wait_for_service(self):
        with dclpy.Context() as context:
            node = context.create_node("python_service_states")
            client = node.create_client(
                TestService,
                "rq/python_pending_req",
                "rr/python_pending_resp",
                options=dclpy.Client.Options(pending=2, default_timeout=0.04),
            )
            executor = dclpy.Executor(context)
            executor.add_node(node)

            self.assertFalse(client.wait_for_service(0.02))
            first = client.async_send_request(TestMessage(1))
            second = client.async_send_request(TestMessage(2), 0.03)
            expect_dclpy_error(
                dclpy.ErrorCode.OUT_OF_RESOURCES,
                lambda: client.async_send_request(TestMessage(3)),
            )
            self.assertIsNone(first.result())
            self.assertTrue(wait_spin(executor, lambda: first.done() and second.done()))
            self.assertEqual(first.state(), dclpy.RequestState.TIMED_OUT)
            self.assertEqual(second.state(), dclpy.RequestState.TIMED_OUT)
            self.assertEqual(first.exception().code, dclpy.ErrorCode.TIMEOUT)
            expect_dclpy_error(dclpy.ErrorCode.TIMEOUT, first.result)

            timed_ready = client.async_send_request(TestMessage(4), 5.0)
            self.assertIsNone(timed_ready.cancel())
            self.assertTrue(timed_ready.cancelled())
            self.assertFalse(timed_ready.done())
            self.assertIsNone(timed_ready.result())
            self.assertIsNone(timed_ready.exception())
            self.assertIsNone(timed_ready.cancel())

            reusable = client.async_send_request(TestMessage(5), 5.0)
            self.assertEqual(reusable.state(), dclpy.RequestState.PENDING)
            self.assertIsNone(reusable.cancel())
            self.assertTrue(reusable.cancelled())
            self.assertEqual(reusable.state(), dclpy.RequestState.CANCELLED)

            stopped = client.async_send_request(TestMessage(6), 5.0)
            executor.request_stop()
            self.assertEqual(stopped.state(), dclpy.RequestState.STOPPED)
            self.assertEqual(stopped.exception().code, dclpy.ErrorCode.NOT_ENABLED)
            self.assertTrue(executor.is_stopped())
            expect_dclpy_error(
                dclpy.ErrorCode.NOT_ENABLED,
                lambda: client.async_send_request(TestMessage(7)),
            )
            executor.reset_stop()
            self.assertFalse(executor.is_stopped())

            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: client.async_send_request(TestMessage(8), 0.0),
            )
            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: client.async_send_request(TestMessage(8), float("nan")),
            )

            client.close()
            expect_dclpy_error(dclpy.ErrorCode.ALREADY_DELETED, lambda: client.wait_for_service(0.0))
            expect_dclpy_error(dclpy.ErrorCode.ALREADY_DELETED, client.service_is_ready)
            expect_dclpy_error(dclpy.ErrorCode.ALREADY_DELETED, client.get_request_topic_name)
            client.close()
            executor.close()
            node.close()

    def test_handler_exception_mutation_and_validation(self):
        with dclpy.Context() as context:
            node = context.create_node("python_service_errors")

            def mutate(request, response):
                response.value = request.value + 5
                return None

            server = node.create_server(
                TestService,
                "rq/python_mutate_req",
                "rr/python_mutate_resp",
                mutate,
            )
            client = node.create_client(
                TestService,
                "rq/python_mutate_req",
                "rr/python_mutate_resp",
                options=dclpy.Client.Options(default_timeout=1.0),
            )
            executor = dclpy.Executor(context)
            executor.add_node(node)
            self.assertTrue(wait_spin(executor, client.service_is_ready))
            future = client.call_async(TestMessage(9))
            self.assertTrue(wait_spin(executor, future.done))
            self.assertEqual(future.result().value, 14)
            client.close()
            server.close()

            def failing(request, response):
                raise RuntimeError("handler failure")

            server = node.create_server(
                TestService,
                "rq/python_fail_req",
                "rr/python_fail_resp",
                failing,
            )
            client = node.create_client(
                TestService,
                "rq/python_fail_req",
                "rr/python_fail_resp",
                options=dclpy.Client.Options(default_timeout=0.2),
            )
            self.assertTrue(wait_spin(executor, client.service_is_ready))
            failed = client.async_send_request(TestMessage(1), 0.05)
            self.assertTrue(wait_spin(executor, failed.done))
            self.assertEqual(failed.state(), dclpy.RequestState.TIMED_OUT)
            self.assertEqual(failed.exception().code, dclpy.ErrorCode.TIMEOUT)

            class BadService:
                pass

            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: node.create_server(
                    BadService, "rq/bad_req", "rr/bad_resp", mutate
                ),
            )
            with self.assertRaises(TypeError):
                node.create_server(
                    TestService, "rq/bad_req2", "rr/bad_resp2", None
                )
            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: node.create_client(
                    TestService, "rq/same", "rq/same"
                ),
            )
            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: dclpy.Client.Options(pending=0),
            )
            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: node.create_client(
                    TestService,
                    "rq/bad_timeout",
                    "rr/bad_timeout",
                    options=dclpy.Client.Options(default_timeout=0.0),
                ),
            )
            client.close()
            server.close()
            executor.close()
            node.close()


if __name__ == "__main__":
    unittest.main()
