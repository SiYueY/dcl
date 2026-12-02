"""Deterministic text and JSON/NDJSON output formatting per DCL Tool §6 & §8."""
from __future__ import annotations

import json
import sys
from typing import Any


def emit_result(
    data: Any,
    *,
    output_format: str,
    text_renderer: Any = None,
    stream: Any = None,
) -> None:
    out = stream if stream is not None else sys.stdout
    if output_format == "json":
        out.write(json.dumps(data, sort_keys=True, ensure_ascii=False) + "\n")
    elif text_renderer is not None:
        rendered = text_renderer(data)
        if rendered and not rendered.endswith("\n"):
            rendered += "\n"
        out.write(rendered)
    else:
        out.write(_default_text(data))
    out.flush()


def emit_ndjson(record: dict[str, Any], *, stream: Any = None) -> None:
    out = stream if stream is not None else sys.stdout
    out.write(json.dumps(record, sort_keys=True, ensure_ascii=False) + "\n")
    out.flush()


def _default_text(data: Any, indent: int = 0) -> str:
    pad = "  " * indent
    if isinstance(data, dict):
        lines = []
        for k, v in data.items():
            if isinstance(v, (dict, list)):
                lines.append(f"{pad}{k}:")
                lines.append(_default_text(v, indent + 1).rstrip("\n"))
            else:
                lines.append(f"{pad}{k}: {v}")
        return "\n".join(lines) + "\n"
    if isinstance(data, list):
        if not data:
            return f"{pad}(none)\n"
        lines = []
        for item in data:
            if isinstance(item, (dict, list)):
                lines.append(f"{pad}-")
                lines.append(_default_text(item, indent + 1).rstrip("\n"))
            else:
                lines.append(f"{pad}- {item}")
        return "\n".join(lines) + "\n"
    return f"{pad}{data}\n"
