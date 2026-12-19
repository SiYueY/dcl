#!/usr/bin/env python3
"""Generate official DCLCPP ROSIDL C++ type-support providers.

Emits:
  - Clean public headers `<pkg>_dcl/{msg,srv,action}/<snake>.hpp` with ZERO
    Fast DDS / Fast CDR / rosidl_typesupport_fastrtps_cpp includes.
  - Compiled shared libraries `libdclcpp_<pkg>_dcl.so` implementing
    `MessageTypeSupport<M>`, `ServiceTypeSupport<S>`, and `ActionTypeSupport<A>`
    backed by `rosidl_typesupport_fastrtps_cpp` + `dmw::fastdds::create_message_type`
    with canonical `DCLSCHEMA1` SHA-256 digests and automatic static registration.
  - `CMakeLists.txt` exporting `dclcpp::<pkg>_dcl` targets.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
from dataclasses import dataclass, field
from pathlib import Path

from rosidl_parser.definition import (
    AbstractGenericString,
    AbstractNestedType,
    Action,
    Array,
    BasicType,
    IdlLocator,
    Include,
    Message,
    NamespacedType,
    Service,
)
from rosidl_parser.parser import parse_idl_file


def snake(name: str) -> str:
    name = re.sub(r"([A-Z]+)([A-Z][a-z])", r"\1_\2", name)
    return re.sub(r"([a-z0-9])([A-Z])", r"\1_\2", name).lower()


def cpp_key(namespaced: NamespacedType) -> str:
    return "::".join(namespaced.namespaced_name())


def sym_name(namespaced: NamespacedType) -> str:
    return "_".join(namespaced.namespaced_name())


def canonical_name(namespaced: NamespacedType) -> str:
    package, group = namespaced.namespaces
    return f"{package}/{group}/{namespaced.name}"


def compute_dclschema1_digest(sources: dict[str, bytes]) -> str:
    hasher = hashlib.sha256()
    hasher.update(b"DCLSCHEMA1")
    for rel_path in sorted(sources.keys()):
        if (not rel_path or "\\" in rel_path or rel_path.startswith("/")
                or any(part in {"", ".", ".."} for part in rel_path.split("/"))
                or "\0" in rel_path):
            raise ValueError(f"Invalid canonical schema path: {rel_path}")
        raw = sources[rel_path].replace(b"\r\n", b"\n").replace(b"\r", b"\n")
        path_bytes = rel_path.encode("utf-8")
        hasher.update(struct.pack("<I", len(path_bytes)))
        hasher.update(path_bytes)
        hasher.update(struct.pack("<Q", len(raw)))
        hasher.update(raw)
    return hasher.hexdigest()


@dataclass
class Package:
    name: str
    directory: Path
    messages: dict[str, Message] = field(default_factory=dict)
    services: dict[str, Service] = field(default_factory=dict)
    actions: list[Action] = field(default_factory=list)
    includes: set[str] = field(default_factory=set)
    dependencies: set[str] = field(default_factory=set)
    source_includes: dict[str, tuple[str, ...]] = field(default_factory=dict)
    idl_files: dict[str, Path] = field(default_factory=dict)
    top_level_messages: list[Message] = field(default_factory=list)
    top_level_services: list[Service] = field(default_factory=list)

    def add_message(self, value: Message) -> None:
        self.messages[cpp_key(value.structure.namespaced_type)] = value
        for member in value.structure.members:
            element = member.type
            while isinstance(element, AbstractNestedType):
                element = element.value_type
            if isinstance(element, NamespacedType) and element.namespaces[0] != self.name:
                self.dependencies.add(element.namespaces[0])

    def add_service(self, value: Service) -> None:
        self.services[cpp_key(value.namespaced_type)] = value
        self.add_message(value.request_message)
        self.add_message(value.response_message)


def read_package(directory: Path) -> Package:
    package = Package(directory.name, directory)
    files = sorted(directory.glob("*/*.idl"))
    if not files:
        raise ValueError(f"No installed ROSIDL files in {directory}")
    for path in files:
        relative = path.relative_to(directory)
        stem = snake(path.stem)
        group = relative.parts[0]
        if group not in {"msg", "srv", "action"}:
            continue
        package.includes.update({
            f"{package.name}/{group}/{stem}.hpp",
            f"{package.name}/{group}/detail/{stem}__rosidl_typesupport_fastrtps_cpp.hpp",
        })
        content = parse_idl_file(IdlLocator(directory, relative)).content
        locators = tuple(element.locator for element in content.elements if isinstance(element, Include))
        package.source_includes[relative.as_posix()] = locators
        for locator in locators:
            parts = locator.split("/")
            if (len(parts) != 3 or any(part in {"", ".", ".."} for part in parts)
                    or "\\" in locator or not locator.endswith(".idl")):
                raise ValueError(f"Invalid ROSIDL source include: {locator}")
            if parts[0] != package.name:
                package.dependencies.add(parts[0])
        for element in content.elements:
            if isinstance(element, Message):
                package.add_message(element)
                cname = canonical_name(element.structure.namespaced_type)
                package.idl_files[cname] = path
                package.top_level_messages.append(element)
            elif isinstance(element, Service):
                package.add_service(element)
                cname = canonical_name(element.namespaced_type)
                package.idl_files[cname] = path
                package.top_level_services.append(element)
                for sub in (element.request_message, element.response_message):
                    package.idl_files[canonical_name(sub.structure.namespaced_type)] = path
            elif isinstance(element, Action):
                package.actions.append(element)
                cname = canonical_name(element.namespaced_type)
                package.idl_files[cname] = path
                for message in (element.goal, element.result, element.feedback, element.feedback_message):
                    package.add_message(message)
                    package.idl_files[canonical_name(message.structure.namespaced_type)] = path
                for svc in (element.send_goal_service, element.get_result_service):
                    package.add_service(svc)
                    package.idl_files[canonical_name(svc.namespaced_type)] = path
                    for sub in (svc.request_message, svc.response_message):
                        package.idl_files[canonical_name(sub.structure.namespaced_type)] = path
                package.dependencies.add("action_msgs")
            elif not isinstance(element, Include):
                raise ValueError(f"Unsupported top-level ROSIDL element {type(element).__name__} in {path}")
    return package


def collect_source_closure(package: Package, path: Path, loaded: dict[str, Package],
                           sources: dict[str, bytes]) -> None:
    relative = path.relative_to(package.directory).as_posix()
    canonical = package.name + "/" + relative
    if canonical in sources:
        return
    if not path.is_file():
        raise ValueError(f"Missing ROSIDL source: {canonical}")
    sources[canonical] = path.read_bytes()
    for locator in package.source_includes.get(relative, ()):
        dependency, relative_path = locator.split("/", 1)
        target = loaded.get(dependency)
        if target is None:
            raise ValueError(f"Missing source dependency package: {dependency}")
        collect_source_closure(target, target.directory / relative_path, loaded, sources)


def collect_closure_for_message(
    msg: Message, loaded: dict[str, Package], sources: dict[str, bytes], visited: set[str]
) -> None:
    nt = msg.structure.namespaced_type
    cname = canonical_name(nt)
    if cname in visited:
        return
    visited.add(cname)
    pkg = loaded.get(nt.namespaces[0])
    if pkg is None or cname not in pkg.idl_files:
        raise ValueError(f"Missing ROSIDL source for {cname}")
    if pkg and cname in pkg.idl_files:
        idl_path = pkg.idl_files[cname]
        collect_source_closure(pkg, idl_path, loaded, sources)
    for member in msg.structure.members:
        element = member.type
        while isinstance(element, AbstractNestedType):
            element = element.value_type
        if isinstance(element, NamespacedType):
            dep_pkg = loaded.get(element.namespaces[0])
            if dep_pkg is None:
                raise ValueError(f"Missing dependency package: {element.namespaces[0]}")
            if dep_pkg:
                dep_msg = dep_pkg.messages.get(cpp_key(element))
                if dep_msg is None:
                    raise ValueError(f"Missing ROSIDL dependency: {element}")
                collect_closure_for_message(dep_msg, loaded, sources, visited)


def schema_bundle_for_message(msg: Message, loaded: dict[str, Package]) -> tuple[str, str, str]:
    sources: dict[str, bytes] = {}
    collect_closure_for_message(msg, loaded, sources, set())
    name = canonical_name(msg.structure.namespaced_type)
    if name + ".idl" not in sources:
        raise ValueError(f"Missing root ROSIDL source: {name}")
    parts = []
    for path in sorted(sources, key=lambda value: value.encode("utf-8")):
        if not path.endswith(".idl"):
            raise ValueError(f"ROS2 IDL bundle requires .idl sources: {path}")
        text = sources[path].replace(b"\r\n", b"\n").replace(b"\r", b"\n").decode("utf-8")
        parts.append("=" * 80 + "\nIDL: " + path[:-4] + "\n" + text + "\n")
    return name, "ros2idl", "".join(parts)


def digest_for_message(msg: Message, loaded: dict[str, Package]) -> str:
    sources: dict[str, bytes] = {}
    collect_closure_for_message(msg, loaded, sources, set())
    return compute_dclschema1_digest(sources)


def digest_for_service(svc: Service, loaded: dict[str, Package]) -> str:
    sources: dict[str, bytes] = {}
    visited: set[str] = set()
    collect_closure_for_message(svc.request_message, loaded, sources, visited)
    collect_closure_for_message(svc.response_message, loaded, sources, visited)
    return compute_dclschema1_digest(sources)


def digest_for_action(act: Action, loaded: dict[str, Package]) -> str:
    sources: dict[str, bytes] = {}
    visited: set[str] = set()
    for m in (
        act.goal,
        act.result,
        act.feedback,
        act.feedback_message,
        act.send_goal_service.request_message,
        act.send_goal_service.response_message,
        act.get_result_service.request_message,
        act.get_result_service.response_message,
    ):
        collect_closure_for_message(m, loaded, sources, visited)
    return compute_dclschema1_digest(sources)


def owned_storage_code(package: Package, loaded: dict[str, Package]) -> str:
    """Emit compiled field traversal; no runtime type metadata is required."""
    messages = {}

    def visit(message):
        name = "::".join(message.structure.namespaced_type.namespaced_name())
        if name in messages:
            return
        messages[name] = message
        for member in message.structure.members:
            element = member.type
            while isinstance(element, AbstractNestedType):
                element = element.value_type
            if isinstance(element, NamespacedType):
                dependency = loaded[element.namespaces[0]]
                visit(dependency.messages["::".join(element.namespaced_name())])

    for message in package.messages.values():
        visit(message)
    def symbol(name):
        return "dcl_owned_dynamic_" + name.replace("::", "_")
    lines = ["namespace {", "void dcl_owned_add(std::size_t& total, std::size_t count, std::size_t unit) {",
             "if (unit && count > (std::numeric_limits<std::size_t>::max() - total) / unit)",
             'throw std::length_error("Provider owned storage size overflow");',
             "total += count * unit;", "}"]
    lines += [f"std::size_t {symbol(name)}(const {name}& sample);" for name in sorted(messages)]
    for name, message in sorted(messages.items()):
        lines += [f"std::size_t {symbol(name)}(const {name}& sample) {{", "(void)sample;", "std::size_t bytes = 0;"]
        loop = 0
        def field(element, value):
            nonlocal loop
            if isinstance(element, AbstractGenericString):
                unit = f"sizeof(typename std::decay_t<decltype({value})>::value_type)"
                return [f"dcl_owned_add(bytes, {value}.size(), {unit});", f"dcl_owned_add(bytes, 1, {unit});"]
            if isinstance(element, NamespacedType):
                nested = "::".join(element.namespaced_name())
                return [f"dcl_owned_add(bytes, {symbol(nested)}({value}), 1);"]
            if isinstance(element, AbstractNestedType):
                result = []
                if not isinstance(element, Array):
                    if isinstance(element.value_type, BasicType) and element.value_type.typename == "boolean":
                        # vector<bool> stores rounded words. A nonempty clone
                        # needs at least one word even for a single bool.
                        result += [f"if (!{value}.empty()) dcl_owned_add(bytes, "
                                   f"std::max<std::size_t>({value}.size(), sizeof(std::size_t)), 1);"]
                    else:
                        result += [f"dcl_owned_add(bytes, {value}.size(), sizeof(typename std::decay_t<decltype({value})>::value_type));"]
                item = f"item_{loop}"
                loop += 1
                nested = field(element.value_type, item)
                if nested:
                    result += [f"for (const auto& {item} : {value}) {{", *nested, "}"]
                return result
            return []
        for member in message.structure.members:
            lines += field(member.type, "sample." + member.name)
        lines += ["return bytes;", "}"]
    return "\n".join(lines + ["} // namespace", ""])


def emit_package(package: Package, loaded: dict[str, Package], destination: Path) -> None:
    inc_root = destination / "include" / f"{package.name}_dcl"
    src_root = destination / "src"
    inc_root.mkdir(parents=True, exist_ok=True)
    src_root.mkdir(parents=True, exist_ok=True)

    ns_detail = f"{package.name}_dcl::detail"
    export_macro = f"{package.name.upper()}_DCL_PUBLIC"
    all_headers: list[str] = []

    # Export macro header (public, zero Fast DDS)
    (inc_root / "visibility_control.hpp").write_text(
        f"""#pragma once
