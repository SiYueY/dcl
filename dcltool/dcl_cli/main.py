"""Entry point and argument parser for the official `dcl` CLI."""
from __future__ import annotations

import argparse
import os
import sys
from typing import Any, Callable

import dclpy

from . import commands_core, commands_ext, mcap_commands
from .exit_codes import EXIT_OK, EXIT_USAGE, ToolFailure, classify_exception, emit_error
from .runtime import SessionConfig


class _CliArgumentParser(argparse.ArgumentParser):
    def error(self, message: str) -> None:
        raise ToolFailure(
            exit_code=EXIT_USAGE,
            category="UsageError",
            operation="cli parse",
            target=self.prog,
            diagnostic=message,
        )


def _default_domain_id() -> int:
    raw = os.environ.get("ROS_DOMAIN_ID", "0").strip()
    try:
        val = int(raw)
        if val < 0:
            raise ValueError("negative")
        return val
    except ValueError:
        return 0


def build_parser() -> argparse.ArgumentParser:
    parser = _CliArgumentParser(
        prog="dcl",
        description="Official DCL CLI built strictly on the public DCLPY Client API",
    )
    parser.add_argument(
        "--domain-id",
        type=int,
        default=_default_domain_id(),
        help="DDS domain id (default: $ROS_DOMAIN_ID or 0)",
    )
    parser.add_argument(
        "--mode",
        choices=("ros2", "dds"),
        default="ros2",
        help="DCL runtime mode (default: ros2)",
    )
    parser.add_argument(
        "--output",
        choices=("text", "json"),
        default="text",
        help="Output format (default: text)",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=5.0,
        help="Caller deadline in seconds (default: 5.0)",
    )
    parser.add_argument(
        "--discover-timeout",
        type=float,
        default=0.5,
        help="Graph discovery spin window in seconds (default: 0.5)",
    )
    parser.add_argument(
        "--include-hidden",
        action="store_true",
        help="Include hidden/internal DCL/ROS entities",
    )
    parser.add_argument(
        "--enable-statistics",
        action="store_true",
        help="Enable observability statistics collection on tool Context",
    )
    parser.add_argument(
        "--debug",
        action="store_true",
        help="Include exception tracebacks in error diagnostics",
    )

    sub = parser.add_subparsers(dest="command", required=True)

    # --- node ---
    p_node = sub.add_parser("node", help="Inspect logical nodes")
    s_node = p_node.add_subparsers(dest="subcommand", required=True)
    p = s_node.add_parser("list", help="List discovered logical nodes")
    p.set_defaults(handler=commands_core.cmd_node_list, op="node list", target_attr=None)
    p = s_node.add_parser("info", help="Show endpoints of a logical node")
    p.add_argument("node", help="Logical node FQN")
    p.set_defaults(handler=commands_core.cmd_node_info, op="node info", target_attr="node")
    p = s_node.add_parser("stats", help="Query observability statistics for a node")
    p.add_argument("node", help="Logical node FQN")
    p.set_defaults(handler=commands_ext.cmd_node_stats, op="node stats", target_attr="node")

    # --- topic ---
    p_topic = sub.add_parser("topic", help="Inspect and interact with topics")
    s_topic = p_topic.add_subparsers(dest="subcommand", required=True)
    p = s_topic.add_parser("list", help="List discovered topics")
    p.add_argument("-t", "--show-types", action="store_true", help="Include topic types")
    p.set_defaults(handler=commands_core.cmd_topic_list, op="topic list", target_attr=None)
    p = s_topic.add_parser("info", help="Show publishers and subscribers for a topic")
    p.add_argument("topic", help="Logical topic name")
    p.set_defaults(handler=commands_core.cmd_topic_info, op="topic info", target_attr="topic")
    p = s_topic.add_parser("idl", help="Show verified OMG IDL schema for a topic")
    p.add_argument("topic", help="Logical topic name")
    p.add_argument("--archive", default=None, help="Optional TypeArchive file for cold inspection")
    p.set_defaults(handler=commands_ext.cmd_topic_idl, op="topic idl", target_attr="topic")
    p = s_topic.add_parser("keys", help="Show verified key members for a topic")
    p.add_argument("topic", help="Logical topic name")
    p.add_argument("--archive", default=None, help="Optional TypeArchive file for cold inspection")
    p.set_defaults(handler=commands_ext.cmd_topic_keys, op="topic keys", target_attr="topic")
    p = s_topic.add_parser("echo", help="Subscribe and print topic samples (typed or generic fallback)")
    p.add_argument("topic", help="Logical topic name")
    p.add_argument("--type", default=None, help="Optional explicit interface type")
    p.add_argument("--archive", default=None, help="Optional TypeArchive file for generic decode")
    p.add_argument("--count", type=int, default=None, help="Stop after N samples")
    p.add_argument("--duration", type=float, default=None, help="Stop after duration in seconds")
    p.add_argument("--raw", action="store_true", help="Output raw CDR bytes without decoding")
    p.add_argument("--transient-local", action="store_true", help="Use TRANSIENT_LOCAL durability")
    p.set_defaults(handler=commands_ext.cmd_topic_echo, op="topic echo", target_attr="topic")
    p = s_topic.add_parser("pub", help="Publish samples to a topic (typed or generic fallback)")
    p.add_argument("topic", help="Logical topic name")
    p.add_argument("type", help="Interface or wire type name")
    p.add_argument("value", nargs="?", default="{}", help="YAML/JSON payload")
    p.add_argument("--once", action="store_true", help="Publish once and exit")
    p.add_argument("--times", type=int, default=1, help="Number of samples to publish (default: 1)")
    p.add_argument("--rate", type=float, default=1.0, help="Publish rate in Hz (default: 1.0)")
    p.add_argument("--archive", default=None, help="Optional TypeArchive file for generic publish")
    p.add_argument("--transient-local", action="store_true", help="Use TRANSIENT_LOCAL durability")
    p.set_defaults(handler=commands_ext.cmd_topic_pub, op="topic pub", target_attr="topic")
    p = s_topic.add_parser("hz", help="Measure topic arrival rate locally")
    p.add_argument("topic", help="Logical topic name")
    p.add_argument("--type", default=None, help="Optional explicit interface type")
    p.add_argument("--archive", default=None, help="Optional TypeArchive file")
    p.add_argument("--count", type=int, default=None, help="Sample count limit")
    p.add_argument("--duration", type=float, default=None, help="Measurement duration in seconds")
    p.set_defaults(handler=commands_ext.cmd_topic_hz, op="topic hz", target_attr="topic")
    p = s_topic.add_parser("bw", help="Measure topic bandwidth locally")
    p.add_argument("topic", help="Logical topic name")
    p.add_argument("--type", default=None, help="Optional explicit interface type")
    p.add_argument("--archive", default=None, help="Optional TypeArchive file")
    p.add_argument("--count", type=int, default=None, help="Sample count limit")
    p.add_argument("--duration", type=float, default=None, help="Measurement duration in seconds")
    p.set_defaults(handler=commands_ext.cmd_topic_bw, op="topic bw", target_attr="topic")
    p = s_topic.add_parser("latency", help="Query topic latency statistics")
    p.add_argument("topic", help="Logical topic name")
    p.set_defaults(handler=commands_ext.cmd_topic_latency, op="topic latency", target_attr="topic")
    p = s_topic.add_parser("loss", help="Query topic packet/byte loss statistics")
    p.add_argument("topic", help="Logical topic name")
    p.set_defaults(handler=commands_ext.cmd_topic_loss, op="topic loss", target_attr="topic")

    # --- service ---
    p_srv = sub.add_parser("service", help="Inspect and call services")
    s_srv = p_srv.add_subparsers(dest="subcommand", required=True)
    p = s_srv.add_parser("list", help="List discovered services")
    p.set_defaults(handler=commands_core.cmd_service_list, op="service list", target_attr=None)
    p = s_srv.add_parser("type", help="Show type of a service")
    p.add_argument("service", help="Logical service name")
    p.set_defaults(handler=commands_core.cmd_service_type, op="service type", target_attr="service")
    p = s_srv.add_parser("call", help="Call a typed service")
    p.add_argument("service", help="Logical service name")
    p.add_argument("type", help="Service interface (e.g. example_interfaces/srv/AddTwoInts)")
    p.add_argument("request", nargs="?", default="{}", help="YAML/JSON request payload")
    p.set_defaults(handler=commands_core.cmd_service_call, op="service call", target_attr="service")

    # --- action ---
    p_act = sub.add_parser("action", help="Inspect and send action goals")
    s_act = p_act.add_subparsers(dest="subcommand", required=True)
    p = s_act.add_parser("list", help="List discovered actions")
    p.set_defaults(handler=commands_core.cmd_action_list, op="action list", target_attr=None)
    p = s_act.add_parser("info", help="Show action servers and clients")
    p.add_argument("action", help="Logical action name")
    p.set_defaults(handler=commands_core.cmd_action_info, op="action info", target_attr="action")
    p = s_act.add_parser("send_goal", help="Send a typed action goal")
    p.add_argument("action", help="Logical action name")
    p.add_argument("type", help="Action interface (e.g. example_interfaces/action/Fibonacci)")
    p.add_argument("goal", nargs="?", default="{}", help="YAML/JSON goal payload")
    p.add_argument("--feedback", action="store_true", help="Stream feedback messages")
    p.set_defaults(
        handler=commands_core.cmd_action_send_goal, op="action send_goal", target_attr="action"
    )

    # --- param ---
    p_param = sub.add_parser("param", help="Inspect and update remote node parameters")
    s_param = p_param.add_subparsers(dest="subcommand", required=True)
    p = s_param.add_parser("list", help="List parameters on a remote node")
    p.add_argument("node", help="Target node FQN")
    p.set_defaults(handler=commands_core.cmd_param_list, op="param list", target_attr="node")
    p = s_param.add_parser("get", help="Get one parameter value")
    p.add_argument("node", help="Target node FQN")
    p.add_argument("name", help="Parameter name")
    p.set_defaults(handler=commands_core.cmd_param_get, op="param get", target_attr="node")
    p = s_param.add_parser("set", help="Set one parameter value")
    p.add_argument("node", help="Target node FQN")
    p.add_argument("name", help="Parameter name")
    p.add_argument("value", help="YAML/JSON parameter value")
    p.set_defaults(handler=commands_core.cmd_param_set, op="param set", target_attr="node")
    p = s_param.add_parser("describe", help="Describe one parameter")
    p.add_argument("node", help="Target node FQN")
    p.add_argument("name", help="Parameter name")
    p.set_defaults(
        handler=commands_core.cmd_param_describe, op="param describe", target_attr="node"
    )
    p = s_param.add_parser("dump", help="Dump node parameters to ROS 2 YAML")
    p.add_argument("node", help="Target node FQN")
    p.add_argument("--output-file", dest="output_file", default=None, help="Atomic no-replace YAML output file")
    p.set_defaults(handler=commands_core.cmd_param_dump, op="param dump", target_attr="node")
    p = s_param.add_parser("load", help="Atomically load ROS 2 YAML parameters onto a node")
    p.add_argument("node", help="Target node FQN")
    p.add_argument("file", help="Input ROS 2 YAML parameter file")
    p.set_defaults(handler=commands_core.cmd_param_load, op="param load", target_attr="node")

    # --- interface ---
    p_iface = sub.add_parser("interface", help="Inspect installed DCLPY interface providers")
    s_iface = p_iface.add_subparsers(dest="subcommand", required=True)
    p = s_iface.add_parser("list", help="List installed interfaces")
    p.set_defaults(handler=commands_core.cmd_interface_list, op="interface list", target_attr=None)
    p = s_iface.add_parser("show", help="Show provider metadata and schema digest")
    p.add_argument("interface", help="Interface name (e.g. std_msgs/msg/String)")
    p.set_defaults(
        handler=commands_core.cmd_interface_show, op="interface show", target_attr="interface"
    )

    # --- doctor ---
    p_doc = sub.add_parser("doctor", help="Inspect runtime build, deployment, and diagnostics")
    p_doc.set_defaults(handler=commands_core.cmd_doctor, op="doctor", target_attr=None)

    # --- record ---
    p_rec = sub.add_parser("record", help="Record topics to MCAP (raw CDR or typed_reencoded)")
    p_rec.add_argument("topics", nargs="+", help="Logical topic name(s) to record")
    p_rec.add_argument("--output", dest="output_path", required=True, help="Output MCAP file path")
    p_rec.add_argument("--duration", type=float, default=None, help="Recording duration in seconds")
    p_rec.add_argument("--count", type=int, default=None, help="Stop after N admitted records")
    p_rec.add_argument("--max-file-bytes", type=int, default=None, help="Rotate segment after bytes")
    p_rec.add_argument("--max-file-duration", type=float, default=None, help="Rotate segment after seconds")
    p_rec.add_argument("--raw-only", action="store_true", help="Require qualified RuntimeType raw CDR; do not downgrade")
    p_rec.add_argument("--type", dest="type_override", action="append", default=None, help="Explicit TOPIC=INTERFACE override")
    p_rec.add_argument("--archive", dest="archive_override", action="append", default=None, help="Explicit TOPIC=ARCHIVE_PATH override")
    p_rec.add_argument("--keyed-topic", action="append", default=None, help="Mark topic as keyed for G-MCAP companion capture")
    p_rec.add_argument("--key-profile-ref", default=None, help="Verified effective key profile reference")
    p_rec.add_argument("--queue-records", type=int, default=1024, help="Bounded queue record limit (default: 1024)")
    p_rec.add_argument("--queue-bytes", type=int, default=128 * 1024 * 1024, help="Bounded queue byte limit (default: 128 MiB)")
    p_rec.add_argument("--transient-local", action="store_true", help="Subscribe with TRANSIENT_LOCAL durability")
    p_rec.set_defaults(handler=mcap_commands.cmd_record, op="record", target_attr="output_path")

    # --- replay ---
    p_rep = sub.add_parser("replay", help="Replay verified MCAP recording(s)")
    p_rep.add_argument("files", nargs="+", help="Input MCAP file(s)")
    p_rep.add_argument("--rate", type=float, default=1.0, help="Playback speed multiplier (default: 1.0)")
    p_rep.add_argument("--start-offset", type=float, default=0.0, help="Skip leading seconds (default: 0.0)")
    p_rep.add_argument("--duration", type=float, default=None, help="Maximum playback duration in seconds")
    p_rep.add_argument("--topic", action="append", default=None, help="Filter topic(s) to replay")
    p_rep.add_argument("--allow-keyed-profile", action="append", default=None, help="Approved effective key profile ref(s)")
    p_rep.set_defaults(handler=mcap_commands.cmd_replay, op="replay", target_attr=None)

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    output_format = "text"
    debug = False
    op = "cli"
    target = "-"
    try:
        args = parser.parse_args(argv)
        output_format = args.output
        debug = bool(args.debug)
        if args.domain_id < 0:
            raise ToolFailure(
                exit_code=EXIT_USAGE,
                category="UsageError",
                operation="cli parse",
                target="--domain-id",
                diagnostic="domain-id must be non-negative",
            )
        if args.timeout <= 0.0:
            raise ToolFailure(
                exit_code=EXIT_USAGE,
                category="UsageError",
                operation="cli parse",
                target="--timeout",
                diagnostic="timeout must be positive",
            )
        cfg = SessionConfig(
            domain_id=int(args.domain_id),
            runtime_mode=(
                dclpy.RuntimeMode.ROS2 if args.mode == "ros2" else dclpy.RuntimeMode.DDS
            ),
            output_format=output_format,
            timeout_sec=float(args.timeout),
            discover_sec=float(args.discover_timeout),
            include_hidden=bool(args.include_hidden),
            debug=debug,
            enable_statistics=bool(args.enable_statistics),
        )
        op = getattr(args, "op", "cli")
        t_attr = getattr(args, "target_attr", None)
        target = str(getattr(args, t_attr, "-")) if t_attr else "-"
        handler: Callable[[SessionConfig, Any], int] = args.handler
        return int(handler(cfg, args))
    except SystemExit as exc:
        return int(exc.code) if isinstance(exc.code, int) else EXIT_OK
    except BaseException as exc:
        failure = classify_exception(exc, operation=op, target=target)
        emit_error(failure, output_format=output_format, debug=debug, exc=exc)
        return failure.exit_code
