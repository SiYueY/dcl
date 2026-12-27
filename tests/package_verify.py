#!/usr/bin/env python3
import argparse
import os
import subprocess
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description="Verify extracted dclcpp/dclpy package")
    parser.add_argument("prefix", help="Extracted package prefix")
    parser.add_argument("--python", required=True, help="Python interpreter for dclpy")
    parser.add_argument("--python-version", required=True, help="Expected X.Y Python version")
    parser.add_argument("--expected-version", default="0.1.0")
    parser.add_argument("--test-types-dir", default="")
    args = parser.parse_args()

    prefix = Path(args.prefix).resolve()
    site_packages = prefix / "lib" / f"python{args.python_version}" / "site-packages"
    python_path = [str(site_packages)]
    if args.test_types_dir:
        python_path.append(str(Path(args.test_types_dir).resolve()))
    env = os.environ.copy()
    env.pop("LD_LIBRARY_PATH", None)
    env["PYTHONPATH"] = os.pathsep.join(python_path)
    script = """
import dclpy
assert dclpy.__version__ == {expected!r}, dclpy.__version__
with dclpy.Context() as context:
    node = context.create_node("package_verify")
    assert node.get_name() == "package_verify"
    node.destroy_node()
assert context.is_shutdown()
{type_check}
print("PACKAGE_PYTHON_OK", dclpy.__version__)
"""
    type_check = ""
    if args.test_types_dir:
        type_check = """
import _dclpy_test_types as test_types
received = []
with dclpy.Context() as context:
    node = context.create_node("package_topic")
    subscriber = node.create_subscriber(
        test_types.TestMessage, "rt/package_verify", None, dclpy.QoS.reliable(10)
    )
    publisher = node.create_publisher(
        test_types.TestMessage, "rt/package_verify", dclpy.QoS.reliable(10)
    )
    import time
    deadline = time.monotonic() + 5.0
    while publisher.get_subscriber_count() == 0 and time.monotonic() < deadline:
        time.sleep(0.005)
    assert publisher.get_subscriber_count() > 0
    publisher.publish(test_types.TestMessage(99))
    message = test_types.TestMessage()
    assert subscriber.subscribe(message, 2.0)
    assert message.value == 99
    subscriber.close()
    publisher.close()
    node.close()
"""
    script = script.format(
        expected=args.expected_version, type_check=type_check
    )
    result = subprocess.run([args.python, "-c", script], env=env, text=True)
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
