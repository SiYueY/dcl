import math
import unittest

import dclpy
import _dclpy_test_types as test_types
from python_support import expect_dclpy_error, wait_spin, wait_until

TestMessage = test_types.TestMessage


class PythonTopicTest(unittest.TestCase):
    def test_version_qos_and_validation(self):
        self.assertEqual(dclpy.__version__, "0.1.0")
        self.assertEqual(dclpy.QoS.reliable().reliability, dclpy.Reliability.RELIABLE)
        self.assertEqual(dclpy.QoS.best_effort().reliability, dclpy.Reliability.BEST_EFFORT)
        self.assertEqual(dclpy.QoS().depth, 10)
        self.assertIsInstance(dclpy.ErrorCode.BAD_PARAMETER, dclpy.ErrorCode)
        self.assertIsInstance(dclpy.RequestState.PENDING, dclpy.RequestState)
        with self.assertRaises(TypeError):
            dclpy.QoS(reliability=1)
        with self.assertRaises(TypeError):
            dclpy.QoS(durability=1)

        expect_dclpy_error(dclpy.ErrorCode.BAD_PARAMETER, lambda: dclpy.Context(domain_id=233))
        expect_dclpy_error(dclpy.ErrorCode.BAD_PARAMETER, lambda: dclpy.Context(domain_id=-1))
        with self.assertRaises(TypeError):
            dclpy.Context(domain_id=True)
        with self.assertRaises(TypeError):
            dclpy.Context(domain_id="0")

        with dclpy.Context() as context:
            self.assertFalse(context.is_shutdown())
            self.assertTrue(context.ok())
            expect_dclpy_error(dclpy.ErrorCode.BAD_PARAMETER, lambda: context.create_node(""))
            expect_dclpy_error(dclpy.ErrorCode.BAD_PARAMETER, lambda: context.create_node("bad-name"))
            with self.assertRaises(TypeError):
                context.create_node(1)
            node = context.create_node("python_validation")
            self.assertEqual(node.get_name(), "python_validation")

            bad_qos = dclpy.QoS.reliable(10)
            bad_qos.max_blocking_time = -0.1
            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: node.create_publisher(TestMessage, "rt/bad_qos", bad_qos),
            )
            bad_qos = dclpy.QoS.reliable(10)
            bad_qos.max_blocking_time = math.nan
            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: node.create_publisher(TestMessage, "rt/bad_nan", bad_qos),
            )
            bad_qos = dclpy.QoS.reliable(10)
            bad_qos.max_blocking_time = math.inf
            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: node.create_publisher(TestMessage, "rt/bad_inf", bad_qos),
            )
            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: node.create_publisher(object, "rt/no_factory"),
            )
            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: node.create_publisher(TestMessage, "rt/bad_depth", dclpy.QoS.reliable(0)),
            )
            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: node.create_publisher(TestMessage, "", dclpy.QoS.reliable(10)),
            )

            pub = node.create_publisher(TestMessage, "rt/python_lifecycle", 10)
            self.assertEqual(pub.get_qos().depth, 10)
            self.assertIsNone(pub.destroy())
            self.assertFalse(node.destroy_publisher(pub))
            expect_dclpy_error(dclpy.ErrorCode.ALREADY_DELETED, pub.get_topic_name)
            node.destroy_node()
            expect_dclpy_error(
                dclpy.ErrorCode.ALREADY_DELETED,
                lambda: node.create_publisher(TestMessage, "rt/after_close"),
            )
        self.assertTrue(context.is_shutdown())
        self.assertFalse(context.ok())

    def test_pub_sub_callbacks_polling_and_errors(self):
        with dclpy.Context() as context:
            node = context.create_node("python_pubsub")
            received = []
            second = []

            def callback(message):
                if message.value == -1:
                    raise RuntimeError("callback failure")
                received.append(message.value)

            subscriber = node.create_subscriber(
                TestMessage,
                "rt/python_pubsub",
                callback,
                dclpy.QoS.reliable(10),
            )
            second_subscriber = node.create_subscriber(
                TestMessage,
                "rt/python_pubsub",
                lambda message: second.append(message.value),
                dclpy.QoS.reliable(10),
            )
            publisher = node.create_publisher(
                TestMessage, "rt/python_pubsub", dclpy.QoS.reliable(10)
            )
            executor = dclpy.Executor(context)
            self.assertTrue(executor.add_node(node))
            self.assertFalse(executor.add_node(node))
            self.assertTrue(
                wait_spin(
                    executor,
                    lambda: publisher.get_subscriber_count() >= 2
                    and subscriber.get_publisher_count() > 0,
                )
            )
            self.assertEqual(publisher.get_topic_name(), "rt/python_pubsub")
            self.assertEqual(subscriber.get_topic_name(), "rt/python_pubsub")

            self.assertIsNone(publisher.publish(TestMessage(-1)))
            self.assertIsNone(publisher.publish(TestMessage(42)))
            self.assertTrue(
                wait_spin(executor, lambda: received == [42] and 42 in second, 3.0)
            )

            poll_subscriber = node.create_subscriber(
                TestMessage, "rt/python_poll", None, dclpy.QoS.reliable(10)
            )
            poll_publisher = node.create_publisher(
                TestMessage, "rt/python_poll", dclpy.QoS.reliable(10)
            )
            self.assertTrue(
                wait_spin(executor, lambda: poll_publisher.get_subscriber_count() > 0)
            )
            out = TestMessage()
            self.assertFalse(poll_subscriber.subscribe(out, 0.0))
            self.assertFalse(poll_subscriber.subscribe(out, 0.03))
            poll_publisher.publish(TestMessage(7))
            self.assertTrue(poll_subscriber.subscribe(out, 1.0))
            self.assertEqual(out.value, 7)
            self.assertFalse(poll_subscriber.subscribe(out, 0.02))

            with self.assertRaises(TypeError):
                publisher.publish(object())
            expect_dclpy_error(
                dclpy.ErrorCode.BAD_PARAMETER,
                lambda: subscriber.subscribe(TestMessage(), 0.0),
            )
            with self.assertRaises(TypeError):
                subscriber.subscribe(TestMessage(), True)

            self.assertTrue(node.destroy_subscriber(poll_subscriber))
            self.assertTrue(node.destroy_publisher(poll_publisher))
            publisher.destroy()
            subscriber.destroy()
            second_subscriber.destroy()
            self.assertIsNone(executor.remove_node(node))
            executor.close()
            node.destroy_node()

    def test_qos_matching_and_transient_local(self):
        with dclpy.Context() as context:
            node = context.create_node("python_qos_match")

            best_effort_pub = node.create_publisher(
                TestMessage, "rt/python_qos_mismatch", dclpy.QoS.best_effort(10)
            )
            reliable_sub = node.create_subscriber(
                TestMessage, "rt/python_qos_mismatch", None, dclpy.QoS.reliable(10)
            )
            wait_until(lambda: False, 0.15)
            self.assertEqual(best_effort_pub.get_subscriber_count(), 0)
            self.assertEqual(reliable_sub.get_publisher_count(), 0)

            reliable_pub = node.create_publisher(
                TestMessage, "rt/python_qos_compatible", dclpy.QoS.reliable(10)
            )
            best_effort_sub = node.create_subscriber(
                TestMessage, "rt/python_qos_compatible", None, dclpy.QoS.best_effort(10)
            )
            self.assertTrue(
                wait_until(
                    lambda: reliable_pub.get_subscriber_count() > 0
                    and best_effort_sub.get_publisher_count() > 0
                )
            )

            durable_qos = dclpy.QoS(
                dclpy.Reliability.RELIABLE, dclpy.Durability.TRANSIENT_LOCAL, 10
            )
            durable_pub = node.create_publisher(
                TestMessage, "rt/python_qos_durable", durable_qos
            )
            durable_pub.publish(TestMessage(77))
            received = []
            durable_sub = node.create_subscriber(
                TestMessage,
                "rt/python_qos_durable",
                lambda message: received.append(message.value),
                durable_qos,
            )
            executor = dclpy.Executor(context)
            executor.add_node(node)
            self.assertTrue(
                wait_spin(executor, lambda: 77 in received, 3.0)
            )
            durable_sub.close()
            durable_pub.close()
            best_effort_sub.close()
            reliable_pub.close()
            reliable_sub.close()
            best_effort_pub.close()
            executor.close()
            node.close()


if __name__ == "__main__":
    unittest.main()