#if defined(_WIN32)
#  if defined(DCLCPP_PROVIDER_BUILDING_{package.name.upper()})
#    define {export_macro} __declspec(dllexport)
#  else
#    define {export_macro} __declspec(dllimport)
#  endif
#else
#  define {export_macro} __attribute__((visibility("default")))
#endif
"""
    )

    # 1. Public message headers
    for msg in package.top_level_messages:
        nt = msg.structure.namespaced_type
        pkg_name, group = nt.namespaces
        stem = snake(nt.name)
        typ = cpp_key(nt)
        fn = sym_name(nt)
        hdr_rel = f"{package.name}_dcl/{group}/{stem}.hpp"
        hdr_path = destination / "include" / hdr_rel
        hdr_path.parent.mkdir(parents=True, exist_ok=True)
        all_headers.append(hdr_rel)
        hdr_path.write_text(
            f"""#pragma once
// Generated DCLCPP C++ type-support provider header (ZERO Fast DDS includes).
#include <cstddef>
#include <{pkg_name}/{group}/{stem}.hpp>
#include <{package.name}_dcl/visibility_control.hpp>
#include <dclcpp/type_support.hpp>

namespace {ns_detail} {{
{export_macro} dclcpp::Result<dmw::MessageType> {fn}_type();
{export_macro} dclcpp::Result<std::size_t> {fn}_measure(const {typ}& msg);
}}  // namespace {ns_detail}

