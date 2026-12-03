"""Core ROS-like DCL CLI commands (S3-09): node, topic, service, action, param, interface, doctor."""
from __future__ import annotations

import os
import pathlib
import tempfile
import time
from typing import Any

import dclpy
from dclpy.exceptions import (
    DclpyTimeoutError,
    InvalidArgumentError,
    NotFoundError,
    UnsupportedError,
)

from .exit_codes import EXIT_OK, EXIT_RUNTIME, ToolFailure
from .formatting import emit_ndjson, emit_result
from .payload import message_to_dict, parse_structured_text, populate_message
from .runtime import (
    SessionConfig,
    ToolSession,
    is_hidden_action,
    is_hidden_node,
    is_hidden_service,
    is_hidden_topic,
    node_fqn,
    normalize_name,
    wire_to_logical_type,
)


def _atomic_write_no_replace(dest: pathlib.Path, content: str) -> None:
    if dest.exists():
        raise InvalidArgumentError(f"Output file already exists (no-replace): {dest}")
    parent = dest.parent
    parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=".dcl_dump_", suffix=".tmp", dir=str(parent))
    tmp_path = pathlib.Path(tmp_name)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as fh:
            fh.write(content)
            fh.flush()
            os.fsync(fh.fileno())
        try:
            os.link(str(tmp_path), str(dest))
        except FileExistsError as exc:
            raise InvalidArgumentError(f"Output file already exists (no-replace): {dest}") from exc
        os.unlink(str(tmp_path))
        dir_fd = os.open(str(parent), os.O_RDONLY)
        try:
            os.fsync(dir_fd)
        finally:
            os.close(dir_fd)
    except BaseException:
        try:
            if tmp_path.exists():
                tmp_path.unlink()
        except OSError:
            pass
        raise


def cmd_node_list(cfg: SessionConfig, args: Any) -> int:
    del args
    with ToolSession(cfg) as session:
        snap = session.discover_graph()
        names = sorted(
            {
                node_fqn(n.node_namespace, n.node_name)
                for n in snap.nodes
                if cfg.include_hidden or not is_hidden_node(n.node_name, n.node_namespace)
            }
        )
        emit_result(
            names,
            output_format=cfg.output_format,
            text_renderer=lambda items: "\n".join(items) + ("\n" if items else ""),
        )
    return EXIT_OK


def cmd_node_info(cfg: SessionConfig, args: Any) -> int:
    target = normalize_name(args.node)
    with ToolSession(cfg) as session:
        snap = session.discover_graph()
        matched = [n for n in snap.nodes if node_fqn(n.node_namespace, n.node_name) == target]
        if not matched:
            raise NotFoundError(f"Node '{target}' not found in discovery graph")
        publishers: list[dict[str, str]] = []
        subscribers: list[dict[str, str]] = []
        for t in snap.topics:
            for ep in t.endpoints:
                if not ep.node_name:
                    continue
                if node_fqn(ep.node_namespace, ep.node_name) == target:
                    entry = {
                        "topic": t.topic_name,
                        "type": wire_to_logical_type(ep.wire_type),
                        "wire_type": ep.wire_type,
                    }
                    if ep.kind == dclpy.EndpointKind.PUBLISHER:
                        publishers.append(entry)
                    else:
                        subscribers.append(entry)
        srv_servers: list[str] = []
        srv_clients: list[str] = []
        for s in snap.services:
            for ep in s.endpoints:
                if ep.node_name and node_fqn(ep.node_namespace, ep.node_name) == target:
                    if ep.kind == dclpy.ServiceEndpointKind.SERVER:
                        srv_servers.append(s.service_name)
                    else:
                        srv_clients.append(s.service_name)
        act_servers: list[str] = []
        act_clients: list[str] = []
        for a in snap.actions:
            for ep in a.endpoints:
                if ep.node_name and node_fqn(ep.node_namespace, ep.node_name) == target:
                    if ep.kind == dclpy.ActionEndpointKind.SERVER:
                        act_servers.append(a.action_name)
                    else:
                        act_clients.append(a.action_name)
        data = {
            "node": target,
            "graph_degraded": bool(snap.degraded),
            "publishers": sorted(publishers, key=lambda e: (e["topic"], e["wire_type"])),
            "subscribers": sorted(subscribers, key=lambda e: (e["topic"], e["wire_type"])),
            "service_servers": sorted(set(srv_servers)),
            "service_clients": sorted(set(srv_clients)),
            "action_servers": sorted(set(act_servers)),
            "action_clients": sorted(set(act_clients)),
        }
        emit_result(data, output_format=cfg.output_format)
    return EXIT_OK


