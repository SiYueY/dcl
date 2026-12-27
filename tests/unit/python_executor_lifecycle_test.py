import signal
import threading
import time
import unittest

import dclpy
import _dclpy_test_types as test_types
from python_support import expect_dclpy_error, wait_spin, wait_until

TestMessage = test_types.TestMessage
TestService = test_types.TestService


class PythonExecutorLifecycleTest(unittest.TestCase):
    def test_rclpy_style_workflow_and_done_callbacks(self):
        dclpy.init()
        try:
            self.assertTrue(dclpy.ok())
            node = dclpy.Node("rclpy_style")
            self.assertEqual(node.get_name(), "rclpy_style")
            received = []
            subscriber = node.create_subscriber(
                TestMessage,
                "rt/rclpy_pubsub",
                lambda message: received.append(message.value),
                10,
            )
            publisher = node.create_publisher(TestMessage, "rt/rclpy_pubsub", 10)
            for _ in range(300):
                dclpy.spin_once(node, timeout_sec=0.005)
                if publisher.get_subscriber_count() > 0:
                    break
            self.assertGreater(publisher.get_subscriber_count(), 0)
            publisher.publish(TestMessage(11))
            for _ in range(100):
                dclpy.spin_once(node, timeout_sec=0.005)
                if received:
                    break
            self.assertEqual(received, [11])

            def service_callback(request, response):
                response.value = request.value * 2
                return response

            server = node.create_server(
                TestService, "rq/rclpy_req", "rr/rclpy_resp", service_callback
            )
            client = node.create_client(TestService, "rq/rclpy_req", "rr/rclpy_resp")
            self.assertTrue(client.wait_for_service(1.0))
            future = client.call_async(TestMessage(6))
            done_states = []
            future.add_done_callback(lambda completed: done_states.append(completed.state()))
            dclpy.spin_until_future_complete(node, future, timeout_sec=1.0)
            self.assertTrue(future.done())
            self.assertEqual(future.result().value, 12)
            self.assertEqual(done_states, [dclpy.RequestState.SUCCEEDED])

            completed = []
            future.add_done_callback(lambda completed_future: completed.append(completed_future))
            self.assertEqual(completed, [future])

            first = dclpy.create_node("rclpy_created")
            self.assertEqual(first.get_name(), "rclpy_created")
            first.destroy_node()
            subscriber.destroy()
            publisher.destroy()
            client.destroy()
            server.destroy()
            node.destroy_node()
        finally:
            dclpy.shutdown()
        self.assertFalse(dclpy.ok())

    def test_context_manager_destroy_and_version(self):
        self.assertEqual(dclpy.__version__, "0.1.0")
        with dclpy.Context(domain_id=0) as context:
            self.assertTrue(context.ok())
            node = context.create_node("destroy_node")
            pub = node.create_publisher(TestMessage, "rt/destroy_pub", 10)
            sub = node.create_subscriber(TestMessage, "rt/destroy_pub", None, 10)
            self.assertTrue(node.destroy_publisher(pub))
            self.assertTrue(node.destroy_subscriber(sub))
            self.assertFalse(node.destroy_publisher(pub))
            self.assertFalse(node.destroy_subscriber(sub))
            node.destroy_node()
            expect_dclpy_error(
                dclpy.ErrorCode.ALREADY_DELETED,
                lambda: node.create_publisher(TestMessage, "rt/closed"),
            )
        self.assertTrue(context.is_shutdown())

    def test_executor_attach_modes_and_errors(self):
        with dclpy.Context() as context:
            node = context.create_node("python_executor")
            other_context = dclpy.Context()
            other_node = other_context.create_node("python_executor_other")
            executor = dclpy.Executor(context)

            self.assertTrue(executor.add_node(node))
            self.assertFalse(executor.add_node(node))
            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: executor.add_node(other_node),
            )
            executor.spin_once(0.0)
            with self.assertRaises(TypeError):
                executor.spin_once("bad")
            self.assertIsNone(executor.remove_node(node))
            self.assertIsNone(executor.remove_node(node))
            self.assertIsNone(executor.remove_node(node))
            executor.add_node(node)
            executor.request_stop()
            self.assertTrue(executor.is_stopped())
            executor.reset_stop()
            self.assertFalse(executor.is_stopped())
            executor.close()
            self.assertTrue(executor.is_closed())
            executor.close()
            expect_dclpy_error(
                dclpy.ErrorCode.ALREADY_DELETED,
                lambda: executor.add_node(node),
            )
            expect_dclpy_error(
                dclpy.ErrorCode.ALREADY_DELETED,
                lambda: executor.spin_once(0.0),
            )
            other_context.shutdown()
            node.close()
            other_node.close()

    def test_executor_thread_stop_remove_and_keyboard_interrupt(self):
        with dclpy.Context() as context:
            node = context.create_node("python_executor_thread")
            executor = dclpy.Executor(context)
            executor.add_node(node)
            errors = []

            def spin_thread():
                try:
                    executor.spin()
                except BaseException as error:  # pragma: no cover
                    errors.append(error)

            thread = threading.Thread(target=spin_thread)
            thread.start()
            time.sleep(0.05)
            executor.request_stop()
            thread.join(timeout=2.0)
            self.assertFalse(thread.is_alive())
            self.assertEqual(errors, [])
            self.assertTrue(executor.is_stopped())
            executor.reset_stop()
            self.assertFalse(executor.is_stopped())

            block_errors = []

            def spin_once_none_thread():
                try:
                    executor.spin_once(timeout_sec=None)
                except BaseException as error:  # pragma: no cover
                    block_errors.append(error)

            blocking = threading.Thread(target=spin_once_none_thread)
            blocking.start()
            time.sleep(0.05)
            executor.request_stop()
            blocking.join(timeout=2.0)
            self.assertFalse(blocking.is_alive())
            self.assertEqual(block_errors, [])
            executor.reset_stop()
            executor.close()
            node.close()

        if hasattr(signal, "setitimer"):
            with dclpy.Context() as context:
                node = context.create_node("python_interrupt")
                executor = dclpy.Executor(context)
                executor.add_node(node)

                def interrupt(signum, frame):
                    raise KeyboardInterrupt

                previous = signal.signal(signal.SIGALRM, interrupt)
                try:
                    signal.setitimer(signal.ITIMER_REAL, 0.05)
                    with self.assertRaises(KeyboardInterrupt):
                        executor.spin()
                finally:
                    signal.setitimer(signal.ITIMER_REAL, 0.0)
                    signal.signal(signal.SIGALRM, previous)
                self.assertTrue(executor.is_stopped())
                executor.close()
                node.close()

    def test_wait_for_service_none_interrupted_by_close(self):
        with dclpy.Context() as context:
            node = context.create_node("python_wait_none")
            client = node.create_client(
                TestService, "rq/python_wait_none_req", "rr/python_wait_none_resp"
            )
            result = []

            def waiter():
                try:
                    result.append(client.wait_for_service(None))
                except BaseException as error:  # pragma: no cover
                    result.append(error)

            thread = threading.Thread(target=waiter)
            thread.start()
            time.sleep(0.05)
            client.close()
            thread.join(timeout=2.0)
            self.assertFalse(thread.is_alive())
            self.assertEqual(result, [False])
            node.close()


if __name__ == "__main__":
    unittest.main()
