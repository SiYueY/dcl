#!/usr/bin/env python3
"""Build the pinned DCL development native profile from verified local archives.

This reproduces a candidate dependency. It does not grant G-NATIVE, ABI, RSS,
security, statistics, discovery-registry, or production release qualification.
"""

import argparse
import hashlib
import json
import os
import shlex
from pathlib import Path
import subprocess
import tarfile
import tempfile


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def tree_digest(root):
    result = hashlib.sha256()
    for path in sorted(root.rglob("*")):
        if path.is_symlink():
            content = "symlink:" + os.readlink(path)
        elif path.is_file():
            content = digest(path)
        else:
            continue
        result.update((str(path.relative_to(root)) + "\0" + content + "\n").encode())
    return result.hexdigest()


def verify_archive(path, expected):
    if not path.is_file() or digest(path) != expected:
        raise RuntimeError(f"Archive SHA256 mismatch: {path}")


def extract(path, destination, expected_root):
    with tarfile.open(path, "r:gz") as archive:
        for item in archive.getmembers():
            name = Path(item.name)
            if name.is_absolute() or ".." in name.parts or not name.parts or name.parts[0] != expected_root:
                raise RuntimeError(f"Unsafe archive path: {item.name}")
            if not (item.isfile() or item.isdir() or item.issym() or item.islnk()):
                raise RuntimeError(f"Unsupported archive entry: {item.name}")
            if item.issym() or item.islnk():
                target = name.parent / item.linkname if item.issym() else Path(item.linkname)
                resolved = (destination / target).resolve()
                if destination.resolve() not in resolved.parents:
                    raise RuntimeError(f"Archive link escapes destination: {item.name}")
        # Archives are pinned by SHA256; path/link checks also cover Python 3.10.
        if hasattr(tarfile, "data_filter"):
            archive.extractall(destination, filter="data")
        else:
            archive.extractall(destination)