def cmd_topic_list(cfg: SessionConfig, args: Any) -> int:
    with ToolSession(cfg) as session:
        snap = session.discover_graph()
        items: list[dict[str, Any]] = []
        for t in sorted(snap.topics, key=lambda x: x.topic_name):
            if not cfg.include_hidden and is_hidden_topic(t.topic_name):
                continue
            types = sorted({wire_to_logical_type(ep.wire_type) for ep in t.endpoints})
            items.append({"topic": t.topic_name, "types": types})
        if cfg.output_format == "json":
            emit_result(items, output_format="json")
        else:
            lines = []
            for item in items:
                if getattr(args, "show_types", False):
                    lines.append(f"{item['topic']} [{', '.join(item['types'])}]")
                else:
                    lines.append(item["topic"])
            emit_result(
                items,
                output_format="text",
                text_renderer=lambda _: "\n".join(lines) + ("\n" if lines else ""),
            )
    return EXIT_OK


def cmd_topic_info(cfg: SessionConfig, args: Any) -> int:
    topic = normalize_name(args.topic)
    with ToolSession(cfg) as session:
        snap = session.discover_graph()
        t_info = next((t for t in snap.topics if t.topic_name == topic), None)
        if t_info is None:
            raise NotFoundError(f"Topic '{topic}' not found in discovery graph")
        pubs = []
        subs = []
        for ep in t_info.endpoints:
            rec = {
                "node": node_fqn(ep.node_namespace, ep.node_name) if ep.node_name else None,
                "wire_type": ep.wire_type,
                "type": wire_to_logical_type(ep.wire_type),
                "type_identity_level": ep.type_identity.level.name
                if getattr(ep, "type_identity", None) is not None and ep.type_identity.valid
                else "NAME_ONLY",
                "partitions": list(ep.partitions),
            }
            if ep.kind == dclpy.EndpointKind.PUBLISHER:
                pubs.append(rec)
            else:
                subs.append(rec)
        data = {
            "topic": topic,
            "types": sorted({wire_to_logical_type(ep.wire_type) for ep in t_info.endpoints}),
            "publisher_count": len(pubs),
            "subscriber_count": len(subs),
            "publishers": sorted(pubs, key=lambda r: (r["node"] or "", r["wire_type"])),
            "subscribers": sorted(subs, key=lambda r: (r["node"] or "", r["wire_type"])),
        }
        emit_result(data, output_format=cfg.output_format)
    return EXIT_OK


def cmd_service_list(cfg: SessionConfig, args: Any) -> int:
    del args
    with ToolSession(cfg) as session:
        snap = session.discover_graph()
        names = sorted(
            {
                s.service_name
                for s in snap.services
                if cfg.include_hidden or not is_hidden_service(s.service_name)
            }
        )
        emit_result(
            names,
            output_format=cfg.output_format,
            text_renderer=lambda items: "\n".join(items) + ("\n" if items else ""),
        )
    return EXIT_OK


def cmd_service_type(cfg: SessionConfig, args: Any) -> int:
    service = normalize_name(args.service)
    with ToolSession(cfg) as session:
        snap = session.discover_graph()
        s_info = next((s for s in snap.services if s.service_name == service), None)
        if s_info is None:
            raise NotFoundError(f"Service '{service}' not found in discovery graph")
        types = sorted(
            {
                wire_to_logical_type(ep.request_wire_type).removesuffix("_Request")
                for ep in s_info.endpoints
                if ep.request_wire_type
            }
        )
        emit_result(
            {"service": service, "types": types},
            output_format=cfg.output_format,
            text_renderer=lambda d: "\n".join(d["types"]) + ("\n" if d["types"] else ""),
        )
    return EXIT_OK


