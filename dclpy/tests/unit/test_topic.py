import time

import pytest

from dclpy import Context, Node
from dclpy import _dclpy as native
from dclpy.exceptions import AlreadyRegisteredError, EntityClosedError, InvalidStateError
from dclpy.qos import HistoryKind, HistoryPolicy, InvalidArgumentError, Qos, QosDuration
from std_msgs_dclpy.msg import String
from std_msgs_dclpy.msg import UInt8MultiArray


def test_uint8_sequence_byte_accessor_preserves_list_api_and_empty_data():
    image_bytes = UInt8MultiArray(data=[0, 128, 255])
    assert image_bytes.data_bytes == b"\x00\x80\xff"
    assert image_bytes.data == [0, 128, 255]
    image_bytes.data = []
    assert image_bytes.data_bytes == b""


def test_qos_values_and_invalid_duration_access():
    qos = Qos.keep_last(3)
    qos.set_deadline(QosDuration.finite(4000))
    qos.set_max_blocking_time(QosDuration.finite(17000000))
    converted = qos._to_native()
    assert converted.depth == 3
    assert converted.deadline.nanoseconds == 4000
    assert Qos._from_native(converted).max_blocking_time().nanoseconds == 17000000
    with pytest.raises(InvalidArgumentError):
        Qos().set_history(HistoryPolicy(HistoryKind.UNKNOWN, 0))
    with pytest.raises(InvalidArgumentError):
        Qos.keep_last(0)
    with pytest.raises(InvalidStateError):
        QosDuration.infinite().nanoseconds
    keep_all = Qos()
    keep_all.set_history(HistoryPolicy(HistoryKind.KEEP_ALL, 0))
    assert keep_all._to_native().depth == 0


def test_real_topic_receive_private_instance_and_dispatch_close_barrier():
    context = Context(domain_id=202)
    node = Node("topic_test", context=context)
    subscriber = node.create_subscription(String, "/dclpy_topic_test", lambda msg: None, 10)
    publisher = node.create_publisher(String, "/dclpy_topic_test", 10)
    wait_set = native._WaitSet(context._native)
    token = wait_set.add(subscriber._native, 1)
    batch = None
    try:
        with pytest.raises(AlreadyRegisteredError):
            wait_set.add(subscriber._native, 2)
        deadline = time.monotonic() + 5
        message = None
        while time.monotonic() < deadline and message is None:
            publisher.publish(String(data="snapshot"))
            batch = wait_set.wait(0.1)
            for entry in batch.entries:
                received = subscriber._take(entry.pin)
                message = None if received is None else received[0]
            if message is None:
                batch.release()
                batch = None
        assert message.data == "snapshot"
        # Existing batch pins hold native destruction through CLOSING.
        subscriber.close()
        wait_set.remove(token)
        assert not subscriber.wait_closed(0)
        batch.release()
        batch = None
        assert subscriber.wait_closed(1)
        with pytest.raises(EntityClosedError):
            publisher.close()
            publisher.publish(String())
    finally:
        if batch is not None:
            batch.release()
        wait_set.close()
        context.shutdown(timeout=5)