namespace dclcpp {{
template <>
struct MessageTypeSupport<{typ}> {{
    static Result<dmw::MessageType> type() {{ return {ns_detail}::{fn}_type(); }}
    static Result<std::size_t> measure(const {typ}& msg) {{ return {ns_detail}::{fn}_measure(msg); }}
}};
}}  // namespace dclcpp
"""
        )

    # 2. Public service headers
    for svc in package.top_level_services:
        nt = svc.namespaced_type
        pkg_name, group = nt.namespaces
        stem = snake(nt.name)
        typ = cpp_key(nt)
        fn = sym_name(nt)
        req_nt = svc.request_message.structure.namespaced_type
        resp_nt = svc.response_message.structure.namespaced_type
        req_fn = sym_name(req_nt)
        resp_fn = sym_name(resp_nt)
        hdr_rel = f"{package.name}_dcl/{group}/{stem}.hpp"
        hdr_path = destination / "include" / hdr_rel
        hdr_path.parent.mkdir(parents=True, exist_ok=True)
        all_headers.append(hdr_rel)
        hdr_path.write_text(
            f"""#pragma once
// Generated DCLCPP C++ type-support provider header (ZERO Fast DDS includes).
#include <cstddef>
#include <{pkg_name}/{group}/{stem}.hpp>
#include <{package.name}_dcl/visibility_control.hpp>
#include <dclcpp/type_support.hpp>

namespace {ns_detail} {{
{export_macro} dclcpp::Result<dmw::MessageType> {req_fn}_type();
{export_macro} dclcpp::Result<std::size_t> {req_fn}_measure(const {typ}::Request& msg);
{export_macro} dclcpp::Result<dmw::MessageType> {resp_fn}_type();
{export_macro} dclcpp::Result<std::size_t> {resp_fn}_measure(const {typ}::Response& msg);
{export_macro} dclcpp::Result<dmw::ServiceType> {fn}_type();
}}  // namespace {ns_detail}

namespace dclcpp {{
template <>
struct MessageTypeSupport<{typ}::Request> {{
    static Result<dmw::MessageType> type() {{ return {ns_detail}::{req_fn}_type(); }}
    static Result<std::size_t> measure(const {typ}::Request& msg) {{ return {ns_detail}::{req_fn}_measure(msg); }}
}};
template <>
struct MessageTypeSupport<{typ}::Response> {{
    static Result<dmw::MessageType> type() {{ return {ns_detail}::{resp_fn}_type(); }}
    static Result<std::size_t> measure(const {typ}::Response& msg) {{ return {ns_detail}::{resp_fn}_measure(msg); }}
}};
template <>
struct ServiceTypeSupport<{typ}> {{
    static Result<dmw::ServiceType> type() {{ return {ns_detail}::{fn}_type(); }}
}};
}}  // namespace dclcpp
"""
        )

    # 3. Public action headers
    for act in package.actions:
        nt = act.namespaced_type
        pkg_name, group = nt.namespaces
        stem = snake(nt.name)
        typ = cpp_key(nt)
        fn = sym_name(nt)
        goal_fn = sym_name(act.goal.structure.namespaced_type)
        res_fn = sym_name(act.result.structure.namespaced_type)
        fb_fn = sym_name(act.feedback.structure.namespaced_type)
        hdr_rel = f"{package.name}_dcl/{group}/{stem}.hpp"
        hdr_path = destination / "include" / hdr_rel
        hdr_path.parent.mkdir(parents=True, exist_ok=True)
        all_headers.append(hdr_rel)
        hdr_path.write_text(
            f"""#pragma once