def cmd_service_call(cfg: SessionConfig, args: Any) -> int:
    service = normalize_name(args.service)
    srv_type = dclpy.resolve_interface(args.type)
    parsed = parse_structured_text(args.request)
    req_msg = populate_message(srv_type.Request, parsed)

    deadline = time.monotonic() + cfg.timeout_sec
    with ToolSession(cfg) as session:
        client = session.node.create_client(srv_type, service)
        try:
            rem = max(0.0, deadline - time.monotonic())
            if not client.wait_for_service(timeout_sec=rem):
                raise DclpyTimeoutError(f"Service '{service}' is not available")
            fut = client.call_async(req_msg)
            session.spin_until(
                fut.done,
                deadline=deadline,
                timeout_message=f"Timed out waiting for service '{service}' response",
            )
            resp = fut.result()
            data = {
                "service": service,
                "type": args.type,
                "response": message_to_dict(resp),
            }
            emit_result(data, output_format=cfg.output_format)
        finally:
            client.close()
    return EXIT_OK


def cmd_action_list(cfg: SessionConfig, args: Any) -> int:
    del args
    with ToolSession(cfg) as session:
        snap = session.discover_graph()
        names = sorted(
            {
                a.action_name
                for a in snap.actions
                if cfg.include_hidden or not is_hidden_action(a.action_name)
            }
        )
        emit_result(
            names,
            output_format=cfg.output_format,
            text_renderer=lambda items: "\n".join(items) + ("\n" if items else ""),
        )
    return EXIT_OK


def cmd_action_info(cfg: SessionConfig, args: Any) -> int:
    action = normalize_name(args.action)
    with ToolSession(cfg) as session:
        snap = session.discover_graph()
        a_info = next((a for a in snap.actions if a.action_name == action), None)
        if a_info is None:
            raise NotFoundError(f"Action '{action}' not found in discovery graph")
        servers = sorted(
            {
                node_fqn(ep.node_namespace, ep.node_name) if ep.node_name else "<unknown>"
                for ep in a_info.endpoints
                if ep.kind == dclpy.ActionEndpointKind.SERVER
            }
        )
        clients = sorted(
            {
                node_fqn(ep.node_namespace, ep.node_name) if ep.node_name else "<unknown>"
                for ep in a_info.endpoints
                if ep.kind == dclpy.ActionEndpointKind.CLIENT
            }
        )
        data = {
            "action": action,
            "action_servers": servers,
            "action_clients": clients,
        }
        emit_result(data, output_format=cfg.output_format)
    return EXIT_OK


def cmd_action_send_goal(cfg: SessionConfig, args: Any) -> int:
    action = normalize_name(args.action)
    act_type = dclpy.resolve_interface(args.type)
    parsed = parse_structured_text(args.goal)
    goal_msg = populate_message(act_type.Goal, parsed)
    show_feedback = bool(getattr(args, "feedback", False))

    deadline = time.monotonic() + cfg.timeout_sec
    with ToolSession(cfg) as session:
        client = dclpy.ActionClient(session.node, act_type, action)
        feedbacks: list[Any] = []

        def on_feedback(fb_msg: Any) -> None:
            fb_dict = message_to_dict(fb_msg)
            feedbacks.append(fb_dict)
            if show_feedback:
                if cfg.output_format == "json":
                    emit_ndjson({"event": "feedback", "action": action, "feedback": fb_dict})
                else:
                    emit_result({"feedback": fb_dict}, output_format="text")

        try:
            rem = max(0.0, deadline - time.monotonic())
            if not client.wait_for_server(timeout_sec=rem):
                raise DclpyTimeoutError(f"Action server '{action}' is not available")
            goal_fut = client.send_goal_async(
                goal_msg, feedback_callback=on_feedback if show_feedback else None
            )
            session.spin_until(
                goal_fut.done,
                deadline=deadline,
                timeout_message=f"Timed out waiting for action '{action}' goal response",
            )
            handle = goal_fut.result()
            if not handle.accepted:
                data = {
                    "event": "result",
                    "action": action,
                    "accepted": False,
                    "status": "REJECTED",
                    "result": None,
                }
                if show_feedback and cfg.output_format == "json":
                    emit_ndjson(data)
                else:
                    emit_result(data, output_format=cfg.output_format)
                return EXIT_OK

            res_fut = handle.get_result_async()
            session.spin_until(
                res_fut.done,
                deadline=deadline,
                timeout_message=f"Timed out waiting for action '{action}' result",
            )
            wrapped = res_fut.result()
            result_payload = (
                message_to_dict(wrapped.result)
                if hasattr(wrapped, "result")
                else message_to_dict(wrapped)
            )
            status_val = getattr(wrapped, "status", None)
            data = {
                "event": "result",
                "action": action,
                "accepted": True,
                "status": int(status_val) if status_val is not None else None,
                "result": result_payload,
            }
            if show_feedback and cfg.output_format == "json":
                emit_ndjson(data)
            else:
                emit_result(data, output_format=cfg.output_format)
        finally:
            client.close()
    return EXIT_OK


