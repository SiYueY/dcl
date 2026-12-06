#!/usr/bin/env python3
"""Generate the unique DCLPY binding provider for each ROSIDL package.

Run with the ROS installation's build-tools Python after sourcing its setup.
The emitted extensions use the independently selected CMake Python ABI and
include canonical DCLSCHEMA1 SHA-256 digests and provider manifests.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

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


def key(namespaced: NamespacedType) -> str:
    return "::".join(namespaced.namespaced_name())


def variable(namespaced: NamespacedType) -> str:
    return "_".join(namespaced.namespaced_name())


def qualified(namespaced: NamespacedType) -> str:
    package, group = namespaced.namespaces
    return f"{package}_dclpy.{group}.{namespaced.name}"


def canonical_name(namespaced: NamespacedType) -> str:
    package, group = namespaced.namespaces
    return f"{package}/{group}/{namespaced.name}"


def compute_dclschema1_digest(sources: dict[str, bytes]) -> str:
    """Compute canonical DCLSCHEMA1 SHA-256 hex digest over sorted relative paths."""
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
    idl_files: dict[str, Path] = field(default_factory=dict)  # canonical_name -> idl path
    top_level_messages: set[str] = field(default_factory=set)
    top_level_services: set[str] = field(default_factory=set)

    def message(self, value: Message) -> None:
        self.messages[key(value.structure.namespaced_type)] = value
        for member in value.structure.members:
            element = member.type
            while isinstance(element, AbstractNestedType):
                element = element.value_type
            if isinstance(element, NamespacedType) and element.namespaces[0] != self.name:
                self.dependencies.add(element.namespaces[0])

    def service(self, value: Service) -> None:
        self.services[key(value.namespaced_type)] = value
        self.message(value.request_message)
        self.message(value.response_message)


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
        package.includes.update({f"{package.name}/{group}/{stem}.hpp",
            f"{package.name}/{group}/detail/{stem}__rosidl_typesupport_fastrtps_cpp.hpp"})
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
                package.message(element)
                cname = canonical_name(element.structure.namespaced_type)
                package.idl_files[cname] = path
                package.top_level_messages.add(key(element.structure.namespaced_type))
            elif isinstance(element, Service):
                package.service(element)
                cname = canonical_name(element.namespaced_type)
                package.idl_files[cname] = path
                package.top_level_services.add(key(element.namespaced_type))
                for sub in (element.request_message, element.response_message):
                    package.idl_files[canonical_name(sub.structure.namespaced_type)] = path
            elif isinstance(element, Action):
                package.actions.append(element)
                cname = canonical_name(element.namespaced_type)
                package.idl_files[cname] = path
                for message in (element.goal, element.result, element.feedback, element.feedback_message):
                    package.message(message)
                    package.idl_files[canonical_name(message.structure.namespaced_type)] = path
                for svc in (element.send_goal_service, element.get_result_service):
                    package.service(svc)
                    package.idl_files[canonical_name(svc.namespaced_type)] = path
                    for sub in (svc.request_message, svc.response_message):
                        package.idl_files[canonical_name(sub.structure.namespaced_type)] = path
                # Standard Cancel/Status are owned by action_msgs, never bound
                # a second time inside an action provider.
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
    pkg_name = nt.namespaces[0]
    pkg = loaded.get(pkg_name)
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
                dep_msg = dep_pkg.messages.get(key(element))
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


def digest_for_message(msg: Message, loaded: dict[str, Package]) -> tuple[str, list[str]]:
    sources: dict[str, bytes] = {}
    collect_closure_for_message(msg, loaded, sources, set())
    return compute_dclschema1_digest(sources), sorted(sources.keys())


def digest_for_service(svc: Service, loaded: dict[str, Package]) -> tuple[str, list[str]]:
    sources: dict[str, bytes] = {}
    visited: set[str] = set()
    collect_closure_for_message(svc.request_message, loaded, sources, visited)
    collect_closure_for_message(svc.response_message, loaded, sources, visited)
    return compute_dclschema1_digest(sources), sorted(sources.keys())


def digest_for_action(act: Action, loaded: dict[str, Package]) -> tuple[str, list[str]]:
    sources: dict[str, bytes] = {}
    visited: set[str] = set()
    for m in (act.goal, act.result, act.feedback, act.feedback_message,
              act.send_goal_service.request_message, act.send_goal_service.response_message,
              act.get_result_service.request_message, act.get_result_service.response_message):
        collect_closure_for_message(m, loaded, sources, visited)
    return compute_dclschema1_digest(sources), sorted(sources.keys())


def field_rules(kind: Any) -> str:
    bound = getattr(kind, "maximum_size", None)
    if isinstance(kind, Array):
        bound = kind.size
    element_bound = getattr(getattr(kind, "value_type", None), "maximum_size", None)
    maximum = "std::numeric_limits<std::size_t>::max()"
    return "{" + (str(bound) if bound is not None else maximum) + ", " + (
        str(element_bound) if element_bound is not None else maximum) + "}"


def foreign_binding(namespaced: NamespacedType, capsule_kind: str) -> str:
    package, group = namespaced.namespaces
    capsule_name = f"dclpy.{capsule_kind}BindingV1"
    attribute = f"__dclpy_{capsule_kind.lower()}_binding__"
    cpp_type = f"dclpy::Dclpy{capsule_kind}BindingV1"
    return (f'dclpy::dependency_binding<{cpp_type}>('
            f'dep_{package}.attr("{group}").attr("{namespaced.name}").attr("{attribute}"), '
            f'"{capsule_name}")')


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
    output = destination / f"{package.name}_dclpy"
    output.mkdir(parents=True, exist_ok=True)
    cpp = ["// Generated from installed ROSIDL. Do not hand edit.",
           '#include "dclpy/rosidl_provider.hpp"',
           '#include "dclpy/field.hpp"', '#include <algorithm>', '#include <stdexcept>', '#include <type_traits>']
    cpp += [f"#include <{include}>" for include in sorted(package.includes)]
    cpp += ["namespace py = pybind11;", owned_storage_code(package, loaded)]
    for message in package.messages.values():
        typename = message.structure.namespaced_type
        package_name, group = typename.namespaces
        tag = variable(typename) + "_tag"
        cpp += [f"struct {tag} {{",
                "static const rosidl_message_type_support_t* support() {",
                "return ROSIDL_TYPESUPPORT_INTERFACE__MESSAGE_SYMBOL_NAME("
                f"rosidl_typesupport_fastrtps_cpp, {package_name}, {group}, {typename.name})(); }}",
                f'static const char* wire_name() {{ return "{package_name}::{group}::dds_::{typename.name}_"; }}',
                f'static std::size_t measure(const {key(typename)}& sample) {{ std::size_t bytes = sizeof(sample); '
                f'dcl_owned_add(bytes, dcl_owned_dynamic_{variable(typename)}(sample), 1); return bytes; }}',
                "};"]
    cpp += [f"PYBIND11_MODULE(_{package.name}, module) {{", "dclpy::register_provider_errors();", "py::list dependencies;",
            'module.attr("__dclpy_compatibility_id__") = dclpy::interface_compatibility_id();']
    for dependency in sorted(package.dependencies):
        cpp += [f'auto dep_{dependency} = py::module_::import("{dependency}_dclpy");',
                f'if (py::cast<std::string>(dep_{dependency}.attr("__dclpy_compatibility_id__")) != dclpy::interface_compatibility_id()) '
                'throw py::import_error("Incompatible DCLPY dependency module");',
                f"dependencies.append(dep_{dependency});"]
    cpp += ['module.attr("__dclpy_dependencies__") = dependencies;']
    groups: dict[str, list[str]] = {"msg": [], "srv": [], "action": []}
    manifest_interfaces: list[dict[str, Any]] = []

    for msg_key, message in package.messages.items():
        typename = message.structure.namespaced_type
        typ = key(typename)
        var = variable(typename)
        cls = var + "_class"
        group = typename.namespaces[1]
        groups[group].append(typename.name)
        digest, closure = digest_for_message(message, loaded)
        bundle = schema_bundle_for_message(message, loaded) if group == "msg" else None
        cpp += [f'auto {cls} = py::class_<{typ}>(module, "{typename.name}");',
                f"{cls}.def(py::init([](py::kwargs kwargs) {{",
                f"auto sample = std::make_unique<{typ}>();"]
        allowed = " || ".join(f'key == "{member.name}"' for member in message.structure.members) or "false"
        cpp += ["for (const auto& item : kwargs) {", "auto key = py::cast<std::string>(item.first);",
                f'if (!({allowed})) throw py::type_error("Unknown message field: " + key);', "}"]
        for member in message.structure.members:
            cpp += [f'if (kwargs.contains("{member.name}")) dclpy::assign(*sample, &{typ}::{member.name}, '
                    f'kwargs["{member.name}"], {field_rules(member.type)});']
        cpp += ["return sample; }));"]
        for member in message.structure.members:
            cpp += [f'dclpy::field({cls}, "{member.name}", &{typ}::{member.name}, {field_rules(member.type)});']
        for constant in message.constants:
            cpp += [f'{cls}.attr("{constant.name}") = py::cast({typ}::{constant.name});']
        cpp += [f'auto* {var}_binding = dclpy::MessageAdapter<{typ}, {var}_tag>::initialize("{qualified(typename)}", "{digest}");',
                f'{cls}.attr("__dclpy_message_binding__") = py::capsule({var}_binding, "dclpy.MessageBindingV1");']
        if msg_key in package.top_level_messages and group == "msg":
            assert bundle is not None
            cpp += [f'{cls}.attr("__dclpy_schema_bundle__") = py::make_tuple('
                    + ", ".join(json.dumps(value, ensure_ascii=False) for value in bundle) + ");"]
            manifest_interfaces.append({
                "canonical_name": canonical_name(typename),
                "kind": "message",
                "module": f"{package.name}_dclpy.{group}",
                "class_name": typename.name,
                "wire_type_name": f"{package.name}::{group}::dds_::{typename.name}_",
                "schema_digest": digest,
                "source_closure": closure,
                "schema_name": bundle[0],
                "schema_encoding": bundle[1],
                "schema_text": bundle[2],
            })

    for svc_key, service in package.services.items():
        typename = service.namespaced_type
        typ, var = key(typename), variable(typename)
        request = variable(service.request_message.structure.namespaced_type)
        response = variable(service.response_message.structure.namespaced_type)
        group = typename.namespaces[1]
        groups[group].append(typename.name)
        digest, closure = digest_for_service(service, loaded)
        cpp += [f'auto {var}_class = py::class_<{typ}>(module, "{typename.name}");',
                f'{var}_class.attr("Request") = {request}_class;',
                f'{var}_class.attr("Response") = {response}_class;',
                f'auto* {var}_binding = dclpy::ServiceAdapter<{typ}>::initialize("{qualified(typename)}", '
                f'{request}_binding, {response}_binding, "{digest}");',
                f'{var}_class.attr("__dclpy_service_binding__") = py::capsule({var}_binding, "dclpy.ServiceBindingV1");']
        if svc_key in package.top_level_services and group == "srv":
            manifest_interfaces.append({
                "canonical_name": canonical_name(typename),
                "kind": "service",
                "module": f"{package.name}_dclpy.{group}",
                "class_name": typename.name,
                "schema_digest": digest,
                "source_closure": closure,
            })

    for action in package.actions:
        typename = action.namespaced_type
        typ, var = key(typename), variable(typename)
        goal, result, feedback, feedback_message = [variable(m.structure.namespaced_type)
            for m in (action.goal, action.result, action.feedback, action.feedback_message)]
        send, get = [variable(s.namespaced_type) for s in (action.send_goal_service, action.get_result_service)]
        groups["action"].append(typename.name)
        digest, closure = digest_for_action(action, loaded)
        cancel_type = NamespacedType(["action_msgs", "srv"], "CancelGoal")
        status_type = NamespacedType(["action_msgs", "msg"], "GoalStatusArray")
        cpp += [f'auto {var}_class = py::class_<{typ}>(module, "{typename.name}");',
                f'auto {var}_impl = py::class_<{typ}::Impl>(module, "{typename.name}_Impl");',
                f'{var}_class.attr("Goal") = {goal}_class;', f'{var}_class.attr("Result") = {result}_class;',
                f'{var}_class.attr("Feedback") = {feedback}_class;',
                f'{var}_class.attr("Impl") = {var}_impl;',
                f'{var}_impl.attr("SendGoalService") = {send}_class;',
                f'{var}_impl.attr("GetResultService") = {get}_class;',
                f'{var}_impl.attr("CancelGoalService") = dep_action_msgs.attr("srv").attr("CancelGoal");',
                f'{var}_impl.attr("FeedbackMessage") = {feedback_message}_class;',
                f'{var}_impl.attr("GoalStatusMessage") = dep_action_msgs.attr("msg").attr("GoalStatusArray");',
                f'auto* {var}_binding = dclpy::ActionAdapter<{typ}>::initialize("{qualified(typename)}", '
                f'{goal}_binding, {result}_binding, {feedback}_binding, {send}_binding, '
                f'{foreign_binding(cancel_type, "Service")}, {get}_binding, {feedback_message}_binding, '
                f'{foreign_binding(status_type, "Message")}, "{digest}");',
                f'{var}_class.attr("__dclpy_action_binding__") = py::capsule({var}_binding, "dclpy.ActionBindingV1");']
        manifest_interfaces.append({
            "canonical_name": canonical_name(typename),
            "kind": "action",
            "module": f"{package.name}_dclpy.action",
            "class_name": typename.name,
            "schema_digest": digest,
            "source_closure": closure,
        })

    cpp += ["}"]
    (output / "binding.cpp").write_text("\n".join(cpp) + "\n")
    for group, names in groups.items():
        path = output / group
        path.mkdir(exist_ok=True)
        source = f"from .._{package.name} import " + ", ".join(names) + "\n" if names else ""
        (path / "__init__.py").write_text(source)
    (output / "__init__.py").write_text(
        f"from ._{package.name} import __dclpy_compatibility_id__\nfrom . import msg, srv, action\n"
    )
    (output / "manifest.json").write_text(json.dumps({
        "format_major": 1,
        "canonical_package": package.name,
        "provider_id": f"{package.name}_dclpy",
        "interface_abi": 1,
        "interfaces": sorted(manifest_interfaces, key=lambda x: x["canonical_name"]),
    }, indent=2) + "\n")


def generate(packages: list[str], prefixes: list[Path], destination: Path) -> None:
    loaded: dict[str, Package] = {}
    visiting: set[str] = set()
    order: list[Package] = []

    def visit(name: str) -> None:
        if name in visiting:
            raise ValueError(f"Cyclic ROSIDL package dependency involving {name}")
        if name in loaded:
            return
        directory = next((prefix / "share" / name for prefix in prefixes
                          if (prefix / "share" / name).is_dir()), None)
        if directory is None:
            raise ValueError(f"No installed ROSIDL package {name} in the supplied prefixes")
        visiting.add(name)
        package = read_package(directory)
        for dependency in sorted(package.dependencies):
            visit(dependency)
        visiting.remove(name)
        loaded[name] = package
        order.append(package)

    for name in packages:
        visit(name)
    destination.mkdir(parents=True, exist_ok=True)
    cmake = ["cmake_minimum_required(VERSION 3.20)", "project(dclpy_interfaces LANGUAGES CXX)",
             "find_package(Python 3.10 COMPONENTS Interpreter Development.Module REQUIRED)",
             "find_package(pybind11 2.9 CONFIG REQUIRED)", "find_package(dmw 1.0 CONFIG REQUIRED)",
             "find_package(fastcdr CONFIG REQUIRED)",
             'set(DCLPY_INCLUDE_DIR "" CACHE PATH "DCLPY public binding headers")',
             'if(NOT EXISTS "${DCLPY_INCLUDE_DIR}/dclpy/interface_binding.h")',
             'message(FATAL_ERROR "DCLPY_INCLUDE_DIR must point to the shared binding headers")', "endif()",
             'set(DCLPY_ROS_PROFILE "humble" CACHE STRING "Frozen ROS interface profile")']
    for package in order:
        emit_package(package, loaded, destination)
        name = package.name
        target = name + "_dclpy"
        cmake += [f"find_package({name} CONFIG REQUIRED)",
                  f"pybind11_add_module({target} NO_EXTRAS {target}/binding.cpp)",
                  f"target_link_libraries({target} PRIVATE dmw::fastdds_binding "
                  f"{name}::{name}__rosidl_typesupport_fastrtps_cpp)",
                  f"target_include_directories({target} PRIVATE ${{DCLPY_INCLUDE_DIR}})",
                  f"target_compile_features({target} PRIVATE cxx_std_17)",
                  f'target_compile_definitions({target} PRIVATE DCLPY_ROS_PROFILE="${{DCLPY_ROS_PROFILE}}")',
                  f"target_compile_options({target} PRIVATE -Wall -Wextra -Wpedantic -Werror)",
                  f'set_target_properties({target} PROPERTIES OUTPUT_NAME _{name} '
                  'INSTALL_RPATH "$<TARGET_FILE_DIR:dmw::dmw>" INSTALL_RPATH_USE_LINK_PATH TRUE)',
                  f"install(TARGETS {target} LIBRARY DESTINATION {target})",
                  f'install(DIRECTORY {target}/ DESTINATION {target} FILES_MATCHING PATTERN "*.py" PATTERN "manifest.json")']
    (destination / "CMakeLists.txt").write_text("\n".join(cmake) + "\n")
    (destination / "manifest.json").write_text(json.dumps({
        "format_major": 1,
        "packages": [package.name for package in order],
        "interface_abi": 1,
        "sources": {package.name: str(package.directory) for package in order},
    }, indent=2) + "\n")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", action="append", required=True)
    parser.add_argument("--prefix", type=Path, action="append", required=True)
    parser.add_argument("--output", type=Path, required=True)
    arguments = parser.parse_args()
    generate(arguments.package, arguments.prefix, arguments.output)


if __name__ == "__main__":
    main()