// Generated DCLCPP C++ action provider header (ZERO Fast DDS includes).
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <action_msgs/msg/goal_status.hpp>
#include <action_msgs/msg/goal_status_array.hpp>
#include <action_msgs/srv/cancel_goal.hpp>
#include <builtin_interfaces/msg/time.hpp>
#include <{pkg_name}/{group}/{stem}.hpp>
#include <{package.name}_dcl/visibility_control.hpp>
#include <dclcpp/type_support.hpp>
#include <dmw/action_server.hpp>
#include <dmw/action_type.hpp>
#include <dmw/clock.hpp>

namespace {ns_detail} {{
{export_macro} dclcpp::Result<dmw::MessageType> {goal_fn}_type();
{export_macro} dclcpp::Result<std::size_t> {goal_fn}_measure(const {typ}::Goal& msg);
{export_macro} dclcpp::Result<dmw::MessageType> {res_fn}_type();
{export_macro} dclcpp::Result<std::size_t> {res_fn}_measure(const {typ}::Result& msg);
{export_macro} dclcpp::Result<dmw::MessageType> {fb_fn}_type();
{export_macro} dclcpp::Result<std::size_t> {fb_fn}_measure(const {typ}::Feedback& msg);
{export_macro} dclcpp::Result<dmw::ActionType> {fn}_type();
inline builtin_interfaces::msg::Time {fn}_ns_to_time(std::int64_t ns) {{
    builtin_interfaces::msg::Time t{{}};
    t.sec = static_cast<std::int32_t>(ns / 1000000000LL);
    t.nanosec = static_cast<std::uint32_t>(ns % 1000000000LL);
    return t;
}}
}}  // namespace {ns_detail}

namespace dclcpp {{
template <>
struct MessageTypeSupport<{typ}::Goal> {{
    static Result<dmw::MessageType> type() {{ return {ns_detail}::{goal_fn}_type(); }}
    static Result<std::size_t> measure(const {typ}::Goal& msg) {{ return {ns_detail}::{goal_fn}_measure(msg); }}
}};
template <>
struct MessageTypeSupport<{typ}::Result> {{
    static Result<dmw::MessageType> type() {{ return {ns_detail}::{res_fn}_type(); }}
    static Result<std::size_t> measure(const {typ}::Result& msg) {{ return {ns_detail}::{res_fn}_measure(msg); }}
}};
template <>
struct MessageTypeSupport<{typ}::Feedback> {{
    static Result<dmw::MessageType> type() {{ return {ns_detail}::{fb_fn}_type(); }}
    static Result<std::size_t> measure(const {typ}::Feedback& msg) {{ return {ns_detail}::{fb_fn}_measure(msg); }}
}};
template <>
struct ActionTypeSupport<{typ}> {{
    using Action = {typ};
    using SendGoalRequest = Action::Impl::SendGoalService::Request;
    using SendGoalResponse = Action::Impl::SendGoalService::Response;
    using CancelGoalRequest = action_msgs::srv::CancelGoal::Request;
    using CancelGoalResponse = action_msgs::srv::CancelGoal::Response;
    using GetResultRequest = Action::Impl::GetResultService::Request;
    using GetResultResponse = Action::Impl::GetResultService::Response;
    using FeedbackMessage = Action::Impl::FeedbackMessage;
    using StatusMessage = action_msgs::msg::GoalStatusArray;

    static Result<dmw::ActionType> type() {{ return {ns_detail}::{fn}_type(); }}

    static void fill_send_goal_request(
        const dmw::GoalId& gid, const Action::Goal& goal, SendGoalRequest& out) {{
        out.goal_id.uuid = gid.data;
        out.goal = goal;
    }}
    static dmw::GoalId send_goal_request_id(const SendGoalRequest& req) {{
        dmw::GoalId g{{}};
        g.data = req.goal_id.uuid;
        return g;
    }}
    static Action::Goal send_goal_request_payload(const SendGoalRequest& req) {{ return req.goal; }}
    static void fill_send_goal_response(
        bool accepted, dmw::TimePoint stamp, SendGoalResponse& out) {{
        out.accepted = accepted;
        out.stamp = {ns_detail}::{fn}_ns_to_time(stamp.nanoseconds);
    }}
    static bool goal_response_accepted(const SendGoalResponse& resp) {{ return resp.accepted; }}

    static void fill_get_result_request(const dmw::GoalId& gid, GetResultRequest& out) {{
        out.goal_id.uuid = gid.data;
    }}
    static dmw::GoalId get_result_request_id(const GetResultRequest& req) {{
        dmw::GoalId g{{}};
        g.data = req.goal_id.uuid;
        return g;
    }}
    static void fill_get_result_response(
        dmw::GoalState state, const Action::Result& res, GetResultResponse& out) {{
        out.status = static_cast<std::int8_t>(state);
        out.result = res;
    }}
    static dmw::GoalState result_response_state(const GetResultResponse& resp) {{
        return static_cast<dmw::GoalState>(resp.status);
    }}
    static Action::Result result_response_payload(const GetResultResponse& resp) {{
        return resp.result;
    }}