def _ros_param_value_to_python(pv: Any) -> tuple[str, Any]:
    t = int(pv.type)
    mapping = {
        int(dclpy.ParameterType.NOT_SET): ("not_set", None),
        int(dclpy.ParameterType.BOOL): ("bool", bool(pv.bool_value)),
        int(dclpy.ParameterType.INTEGER): ("integer", int(pv.integer_value)),
        int(dclpy.ParameterType.DOUBLE): ("double", float(pv.double_value)),
        int(dclpy.ParameterType.STRING): ("string", str(pv.string_value)),
        int(dclpy.ParameterType.BYTE_ARRAY): ("byte_array", list(pv.byte_array_value)),
        int(dclpy.ParameterType.BOOL_ARRAY): ("bool_array", [bool(x) for x in pv.bool_array_value]),
        int(dclpy.ParameterType.INTEGER_ARRAY): ("integer_array", [int(x) for x in pv.integer_array_value]),
        int(dclpy.ParameterType.DOUBLE_ARRAY): ("double_array", [float(x) for x in pv.double_array_value]),
        int(dclpy.ParameterType.STRING_ARRAY): ("string_array", [str(x) for x in pv.string_array_value]),
    }
    return mapping.get(t, ("unknown", None))


def _ros_param_value_to_param(name: str, pv: Any) -> dclpy.Parameter:
    t = int(pv.type)
    if t == int(dclpy.ParameterType.NOT_SET):
        return dclpy.Parameter(name, None, type_=dclpy.ParameterType.NOT_SET)
    if t == int(dclpy.ParameterType.BOOL):
        return dclpy.Parameter(name, bool(pv.bool_value), type_=dclpy.ParameterType.BOOL)
    if t == int(dclpy.ParameterType.INTEGER):
        return dclpy.Parameter(name, int(pv.integer_value), type_=dclpy.ParameterType.INTEGER)
    if t == int(dclpy.ParameterType.DOUBLE):
        return dclpy.Parameter(name, float(pv.double_value), type_=dclpy.ParameterType.DOUBLE)
    if t == int(dclpy.ParameterType.STRING):
        return dclpy.Parameter(name, str(pv.string_value), type_=dclpy.ParameterType.STRING)
    if t == int(dclpy.ParameterType.BYTE_ARRAY):
        return dclpy.Parameter(name, bytes(pv.byte_array_value), type_=dclpy.ParameterType.BYTE_ARRAY)
    if t == int(dclpy.ParameterType.BOOL_ARRAY):
        return dclpy.Parameter(name, [bool(x) for x in pv.bool_array_value], type_=dclpy.ParameterType.BOOL_ARRAY)
    if t == int(dclpy.ParameterType.INTEGER_ARRAY):
        return dclpy.Parameter(name, [int(x) for x in pv.integer_array_value], type_=dclpy.ParameterType.INTEGER_ARRAY)
    if t == int(dclpy.ParameterType.DOUBLE_ARRAY):
        return dclpy.Parameter(name, [float(x) for x in pv.double_array_value], type_=dclpy.ParameterType.DOUBLE_ARRAY)
    if t == int(dclpy.ParameterType.STRING_ARRAY):
        return dclpy.Parameter(name, [str(x) for x in pv.string_array_value], type_=dclpy.ParameterType.STRING_ARRAY)
    raise UnsupportedError(f"Unsupported remote parameter type id {t}")


