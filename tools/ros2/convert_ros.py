#!/usr/bin/env python3
"""Thin wrapper around official ROS 2 and Fast DDS-Gen conversion tools.

This script does not parse ROS IDL or generate DCL bindings/glue. It invokes:

1. rosidl translate: ROS 2 .msg/.srv -> OMG IDL
2. fastddsgen -typeros2: OMG IDL -> stock Fast DDS C++ types/PubSubTypes

The generated stock C++ PubSubTypes are directly accepted as DCL template
parameters; no additional DCL glue is generated.
"""

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def fail(message):
    print(f"error: {message}", file=sys.stderr)
    return 1


def run_command(argv, dry_run=False):
    print("+", " ".join(argv), flush=True)
    if dry_run:
        return 0
    result = subprocess.run(argv, check=False)
    return result.returncode


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def resolve_tool(explicit, env_name, default_name=None):
    if explicit:
        return explicit
    env_value = os.environ.get(env_name)
    if env_value:
        return env_value
    if default_name:
        found = shutil.which(default_name)
        if found:
            return found
    return None


def resolve_java(explicit):
    if explicit:
        return explicit
    java_home = os.environ.get("JAVA_HOME")
    if java_home:
        candidate = Path(java_home) / "bin" / "java"
        if candidate.exists():
            return str(candidate)
    return shutil.which("java")


def find_input(include_dirs, spec):
    rel = Path(spec)
    if rel.is_absolute():
        raise ValueError(f"input must be package-relative, got absolute path: {spec}")
    if len(rel.parts) != 3 or rel.parts[1] not in ("msg", "srv"):
        raise ValueError(
            f"input must use <pkg>/msg/<Name>.msg or <pkg>/srv/<Name>.srv form: {spec}"
        )
    if rel.parts[1] == "srv" and rel.suffix != ".srv":
        raise ValueError(f"service input must end with .srv: {spec}")
    if rel.parts[1] == "msg" and rel.suffix != ".msg":
        raise ValueError(f"message input must end with .msg: {spec}")
    for root in include_dirs:
        candidate = root / rel
        if candidate.is_file():
            return root, rel, candidate
    raise ValueError(f"input not found under any --include-dir: {spec}")


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Convert ROS 2 .msg/.srv files to IDL and Fast DDS C++ using official tools."
    )
    parser.add_argument(
        "--include-dir",
        action="append",
        required=True,
        help="ROS source root containing <pkg>/msg and <pkg>/srv (repeatable)",
    )
    parser.add_argument(
        "--msg",
        action="append",
        default=[],
        help="Message input relative to an include dir: <pkg>/msg/<Name>.msg",
    )
    parser.add_argument(
        "--srv",
        action="append",
        default=[],
        help="Service input relative to an include dir: <pkg>/srv/<Name>.srv",
    )
    parser.add_argument("--idl-out", required=True, help="Directory for generated OMG IDL files")
    parser.add_argument(
        "--cpp-out", required=True, help="Directory for generated Fast DDS C++ files"
    )
    parser.add_argument("--rosidl", help="Path to rosidl executable (or DCL_ROSIDL)")
    parser.add_argument(
        "--fastddsgen-jar",
        help="Path to fastddsgen.jar (or DCL_FASTDDSGEN_JAR)",
    )
    parser.add_argument("--java", help="Path to java executable (or JAVA_HOME/bin/java)")
    parser.add_argument(
        "--dry-run", action="store_true", help="Print external commands without running them"
    )
    args = parser.parse_args(argv)

    if not args.msg and not args.srv:
        return fail("at least one --msg or --srv input is required")

    include_dirs = [Path(root).resolve() for root in args.include_dir]
    idl_out = Path(args.idl_out).resolve()
    cpp_out = Path(args.cpp_out).resolve()

    inputs = []
    try:
        for spec in args.msg + args.srv:
            root, rel, absolute = find_input(include_dirs, spec)
            kind = rel.parts[1]
            package = rel.parts[0]
            inputs.append((root, rel, absolute, package, kind))
    except ValueError as error:
        return fail(str(error))

    rosidl = resolve_tool(args.rosidl, "DCL_ROSIDL", "rosidl")
    fastddsgen_jar = resolve_tool(args.fastddsgen_jar, "DCL_FASTDDSGEN_JAR")
    java = resolve_java(args.java)

    if not args.dry_run:
        if not rosidl or not Path(rosidl).exists():
            return fail("rosidl executable not found; pass --rosidl or DCL_ROSIDL")
        if not fastddsgen_jar or not Path(fastddsgen_jar).exists():
            return fail(
                "fastddsgen.jar not found; pass --fastddsgen-jar or DCL_FASTDDSGEN_JAR"
            )
        if not java:
            return fail("java executable not found; pass --java or install a JRE/JDK")
        print(f"rosidl: {rosidl}")
        print(f"fastddsgen.jar: {fastddsgen_jar} sha256={sha256_file(Path(fastddsgen_jar))}")
        print(f"java: {java}")

    if not args.dry_run:
        idl_out.mkdir(parents=True, exist_ok=True)
        cpp_out.mkdir(parents=True, exist_ok=True)

    include_args = []
    for root in include_dirs:
        include_args.extend(["-I", str(root)])

    for root, rel, absolute, package, kind in inputs:
        del absolute
        idl_file = idl_out / package / kind / (rel.stem + ".idl")
        if not args.dry_run:
            idl_file.parent.mkdir(parents=True, exist_ok=True)
        rosidl_args = [
            str(rosidl),
            "translate",
            package,
            f"{root}:{rel.as_posix()}",
            "--to",
            "idl",
            "--from",
            kind,
            *include_args,
            "-o",
            str(idl_out),
        ]
        rc = run_command(rosidl_args, args.dry_run)
        if rc != 0:
            return rc

        if not args.dry_run and not idl_file.is_file():
            return fail(f"rosidl did not produce expected IDL file: {idl_file}")

        with tempfile.TemporaryDirectory(prefix="dcl-fastddsgen-") as temp:
            fastddsgen_args = [
                str(java) if java else "java",
                "-jar",
                str(fastddsgen_jar),
                "-replace",
                "-typeros2",
                "-d",
                temp,
                "-I",
                str(idl_out),
                *include_args,
                str(idl_file),
            ]
            rc = run_command(fastddsgen_args, args.dry_run)
            if rc != 0:
                return rc

            if args.dry_run:
                continue

            generated = [
                Path(temp) / f"{rel.stem}.h",
                Path(temp) / f"{rel.stem}.cxx",
                Path(temp) / f"{rel.stem}PubSubTypes.h",
                Path(temp) / f"{rel.stem}PubSubTypes.cxx",
            ]
            target_dir = cpp_out / package / kind
            target_dir.mkdir(parents=True, exist_ok=True)
            for source in generated:
                if not source.is_file():
                    return fail(f"fastddsgen did not produce expected file: {source.name}")
                shutil.copy2(source, target_dir / source.name)

    if not args.dry_run:
        print(f"IDL output: {idl_out}")
        print(f"C++ output: {cpp_out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