    static void fill_cancel_goal_request(const dmw::GoalId& gid, CancelGoalRequest& out) {{
        out.goal_info.goal_id.uuid = gid.data;
        out.goal_info.stamp.sec = 0;
        out.goal_info.stamp.nanosec = 0;
    }}
    static dmw::CancelGoalCriteria cancel_goal_criteria(const CancelGoalRequest& req) {{
        dmw::CancelGoalCriteria c{{}};
        c.goal_id.data = req.goal_info.goal_id.uuid;
        c.stamp = std::chrono::seconds(req.goal_info.stamp.sec) +
                  std::chrono::nanoseconds(req.goal_info.stamp.nanosec);
        return c;
    }}
    static void fill_cancel_goal_response(
        std::int8_t rc, const std::vector<dmw::GoalInfo>& canceling, CancelGoalResponse& out) {{
        out.return_code = rc;
        out.goals_canceling.clear();
        for (const auto& g : canceling) {{
            action_msgs::msg::GoalInfo gi{{}};
            gi.goal_id.uuid = g.goal_id.data;
            gi.stamp = {ns_detail}::{fn}_ns_to_time(g.accepted_stamp.count());
            out.goals_canceling.push_back(gi);
        }}
    }}

    static void fill_feedback_message(
        const dmw::GoalId& gid, const Action::Feedback& fb, FeedbackMessage& out) {{
        out.goal_id.uuid = gid.data;
        out.feedback = fb;
    }}
    static dmw::GoalId feedback_goal_id(const FeedbackMessage& msg) {{
        dmw::GoalId g{{}};
        g.data = msg.goal_id.uuid;
        return g;
    }}
    static Action::Feedback feedback_payload(const FeedbackMessage& msg) {{ return msg.feedback; }}

    static void fill_status_message(
        const std::vector<dmw::GoalStatusInfo>& snap, StatusMessage& out) {{
        out.status_list.clear();
        for (const auto& s : snap) {{
            action_msgs::msg::GoalStatus gs{{}};
            gs.goal_info.goal_id.uuid = s.goal.goal_id.data;
            gs.goal_info.stamp = {ns_detail}::{fn}_ns_to_time(s.goal.accepted_stamp.count());
            gs.status = static_cast<std::int8_t>(s.state);
            out.status_list.push_back(gs);
        }}
    }}
    template <class Fn>
    static void for_each_status(const StatusMessage& msg, Fn&& fn) {{
        for (const auto& s : msg.status_list) {{
            dmw::GoalId gid{{}};
            gid.data = s.goal_info.goal_id.uuid;
            fn(gid, static_cast<dmw::GoalState>(s.status));
        }}
    }}
}};
}}  // namespace dclcpp
"""
        )

    # Umbrella header
    umbrella = ["#pragma once"] + [f"#include <{h}>" for h in sorted(all_headers)]
    (inc_root / f"{package.name}_dcl.hpp").write_text("\n".join(umbrella) + "\n")

    # 4. Compiled C++ provider source (private: links Fast DDS + rosidl_typesupport_fastrtps_cpp)
    cpp: list[str] = [
        "// Generated DCLCPP C++ ROSIDL provider implementation. Do not hand edit.",
        "#include <algorithm>",
        "#include <cstdint>",
        "#include <limits>",
        "#include <type_traits>",
        "#include <stdexcept>",
        "#include <string>",
        "#include <string_view>",
        "",
        "#include <fastcdr/Cdr.h>",
        "#include <fastcdr/FastBuffer.h>",
        "#include <fastcdr/config.h>",
        "#include <fastdds/dds/topic/TopicDataType.hpp>",
        "#include <rosidl_typesupport_fastrtps_cpp/message_type_support.h>",
        "",
        "#include <dmw/fastdds/message_type.hpp>",
        "#include <dclcpp/private/runtime_bridge.hpp>",
        f"#include <{package.name}_dcl/{package.name}_dcl.hpp>",
    ]
    for dep in sorted(package.dependencies):
        if dep == "action_msgs" and package.actions:
            cpp.append("#include <action_msgs_dcl/msg/goal_status_array.hpp>")
            cpp.append("#include <action_msgs_dcl/srv/cancel_goal.hpp>")
    for inc in sorted(package.includes):
        cpp.append(f"#include <{inc}>")

    cpp.append(owned_storage_code(package, loaded))
    cpp.append(
        """
