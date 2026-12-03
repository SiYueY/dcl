"""Canonical submodule re-exporting SingleThreadedExecutor (matches executor.pyi)."""
from .executors import ExecutorState, SingleThreadedExecutor

__all__ = ["SingleThreadedExecutor", "ExecutorState"]