def cmd_param_list(cfg: SessionConfig, args: Any) -> int:
    target = normalize_name(args.node)
    deadline = time.monotonic() + cfg.timeout_sec
    with ToolSession(cfg) as session:
        client = dclpy.AsyncParametersClient(session.node, target)
        try:
            rem = max(0.0, deadline - time.monotonic())
            if not client.wait_for_services(timeout_sec=rem):
                raise DclpyTimeoutError(f"Parameter services on '{target}' are unavailable")
            fut = client.list_parameters()
            session.spin_until(
                fut.done,
                deadline=deadline,
                timeout_message=f"Timed out listing parameters on '{target}'",
            )
            resp = fut.result()
            names = sorted(str(n) for n in resp.result.names)
            emit_result(
                names,
                output_format=cfg.output_format,
                text_renderer=lambda items: "\n".join(items) + ("\n" if items else ""),
            )
        finally:
            client.close()
    return EXIT_OK


def cmd_param_get(cfg: SessionConfig, args: Any) -> int:
    target = normalize_name(args.node)
    deadline = time.monotonic() + cfg.timeout_sec
    with ToolSession(cfg) as session:
        client = dclpy.AsyncParametersClient(session.node, target)
        try:
            rem = max(0.0, deadline - time.monotonic())
            if not client.wait_for_services(timeout_sec=rem):
                raise DclpyTimeoutError(f"Parameter services on '{target}' are unavailable")
            fut = client.get_parameters([args.name])
            session.spin_until(
                fut.done,
                deadline=deadline,
                timeout_message=f"Timed out getting parameter '{args.name}' on '{target}'",
            )
            resp = fut.result()
            if not resp.values or int(resp.values[0].type) == int(dclpy.ParameterType.NOT_SET):
                raise NotFoundError(f"Parameter '{args.name}' not set on '{target}'")
            type_name, val = _ros_param_value_to_python(resp.values[0])
            data = {"node": target, "name": args.name, "type": type_name, "value": val}
            emit_result(data, output_format=cfg.output_format)
        finally:
            client.close()
    return EXIT_OK


def cmd_param_set(cfg: SessionConfig, args: Any) -> int:
    target = normalize_name(args.node)
    parsed = parse_structured_text(args.value)
    param = dclpy.Parameter(args.name, parsed)
    deadline = time.monotonic() + cfg.timeout_sec
    with ToolSession(cfg) as session:
        client = dclpy.AsyncParametersClient(session.node, target)
        try:
            rem = max(0.0, deadline - time.monotonic())
            if not client.wait_for_services(timeout_sec=rem):
                raise DclpyTimeoutError(f"Parameter services on '{target}' are unavailable")
            fut = client.set_parameters([param])
            session.spin_until(
                fut.done,
                deadline=deadline,
                timeout_message=f"Timed out setting parameter '{args.name}' on '{target}'",
            )
            resp = fut.result()
            res = resp.results[0]
            data = {
                "node": target,
                "name": args.name,
                "successful": bool(res.successful),
                "reason": str(res.reason),
            }
            emit_result(data, output_format=cfg.output_format)
            if not res.successful:
                raise ToolFailure(
                    exit_code=EXIT_RUNTIME,
                    category="ParameterRejected",
                    operation="param set",
                    target=f"{target}:{args.name}",
                    diagnostic=str(res.reason) or "Remote parameter set rejected",
                )
        finally:
            client.close()
    return EXIT_OK