namespace {

template <typename Sample, typename Tag>
class RosTopicDataType final : public eprosima::fastdds::dds::TopicDataType {
public:
    RosTopicDataType() {
        const auto* handle = Tag::support();
        if (!handle || !handle->data) {
            throw std::runtime_error("Missing ROSIDL Fast DDS type support");
        }
        callbacks_ = static_cast<const message_type_support_callbacks_t*>(handle->data);
        if (!callbacks_->cdr_serialize || !callbacks_->cdr_deserialize ||
            !callbacks_->get_serialized_size) {
            throw std::runtime_error("Incomplete ROSIDL serialization callbacks");
        }
        setName(Tag::wire_name());
        m_isGetKeyDefined = false;
        Sample initial{};
        const auto size = callbacks_->get_serialized_size(&initial);
        if (size > std::numeric_limits<std::uint32_t>::max() - 4U)
            throw std::length_error("ROSIDL default serialized size overflows uint32");
        m_typeSize = static_cast<std::uint32_t>(size + 4U);
    }

    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override {
        try {
            eprosima::fastcdr::FastBuffer buffer(
                reinterpret_cast<char*>(payload->data), payload->max_size);
#if FASTCDR_VERSION_MAJOR >= 2
            eprosima::fastcdr::Cdr cdr(
                buffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, eprosima::fastcdr::DDS_CDR);
#else
            eprosima::fastcdr::Cdr cdr(
                buffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, eprosima::fastcdr::Cdr::DDS_CDR);
#endif
            cdr.serialize_encapsulation();
            if (!callbacks_->cdr_serialize(data, cdr)) return false;
#if FASTCDR_VERSION_MAJOR >= 2
            const auto length = cdr.get_serialized_data_length();
#else
            const auto length = cdr.getSerializedDataLength();
#endif
            if (length > std::numeric_limits<std::uint32_t>::max()) return false;
            payload->length = static_cast<std::uint32_t>(length);
            return true;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (...) {
            return false;
        }
    }

    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override {
        try {
            eprosima::fastcdr::FastBuffer buffer(
                reinterpret_cast<char*>(payload->data), payload->length);
#if FASTCDR_VERSION_MAJOR >= 2
            eprosima::fastcdr::Cdr cdr(
                buffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, eprosima::fastcdr::DDS_CDR);
#else
            eprosima::fastcdr::Cdr cdr(
                buffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN, eprosima::fastcdr::Cdr::DDS_CDR);
#endif
            cdr.read_encapsulation();
            if (!callbacks_->cdr_deserialize(cdr, data)) return false;
#if FASTCDR_VERSION_MAJOR >= 2
            const std::size_t consumed = cdr.get_serialized_data_length();
#else
            const std::size_t consumed = cdr.getSerializedDataLength();
#endif
            if (consumed == payload->length) return true;
            const std::size_t aligned = (consumed + 3U) & ~std::size_t{3U};
            if (payload->length != aligned) return false;
            for (std::size_t i = consumed; i < payload->length; ++i) {
                if (payload->data[i] != 0U) return false;
            }
            return true;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (...) {
            return false;
        }
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void* data) override {
        const auto size = callbacks_->get_serialized_size(data);
        if (size > std::numeric_limits<std::uint32_t>::max() - 4U)
            throw std::length_error("ROSIDL serialized size overflows uint32");
        return [size]() { return static_cast<std::uint32_t>(size + 4U); };
    }

    void* createData() override { return new Sample(); }
    void deleteData(void* sample) override { delete static_cast<Sample*>(sample); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }

private:
    const message_type_support_callbacks_t* callbacks_{nullptr};
};

template <typename Sample, typename Tag>
dclcpp::Result<std::size_t> measure_ros_sample(const Sample& sample) {
    try {
        return dclcpp::Result<std::size_t>::success(Tag::measure(sample));
    } catch (const std::length_error& error) {
        return dclcpp::Result<std::size_t>::failure(
            dclcpp::Error(dclcpp::ErrorCode::ResourceExhausted, error.what()));
    }
}

"""
    )

    for msg in package.messages.values():
        nt = msg.structure.namespaced_type
        pkg_name, group = nt.namespaces
        tag = sym_name(nt) + "_tag"
        cpp.extend([
            f"struct {tag} {{",
            "    static const rosidl_message_type_support_t* support() {",
            "        return ROSIDL_TYPESUPPORT_INTERFACE__MESSAGE_SYMBOL_NAME(",
            f"            rosidl_typesupport_fastrtps_cpp, {pkg_name}, {group}, {nt.name})();",
            "    }",
            f'    static const char* wire_name() {{ return "{pkg_name}::{group}::dds_::{nt.name}_"; }}',
            f'    static std::size_t measure(const {cpp_key(nt)}& sample) {{ std::size_t bytes = sizeof(sample); '
            f'dcl_owned_add(bytes, dcl_owned_dynamic_{sym_name(nt)}(sample), 1); return bytes; }}',
            "};",
        ])

    cpp.append("}  // namespace\n")
    cpp.append(f"namespace {ns_detail} {{\n")

    # Emit helper for every message (both top-level and service/action sub-messages)
    emitted_msgs: set[str] = set()
    for msg in package.messages.values():
        nt = msg.structure.namespaced_type
        fn = sym_name(nt)
        if fn in emitted_msgs:
            continue
        emitted_msgs.add(fn)
        typ = cpp_key(nt)
        tag = fn + "_tag"
        digest = digest_for_message(msg, loaded)
        cpp.extend([
            f"dclcpp::Result<dmw::MessageType> {fn}_type() {{",
            f"    return dmw::fastdds::create_message_type<RosTopicDataType<{typ}, {tag}>, {typ}>(\"{digest}\");",
            "}",
            f"dclcpp::Result<std::size_t> {fn}_measure(const {typ}& msg) {{",
            f"    return measure_ros_sample<{typ}, {tag}>(msg);",
            "}",
        ])

    for svc in package.services.values():
        nt = svc.namespaced_type
        fn = sym_name(nt)
        req_fn = sym_name(svc.request_message.structure.namespaced_type)
        resp_fn = sym_name(svc.response_message.structure.namespaced_type)
        cpp.extend([
            f"dclcpp::Result<dmw::ServiceType> {fn}_type() {{",
            f"    auto req = {req_fn}_type();",
            "    if (!req) return dclcpp::Result<dmw::ServiceType>::failure(std::move(req.error()));",
            f"    auto resp = {resp_fn}_type();",
            "    if (!resp) return dclcpp::Result<dmw::ServiceType>::failure(std::move(resp.error()));",
            "    return dclcpp::Result<dmw::ServiceType>::success(",
            "        dmw::ServiceType(std::move(req.value()), std::move(resp.value())));",
            "}",
        ])

    for act in package.actions:
        nt = act.namespaced_type
        fn = sym_name(nt)
        sg_fn = sym_name(act.send_goal_service.namespaced_type)
        gr_fn = sym_name(act.get_result_service.namespaced_type)
        fb_fn = sym_name(act.feedback_message.structure.namespaced_type)
        cpp.extend([
            f"dclcpp::Result<dmw::ActionType> {fn}_type() {{",
            f"    auto sg = {sg_fn}_type();",
            "    if (!sg) return dclcpp::Result<dmw::ActionType>::failure(std::move(sg.error()));",
            "    auto cg = dclcpp::ServiceTypeSupport<action_msgs::srv::CancelGoal>::type();",
            "    if (!cg) return dclcpp::Result<dmw::ActionType>::failure(std::move(cg.error()));",
            f"    auto gr = {gr_fn}_type();",
            "    if (!gr) return dclcpp::Result<dmw::ActionType>::failure(std::move(gr.error()));",
            f"    auto fb = {fb_fn}_type();",
            "    if (!fb) return dclcpp::Result<dmw::ActionType>::failure(std::move(fb.error()));",
            "    auto st = dclcpp::MessageTypeSupport<action_msgs::msg::GoalStatusArray>::type();",
            "    if (!st) return dclcpp::Result<dmw::ActionType>::failure(std::move(st.error()));",
            "    return dclcpp::Result<dmw::ActionType>::success(dmw::ActionType(",
            "        std::move(sg.value()), std::move(cg.value()), std::move(gr.value()),",
            "        std::move(fb.value()), std::move(st.value())));",
            "}",
        ])

    cpp.append(f"}}  // namespace {ns_detail}\n")

    # Static registration of interfaces & rcl_interfaces parameter hook
    cpp.append("namespace {")
    cpp.append("struct StaticProviderRegistrar {")
    cpp.append("    StaticProviderRegistrar() {")
    for msg in package.top_level_messages:
        nt = msg.structure.namespaced_type
        cname = canonical_name(nt)
        digest = digest_for_message(msg, loaded)
        bundle = schema_bundle_for_message(msg, loaded)
        wire = f"{nt.namespaces[0]}::{nt.namespaces[1]}::dds_::{nt.name}_"
        values = [cname, package.name + "_dcl", digest, wire, *bundle]
        quoted = [json.dumps(value, ensure_ascii=False) for value in values]
        cpp.append("        dclcpp::api_private::register_interface_provider("
                   + quoted[0] + ", 0, " + ", ".join(quoted[1:]) + ");")
    for svc in package.top_level_services:
        nt = svc.namespaced_type
        cname = canonical_name(nt)
        digest = digest_for_service(svc, loaded)
        cpp.append(
            f'        dclcpp::api_private::register_interface_provider("{cname}", 1, "{package.name}_dcl", "{digest}", std::nullopt, std::nullopt, std::nullopt, std::nullopt);'
        )
    for act in package.actions:
        nt = act.namespaced_type
        cname = canonical_name(nt)
        digest = digest_for_action(act, loaded)
        cpp.append(
            f'        dclcpp::api_private::register_interface_provider("{cname}", 2, "{package.name}_dcl", "{digest}", std::nullopt, std::nullopt, std::nullopt, std::nullopt);'
        )

    if package.name == "rcl_interfaces":
        cpp.append(
            """        dclcpp::api_private::ParameterTypeSupportProvider hook;
        hook.get_parameters = &rcl_interfaces_dcl::detail::rcl_interfaces_srv_GetParameters_type;
        hook.get_parameter_types = &rcl_interfaces_dcl::detail::rcl_interfaces_srv_GetParameterTypes_type;
        hook.describe_parameters = &rcl_interfaces_dcl::detail::rcl_interfaces_srv_DescribeParameters_type;
        hook.list_parameters = &rcl_interfaces_dcl::detail::rcl_interfaces_srv_ListParameters_type;
        hook.set_parameters = &rcl_interfaces_dcl::detail::rcl_interfaces_srv_SetParameters_type;
        hook.set_parameters_atomically = &rcl_interfaces_dcl::detail::rcl_interfaces_srv_SetParametersAtomically_type;
        hook.parameter_event = &rcl_interfaces_dcl::detail::rcl_interfaces_msg_ParameterEvent_type;
        hook.measure_get_parameters_req = [](const void* p) {
            return rcl_interfaces_dcl::detail::rcl_interfaces_srv_GetParameters_Request_measure(
                *static_cast<const rcl_interfaces::srv::GetParameters::Request*>(p));
        };
        hook.measure_get_parameter_types_req = [](const void* p) {
            return rcl_interfaces_dcl::detail::rcl_interfaces_srv_GetParameterTypes_Request_measure(
                *static_cast<const rcl_interfaces::srv::GetParameterTypes::Request*>(p));
        };
        hook.measure_describe_parameters_req = [](const void* p) {
            return rcl_interfaces_dcl::detail::rcl_interfaces_srv_DescribeParameters_Request_measure(
                *static_cast<const rcl_interfaces::srv::DescribeParameters::Request*>(p));
        };
        hook.measure_list_parameters_req = [](const void* p) {
            return rcl_interfaces_dcl::detail::rcl_interfaces_srv_ListParameters_Request_measure(
                *static_cast<const rcl_interfaces::srv::ListParameters::Request*>(p));
        };
        hook.measure_set_parameters_req = [](const void* p) {
            return rcl_interfaces_dcl::detail::rcl_interfaces_srv_SetParameters_Request_measure(
                *static_cast<const rcl_interfaces::srv::SetParameters::Request*>(p));
        };
        hook.measure_set_parameters_atomically_req = [](const void* p) {
            return rcl_interfaces_dcl::detail::rcl_interfaces_srv_SetParametersAtomically_Request_measure(
                *static_cast<const rcl_interfaces::srv::SetParametersAtomically::Request*>(p));
        };
        hook.measure_parameter_event = [](const void* p) {
            return rcl_interfaces_dcl::detail::rcl_interfaces_msg_ParameterEvent_measure(
                *static_cast<const rcl_interfaces::msg::ParameterEvent*>(p));
        };
        dclcpp::api_private::register_parameter_type_support_provider(std::move(hook));"""
        )

    cpp.append("    }")
    cpp.append("};")
    cpp.append("StaticProviderRegistrar g_provider_registrar;")
    cpp.append("}  // namespace\n")

    (src_root / f"{package.name}_dcl.cpp").write_text("\n".join(cpp))


def generate(
    packages: list[str],
    prefixes: list[Path],
    destination: Path,
    package_dirs: dict[str, Path] | None = None,
    no_install: bool = False,
) -> None:
    package_dirs = package_dirs or {}
    loaded: dict[str, Package] = {}
    visiting: set[str] = set()
    order: list[Package] = []

    def visit(name: str) -> None:
        if name in visiting:
            raise ValueError(f"Cyclic ROSIDL package dependency involving {name}")
        if name in loaded:
            return
        override = package_dirs.get(name)
        if override is not None:
            if not override.is_dir():
                raise ValueError(f"Package override directory does not exist for {name}: {override}")
            directory = override
        else:
            directory = next(
                (prefix / "share" / name for prefix in prefixes if (prefix / "share" / name).is_dir()),
                None,
            )
        if directory is None:
            raise ValueError(f"No installed ROSIDL package {name} in prefixes")
        visiting.add(name)
        pkg = read_package(directory)
        for dep in sorted(pkg.dependencies):
            visit(dep)
        visiting.remove(name)
        loaded[name] = pkg
        order.append(pkg)

    for name in packages:
        visit(name)

    destination.mkdir(parents=True, exist_ok=True)
    cmake = [
        "# Generated DCLCPP standard C++ ROSIDL providers. Do not hand edit.",
        "include(GNUInstallDirs)",
    ]
    if not no_install:
        cmake.extend([
            "if(NOT DEFINED DCLCPP_INSTALL)",
            "    set(DCLCPP_INSTALL ON)",
            "endif()",
        ])
    for pkg in order:
        emit_package(pkg, loaded, destination)
        name = pkg.name
        tgt = f"dclcpp_{name}_dcl"
        alias = f"dclcpp::{name}_dcl"
        pub_deps = [
            "dclcpp::dclcpp",
            f"{name}::{name}__rosidl_generator_cpp",
        ]
        if pkg.actions:
            pub_deps.append("action_msgs::action_msgs__rosidl_generator_cpp")
            pub_deps.append("builtin_interfaces::builtin_interfaces__rosidl_generator_cpp")
        priv_deps = [
            "dmw::fastdds_binding",
            f"{name}::{name}__rosidl_typesupport_fastrtps_cpp",
        ]
        for dep in sorted(pkg.dependencies):
            if dep == "action_msgs" and pkg.actions:
                priv_deps.append("dclcpp::action_msgs_dcl")

        cmake.extend([
            f"if(NOT TARGET {alias})",
            f"if(NOT TARGET {name}::{name}__rosidl_generator_cpp AND NOT TARGET {name}__rosidl_generator_cpp)",
            f"    find_package({name} CONFIG REQUIRED)",
            "endif()",
            f"set(_dclcpp_gen_cpp_target {name}::{name}__rosidl_generator_cpp)",
            f"if(NOT TARGET ${{_dclcpp_gen_cpp_target}} AND TARGET {name}__rosidl_generator_cpp)",
            f"    set(_dclcpp_gen_cpp_target {name}__rosidl_generator_cpp)",
            "endif()",
            f"set(_dclcpp_ts_fastrtps_target {name}::{name}__rosidl_typesupport_fastrtps_cpp)",
            f"if(NOT TARGET ${{_dclcpp_ts_fastrtps_target}} AND TARGET {name}__rosidl_typesupport_fastrtps_cpp)",
            f"    set(_dclcpp_ts_fastrtps_target {name}__rosidl_typesupport_fastrtps_cpp)",
            "endif()",
            f"add_library({tgt} SHARED src/{name}_dcl.cpp)",
            f"add_library({alias} ALIAS {tgt})",
            f"set_target_properties({tgt} PROPERTIES",
            f"    EXPORT_NAME {name}_dcl",
            "    VERSION 1.0.0",
            "    SOVERSION 1",
            "    CXX_STANDARD 17",
            "    CXX_STANDARD_REQUIRED ON",
            "    CXX_EXTENSIONS OFF",
            "    CXX_VISIBILITY_PRESET hidden",
            "    VISIBILITY_INLINES_HIDDEN ON",
            '    INSTALL_RPATH "$ORIGIN"',
            ")",
            f"target_compile_definitions({tgt} PRIVATE DCLCPP_PROVIDER_BUILDING_{name.upper()})",
            f"target_include_directories({tgt} PUBLIC",
            "    $<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/include>",
            "    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>",
            ")",
            f"target_link_libraries({tgt}",
            "    PUBLIC " + " ".join(
                "${_dclcpp_gen_cpp_target}" if d == f"{name}::{name}__rosidl_generator_cpp" else d
                for d in pub_deps
            ),
            "    PRIVATE " + " ".join(
                "${_dclcpp_ts_fastrtps_target}" if d == f"{name}::{name}__rosidl_typesupport_fastrtps_cpp" else d
                for d in priv_deps
            ),
            ")",
            f"target_compile_options({tgt} PRIVATE -Wall -Wextra -Wpedantic -Werror)",
        ])
        if not no_install:
            cmake.extend([
                "if(DCLCPP_INSTALL)",
                f"install(TARGETS {tgt}",
                "    EXPORT dclcppTargets",
                "    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}",
                "    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}",
                "    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}",
                ")",
                f"install(DIRECTORY ${{CMAKE_CURRENT_LIST_DIR}}/include/{name}_dcl",
                "    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}",
                ")",
                "endif()",
            ])
        cmake.append("endif()")

    (destination / "CMakeLists.txt").write_text("\n".join(cmake) + "\n")
    (destination / "manifest.json").write_text(
        json.dumps(
            {
                "format_major": 1,
                "packages": [p.name for p in order],
            },
            indent=2,
        )
        + "\n"
    )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", action="append", required=True)
    parser.add_argument("--prefix", type=Path, action="append", default=[])
    parser.add_argument(
        "--package-dir",
        action="append",
        default=[],
        metavar="NAME=PATH",
        help="Override share/<NAME> lookup with an explicit ROSIDL directory",
    )
    parser.add_argument(
        "--no-install",
        action="store_true",
        help="Omit install() rules in generated CMakeLists.txt",
    )
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    package_dirs: dict[str, Path] = {}
    for entry in args.package_dir:
        if "=" not in entry:
            parser.error(f"Invalid --package-dir value (expected NAME=PATH): {entry}")
        name, path_str = entry.split("=", 1)
        if not name or not path_str:
            parser.error(f"Invalid --package-dir value (expected NAME=PATH): {entry}")
        package_dirs[name] = Path(path_str)
    if not args.prefix and not package_dirs:
        parser.error("At least one --prefix or --package-dir is required")
    generate(
        args.package,
        args.prefix,
        args.output,
        package_dirs=package_dirs,
        no_install=args.no_install,
    )


if __name__ == "__main__":
    main()