def run(*command, cwd=None):
    subprocess.run([str(value) for value in command], cwd=cwd, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    authority = Path(__file__).resolve().parents[1] / "native" / "fastdds"
    manifest = json.loads((authority / "profiles.json").read_text())
    parser.add_argument("--profile", choices=manifest["profiles"], required=True)
    parser.add_argument("--fastdds-archive", type=Path, required=True)
    parser.add_argument("--asio-archive", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--prefix", type=Path, required=True)
    parser.add_argument("--fastcdr-dir", type=Path, help="Directory containing fastcdr-config.cmake")
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--sanitizer", choices=("none", "address", "thread"), default="none",
                        help="Build native code with assertions and ASan/UBSan or TSan instrumentation")
    parser.add_argument("--tsan-legacy-clock-fallback", action="store_true",
                        help="Use interceptable libstdc++ timed waits; not valid for real-clock jump qualification")
    parser.add_argument("--prepare-only", action="store_true", help="Verify, extract and patch; do not build/install")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.tsan_legacy_clock_fallback and args.sanitizer != "thread":
        parser.error("--tsan-legacy-clock-fallback requires --sanitizer thread")
    profile = manifest["profiles"][args.profile]
    patch = authority / profile["patch"]
    if digest(patch) != profile["patch_sha256"]:
        raise RuntimeError("Controlled patch SHA256 mismatch")
    patches = [patch]
    for entry in profile.get("additional_patches", []):
        additional = authority / entry["path"]
        if digest(additional) != entry["sha256"]:
            raise RuntimeError("Additional controlled patch SHA256 mismatch")
        patches.append(additional)
    verify_archive(args.fastdds_archive, profile["archive_sha256"])
    verify_archive(args.asio_archive, manifest["asio"]["archive_sha256"])
    root = args.build_dir.resolve()
    prefix = args.prefix.resolve()
    if root == prefix or root in prefix.parents or prefix in root.parents:
        raise RuntimeError("Build and installation directories must be independent")
    recipe = {
        "profile": args.profile,
        "fastdds_archive": profile["archive_sha256"],
        "asio_archive": manifest["asio"]["archive_sha256"],
        "patch": profile["patch_sha256"],
        "fastcdr": profile["fastcdr"],
        "abi_configuration": profile["abi_configuration"],
    }
    if len(patches) > 1:
        recipe["additional_patches"] = [digest(value) for value in patches[1:]]
    if args.sanitizer != "none":
        recipe["sanitizer"] = args.sanitizer
    clock_compat = authority.parents[1] / "cmake" / "tsan_legacy_clock.hpp"
    if args.tsan_legacy_clock_fallback:
        recipe["tsan_legacy_clock_fallback"] = digest(clock_compat)
    marker = root / "source-receipt.json"
    source = root / "vendor" / profile["root"]
    asio = root / "vendor" / manifest["asio"]["root"]
    if marker.exists():
        receipt = json.loads(marker.read_text())
        if receipt["recipe"] != recipe or receipt["source_sha256"] != tree_digest(source) or receipt["asio_sha256"] != tree_digest(asio):
            raise RuntimeError("Prepared source differs from its receipt; choose a fresh build directory")
    else:
        if root.exists() and any(root.iterdir()):
            raise RuntimeError("Refusing to modify an unmanaged nonempty build directory")
        root.mkdir(parents=True, exist_ok=True)
        # Failed preparation never leaves a trusted receipt or partial source.
        with tempfile.TemporaryDirectory(prefix="prepare-", dir=root) as temporary:
            staging = Path(temporary)
            extract(args.fastdds_archive, staging, profile["root"])
            extract(args.asio_archive, staging, manifest["asio"]["root"])
            for selected_patch in patches:
                run("patch", "--batch", "--fuzz=0", "-p1", "-i", selected_patch, cwd=staging / profile["root"])
            staging.chmod(0o755)
            staging.rename(root / "vendor")
        receipt = {"recipe": recipe, "source_sha256": tree_digest(source), "asio_sha256": tree_digest(asio)}
        marker.write_text(json.dumps(receipt, indent=2) + "\n")
    if args.prepare_only:
        print(json.dumps({"status": "prepared; not built or qualified", **receipt}, indent=2))
        return

    installed_receipt = prefix / "dcl-native-profile.json"
    if prefix.exists() and any(prefix.iterdir()):
        if not installed_receipt.exists():
            raise RuntimeError("Refusing to overwrite an unmanaged installation prefix")
        old = json.loads(installed_receipt.read_text())
        for name, expected in old["artifacts"].items():
            if not (prefix / name).is_file() or digest(prefix / name) != expected:
                raise RuntimeError("Installed artifacts changed; choose a fresh prefix")
        if old["recipe"] != recipe:
            raise RuntimeError("Installed recipe differs; choose a fresh prefix")
        print(f"Verified existing controlled development profile in {prefix}")
        return

    dependency_check = root / "dependency-check"
    dependency_check.mkdir(exist_ok=True)
    (dependency_check / "CMakeLists.txt").write_text(
        "cmake_minimum_required(VERSION 3.16)\nproject(dcl_native_dependency LANGUAGES CXX)\n"
        f"find_package(fastcdr {profile['fastcdr']} EXACT CONFIG REQUIRED)\n"
        'file(WRITE "${CMAKE_BINARY_DIR}/dependency.txt" "compiler=${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}\\nfastcdr=${fastcdr_VERSION}\\n")\n'
    )
    fastcdr = [f"-Dfastcdr_DIR={args.fastcdr_dir.resolve()}"] if args.fastcdr_dir else []
    run("cmake", "-S", dependency_check, "-B", root / "dependency-build", *fastcdr)
    options = [
        "-DCMAKE_BUILD_TYPE=Release",
        f"-DCMAKE_CXX_FLAGS_RELEASE={'-O1 -DNDEBUG' if args.sanitizer == 'none' else '-O1 -g'}",
        "-DCMAKE_INSTALL_LIBDIR=lib", "-DBUILD_TESTING=OFF", "-DCOMPILE_EXAMPLES=OFF",
        # These macros affect public native layouts/vtables consumed by the
        # distribution's prebuilt ROS 2 plugins. Match that ABI configuration.
        *[f"-D{name}={value}" for name, value in profile["abi_configuration"].items()],
        "-DTHIRDPARTY=OFF", "-DTHIRDPARTY_UPDATE=OFF", f"-DAsio_INCLUDE_DIR={asio / 'asio' / 'include'}",
        f"-DCMAKE_INSTALL_PREFIX={prefix}", *fastcdr,
    ]
    if args.sanitizer != "none":
        instrumentation = "address,undefined" if args.sanitizer == "address" else "thread"
        compile_flags = f"-fsanitize={instrumentation} -fno-omit-frame-pointer"
        if args.tsan_legacy_clock_fallback:
            compile_flags += " -include " + shlex.quote(str(clock_compat))
        options.extend([
            f"-DCMAKE_CXX_FLAGS={compile_flags}",
            f"-DCMAKE_SHARED_LINKER_FLAGS=-fsanitize={instrumentation}",
            f"-DCMAKE_EXE_LINKER_FLAGS=-fsanitize={instrumentation}",
        ])
    run("cmake", "-S", source, "-B", root / "build", "-G", "Ninja", *options)
    # The native install also contains its discovery-server tool. Build the
    # complete selected configuration so install never relies on stale tools.
    run("cmake", "--build", root / "build", "-j", args.jobs)
    prefix.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="." + prefix.name + "-", dir=prefix.parent) as temporary:
        staging = Path(temporary)
        run("cmake", "--install", root / "build", "--prefix", staging)
        library = staging / "lib" / f"libfastrtps.so.{args.profile}"
        symbols = subprocess.check_output(["nm", "-D", "--defined-only", str(library)], text=True)
        exported = {line.split()[-1].split("@", 1)[0] for line in symbols.splitlines() if line.split()}
        if "dcl_fastdds_profile_v1" not in exported:
            raise RuntimeError("Built library is missing the controlled profile witness")
        output = {
            **receipt, "status": "built development candidate; not production-qualified",
            "options": options, "dependency": (root / "dependency-build" / "dependency.txt").read_text(),
            "artifacts": {str(path.relative_to(staging)): digest(path)
                          for path in sorted(staging.rglob("*")) if path.is_file()},
        }
        (staging / "dcl-native-profile.json").write_text(json.dumps(output, indent=2) + "\n")
        staging.chmod(0o755)
        staging.rename(prefix)
    print(f"Built controlled development profile in {prefix}; G-NATIVE remains open")


if __name__ == "__main__":
    main()