def cmd_param_describe(cfg: SessionConfig, args: Any) -> int:
    target = normalize_name(args.node)
    deadline = time.monotonic() + cfg.timeout_sec
    with ToolSession(cfg) as session:
        client = dclpy.AsyncParametersClient(session.node, target)
        try:
            rem = max(0.0, deadline - time.monotonic())
            if not client.wait_for_services(timeout_sec=rem):
                raise DclpyTimeoutError(f"Parameter services on '{target}' are unavailable")
            fut = client.describe_parameters([args.name])
            session.spin_until(
                fut.done,
                deadline=deadline,
                timeout_message=f"Timed out describing parameter '{args.name}' on '{target}'",
            )
            resp = fut.result()
            if not resp.descriptors or int(resp.descriptors[0].type) == int(
                dclpy.ParameterType.NOT_SET
            ):
                raise NotFoundError(f"Parameter '{args.name}' not found on '{target}'")
            d = resp.descriptors[0]
            data = {
                "node": target,
                "name": str(d.name),
                "type": int(d.type),
                "description": str(d.description),
                "additional_constraints": str(d.additional_constraints),
                "read_only": bool(d.read_only),
                "dynamic_typing": bool(d.dynamic_typing),
            }
            emit_result(data, output_format=cfg.output_format)
        finally:
            client.close()
    return EXIT_OK


def cmd_param_dump(cfg: SessionConfig, args: Any) -> int:
    target = normalize_name(args.node)
    deadline = time.monotonic() + cfg.timeout_sec
    with ToolSession(cfg) as session:
        client = dclpy.AsyncParametersClient(session.node, target)
        try:
            rem = max(0.0, deadline - time.monotonic())
            if not client.wait_for_services(timeout_sec=rem):
                raise DclpyTimeoutError(f"Parameter services on '{target}' are unavailable")
            list_fut = client.list_parameters()
            session.spin_until(
                list_fut.done,
                deadline=deadline,
                timeout_message=f"Timed out listing parameters on '{target}'",
            )
            names = sorted(str(n) for n in list_fut.result().result.names)
            params: list[dclpy.Parameter] = []
            if names:
                get_fut = client.get_parameters(names)
                session.spin_until(
                    get_fut.done,
                    deadline=deadline,
                    timeout_message=f"Timed out getting parameters on '{target}'",
                )
                for name, pv in zip(names, get_fut.result().values):
                    params.append(_ros_param_value_to_param(name, pv))
            yaml_text = dclpy.format_parameter_file(target, params)
            out_path = getattr(args, "output_file", None)
            if out_path:
                dest = pathlib.Path(out_path)
                _atomic_write_no_replace(dest, yaml_text)
                emit_result(
                    {"node": target, "path": str(dest), "parameter_count": len(params)},
                    output_format=cfg.output_format,
                )
            else:
                if cfg.output_format == "json":
                    emit_result(
                        {
                            "node": target,
                            "parameters": {p.name: p.value for p in params},
                            "yaml": yaml_text,
                        },
                        output_format="json",
                    )
                else:
                    emit_result(yaml_text, output_format="text", text_renderer=lambda s: s)
        finally:
            client.close()
    return EXIT_OK


def cmd_param_load(cfg: SessionConfig, args: Any) -> int:
    target = normalize_name(args.node)
    params = dclpy.load_parameter_file(args.file, target)
    deadline = time.monotonic() + cfg.timeout_sec
    with ToolSession(cfg) as session:
        client = dclpy.AsyncParametersClient(session.node, target)
        try:
            rem = max(0.0, deadline - time.monotonic())
            if not client.wait_for_services(timeout_sec=rem):
                raise DclpyTimeoutError(f"Parameter services on '{target}' are unavailable")
            fut = client.set_parameters_atomically(params)
            session.spin_until(
                fut.done,
                deadline=deadline,
                timeout_message=f"Timed out loading parameters to '{target}'",
            )
            res = fut.result().result
            data = {
                "node": target,
                "file": args.file,
                "parameter_count": len(params),
                "successful": bool(res.successful),
                "reason": str(res.reason),
            }
            emit_result(data, output_format=cfg.output_format)
            if not res.successful:
                raise ToolFailure(
                    exit_code=EXIT_RUNTIME,
                    category="ParameterLoadRejected",
                    operation="param load",
                    target=target,
                    diagnostic=str(res.reason) or "Atomic parameter load rejected",
                )
        finally:
            client.close()
    return EXIT_OK


