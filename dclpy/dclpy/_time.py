"""Shared validation for public relative steady timeouts."""
from __future__ import annotations

import math

from .exceptions import InvalidArgumentError

_NANOSECONDS = 1_000_000_000
_MAX_NANOSECONDS = (1 << 63) - 1


def _timeout(value: float | None) -> float | None:
    if value is None:
        return None
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise InvalidArgumentError("Timeout must be None or finite nonnegative seconds")
    try:
        seconds = float(value)
        nanoseconds = math.ceil(seconds * _NANOSECONDS)
    except (OverflowError, ValueError) as error:
        raise InvalidArgumentError("Timeout exceeds the nanosecond range") from error
    if seconds < 0 or nanoseconds > _MAX_NANOSECONDS:
        raise InvalidArgumentError("Timeout must be nonnegative and fit integer nanoseconds")
    return nanoseconds / _NANOSECONDS
