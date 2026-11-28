#!/usr/bin/env python3
"""Check the reviewed DMW public-header inventory against a Git source baseline.

Run from the repository root:

  python3 dmw/tools/check_public_api_inventory.py --repo . \
      --manifest dmw/tools/public_api_headers.sha256 --source-ref HEAD

The dependency-free check verifies the exact header set and reviewed source
digests. Review changes against the formal DMW design in Notion Appendix A
before updating the manifest. This is a source-drift guard, not a C++ semantic
comparison or a substitute for the design-to-code API audit.
"""

from __future__ import annotations

import argparse
import hashlib
import re
import subprocess
import sys
from pathlib import Path


ENTRY = re.compile(r"^([\w/]+\.hpp)\s+([0-9a-f]{64})$")


def git(repo: Path, *args: str) -> str:
    return subprocess.check_output(["git", "-C", str(repo), *args], text=True)


def manifest(content: str) -> dict[str, str]:
    entries: dict[str, str] = {}
    for line in content.splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        match = ENTRY.fullmatch(line)
        if match is None:
            raise ValueError(f"invalid manifest entry: {line}")
        path, digest = match.groups()
        if path in entries:
            raise ValueError(f"manifest lists {path} more than once")
        entries[path] = digest
    if not entries:
        raise ValueError("public header manifest is empty")
    return entries


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=Path("."))
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--source-ref", required=True)
    args = parser.parse_args()

    repo = args.repo.resolve()
    try:
        expected_digests = manifest(args.manifest.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        print(f"DMW public API inventory check failed: {error}", file=sys.stderr)
        return 1
    headers = sorted(
        path.removeprefix("dmw/include/dmw/")
        for path in git(repo, "ls-tree", "-r", "--name-only", args.source_ref, "dmw/include/dmw").splitlines()
        if path.endswith(".hpp")
    )

    errors: list[str] = []
    errors.extend(
        f"public header manifest lacks header: {path}"
        for path in sorted(set(headers) - set(expected_digests))
    )
    errors.extend(
        f"public header manifest references absent header: {path}"
        for path in sorted(set(expected_digests) - set(headers))
    )

    for path in headers:
        source = git(repo, "show", f"{args.source_ref}:dmw/include/dmw/{path}")
        # ``git show`` preserves the source bytes but command substitution is
        # commonly used to generate manifests and strips trailing newlines.
        # Header declarations are unaffected by final line terminators, so
        # normalize only those terminators before hashing.
        actual_digest = hashlib.sha256(source.rstrip("\n").encode()).hexdigest()
        if path in expected_digests and actual_digest != expected_digests[path]:
            errors.append(
                f"{path}: header digest differs from the reviewed source "
                f"({expected_digests[path]} != {actual_digest})"
            )

    if errors:
        print("DMW public API inventory check failed:", file=sys.stderr)
        print(*errors, sep="\n", file=sys.stderr)
        return 1
    print(f"DMW public API inventory check passed for {args.source_ref} ({len(headers)} headers).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