def cmd_interface_list(cfg: SessionConfig, args: Any) -> int:
    del args
    infos = sorted(dclpy.list_interfaces(), key=lambda i: i.canonical_name)
    if cfg.output_format == "json":
        emit_result(
            [
                {
                    "name": info.canonical_name,
                    "kind": info.kind.value if hasattr(info.kind, "value") else str(info.kind),
                    "package": info.canonical_name.split("/")[0],
                    "provider_id": info.provider_id,
                    "wire_type_name": info.wire_type_name,
                    "schema_digest": info.schema_digest,
                    "availability": info.availability,
                }
                for info in infos
            ],
            output_format="json",
        )
    else:
        emit_result(
            [info.canonical_name for info in infos],
            output_format="text",
            text_renderer=lambda items: "\n".join(items) + ("\n" if items else ""),
        )
    return EXIT_OK


def cmd_interface_show(cfg: SessionConfig, args: Any) -> int:
    info = dclpy.describe_interface(args.interface)
    data = {
        "name": info.canonical_name,
        "kind": info.kind.value if hasattr(info.kind, "value") else str(info.kind),
        "package": info.canonical_name.split("/")[0],
        "provider_id": info.provider_id,
        "wire_type_name": info.wire_type_name,
        "schema_digest": info.schema_digest,
        "availability": info.availability,
    }
    emit_result(data, output_format=cfg.output_format)
    return EXIT_OK


def cmd_doctor(cfg: SessionConfig, args: Any) -> int:
    del args
    build = dict(dclpy.build_info())
    interfaces = dclpy.list_interfaces()
    with ToolSession(cfg) as session:
        dep = session.context.effective_deployment()
        diag = session.context.extension_diagnostics()
        usage = session.context.resource_usage()
        sh = session.context.shutdown_info()
        snap = session.discover_graph(wait_sec=min(0.2, cfg.discover_sec))
        data = {
            "build_info": build,
            "runtime_mode": cfg.runtime_mode.name,
            "domain_id": cfg.domain_id,
            "effective_deployment": {
                "transport": dep.transport.name,
                "discovery": dep.discovery.name,
                "profile_digest": dep.profile_digest,
                "max_samples": int(dep.native_limits.max_samples),
                "max_endpoints": int(dep.native_limits.max_endpoints),
                "max_serialized_bytes": int(dep.native_limits.max_serialized_bytes),
            },
            "resource_usage": {
                k: {
                    "current": int(v.current),
                    "high_watermark": int(v.high_watermark),
                    "rejects": int(v.rejects),
                    "drops": int(v.drops),
                }
                for k, v in usage.items()
            },
            "extension_diagnostics": {
                "type_registry_entries": int(diag.type_registry_entries),
                "type_resolution_success": int(diag.type_resolution_success),
                "type_resolution_timeout": int(diag.type_resolution_timeout),
                "type_resolution_failure": int(diag.type_resolution_failure),
                "generic_payload_bytes_current": int(diag.generic_payload_bytes_current),
                "metric_series_count": int(diag.metric_series_count),
                "statistics_samples_received": int(diag.statistics_samples_received),
                "statistics_samples_dropped": int(diag.statistics_samples_dropped),
            },
            "shutdown_state": sh.state.name,
            "graph": {
                "revision": int(snap.revision),
                "degraded": bool(snap.degraded),
                "discovered_nodes": len(snap.nodes),
                "discovered_topics": len(snap.topics),
                "note": "ROS 2 cross-layout endpoints may have empty node association; never fabricated from Participant name.",
            },
            "installed_interface_count": len(interfaces),
            "installed_packages": sorted({i.canonical_name.split("/")[0] for i in interfaces}),
        }
        emit_result(data, output_format=cfg.output_format)
    return EXIT_OK
