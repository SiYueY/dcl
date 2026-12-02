"""Centralized exit-code mapping and diagnostic formatting per DCL Tool §7."""
from __future__ import annotations

import json
import sys
import traceback
from dataclasses import dataclass
from typing import Any

from dclpy.exceptions import (
    BusyError,
    ContextShutdownError,
    DclpyError,
    DclpyTimeoutError,
    EntityClosedError,
    ExecutorStoppedError,
    IncompatibleQosError,
    InterruptedError as DclpyInterruptedError,
    InvalidArgumentError,
    InvalidNameError,
    InvalidStateError,
    MiddlewareError,
    NotFoundError,
    ProtocolFaultError,
    ResourceExhaustedError,
    TypeMismatchError,
    UnsupportedError,
)

EXIT_OK = 0
EXIT_USAGE = 2
EXIT_NOT_FOUND = 3
EXIT_TIMEOUT = 4
EXIT_MISMATCH = 5
EXIT_RUNTIME = 6
EXIT_INTERRUPTED = 7
EXIT_UNSUPPORTED = 8


@dataclass
class ToolFailure(Exception):
    exit_code: int
    category: str
    operation: str
    target: str
    diagnostic: str

    def __str__(self) -> str:
        return self.diagnostic


def classify_exception(
    exc: BaseException,
    *,
    operation: str,
    target: str,
    interrupted: bool = False,
) -> ToolFailure:
    if isinstance(exc, ToolFailure):
        return exc
    if interrupted or isinstance(exc, (KeyboardInterrupt, DclpyInterruptedError)):
        return ToolFailure(
            exit_code=EXIT_INTERRUPTED,
            category="Interrupted",
            operation=operation,
            target=target,
            diagnostic=str(exc) or "Interrupted by user",
        )
    if isinstance(exc, (InvalidArgumentError, InvalidNameError, ValueError, TypeError)):
        return ToolFailure(
            exit_code=EXIT_USAGE,
            category=type(exc).__name__,
            operation=operation,
            target=target,
            diagnostic=str(exc),
        )
    if isinstance(exc, (NotFoundError, KeyError, FileNotFoundError)):
        return ToolFailure(
            exit_code=EXIT_NOT_FOUND,
            category=type(exc).__name__,
            operation=operation,
            target=target,
            diagnostic=str(exc),
        )
    if isinstance(exc, (DclpyTimeoutError, TimeoutError)):
        return ToolFailure(
            exit_code=EXIT_TIMEOUT,
            category="Timeout",
            operation=operation,
            target=target,
            diagnostic=str(exc),
        )
    if isinstance(exc, (TypeMismatchError, IncompatibleQosError)):
        return ToolFailure(
            exit_code=EXIT_MISMATCH,
            category=type(exc).__name__,
            operation=operation,
            target=target,
            diagnostic=str(exc),
        )
    if isinstance(exc, UnsupportedError):
        return ToolFailure(
            exit_code=EXIT_UNSUPPORTED,
            category="Unsupported",
            operation=operation,
            target=target,
            diagnostic=str(exc),
        )
    if isinstance(
        exc,
        (
            ContextShutdownError,
            ExecutorStoppedError,
            EntityClosedError,
            InvalidStateError,
            BusyError,
            ResourceExhaustedError,
            MiddlewareError,
            ProtocolFaultError,
            DclpyError,
            OSError,
        ),
    ):
        return ToolFailure(
            exit_code=EXIT_RUNTIME,
            category=type(exc).__name__,
            operation=operation,
            target=target,
            diagnostic=str(exc),
        )
    return ToolFailure(
        exit_code=EXIT_RUNTIME,
        category=type(exc).__name__,
        operation=operation,
        target=target,
        diagnostic=str(exc),
    )


def emit_error(
    failure: ToolFailure,
    *,
    output_format: str = "text",
    debug: bool = False,
    exc: BaseException | None = None,
    stream: Any = None,
) -> None:
    err = stream if stream is not None else sys.stderr
    if output_format == "json":
        payload = {
            "error": {
                "operation": failure.operation,
                "target": failure.target,
                "category": failure.category,
                "diagnostic": failure.diagnostic,
                "exit_code": failure.exit_code,
            }
        }
        err.write(json.dumps(payload, sort_keys=True) + "\n")
    else:
        err.write(
            f"error [{failure.category}] operation={failure.operation} "
            f"target={failure.target}: {failure.diagnostic}\n"
        )
    if debug and exc is not None:
        traceback.print_exception(type(exc), exc, exc.__traceback__, file=err)
    err.flush()
