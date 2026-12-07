"""Owner-side request records with captured per-entity limits and counters."""
from collections import OrderedDict
import threading
from time import monotonic

from .exceptions import ResourceExhaustedError


class _TrackedMap(dict):
    def __init__(self, context, kind, limit):
        super().__init__()
        self.context, self.kind, self.limit = context, kind, limit
        self._lock = threading.RLock()

    def __setitem__(self, key, value):
        with self._lock:
            fresh = key not in self
            if fresh and len(self) >= self.limit:
                self.context._resource_denied(self.kind)
                raise ResourceExhaustedError(f"{self.kind} capacity exhausted")
            super().__setitem__(key, value)
            if fresh:
                self.context._resource_acquired(self.kind)

    def pop(self, key, default=None):
        with self._lock:
            if key not in self:
                return default
            value = super().pop(key)
            self.context._resource_released(self.kind)
            return value

    def clear(self):
        with self._lock:
            count = len(self)
            super().clear()
            for _ in range(count):
                self.context._resource_released(self.kind)


class _Tombstones:
    def __init__(self, context):
        policy = context._resource_policy
        self.context = context
        self.limit, self.ttl = policy.max_tombstones, policy.tombstone_ttl_sec
        self._entries = OrderedDict()

    def __len__(self):
        return len(self._entries)

    def _pop(self):
        self._entries.popitem(last=False)
        self.context._resource_released("tombstones")

    def _prune(self, now):
        while self._entries and next(iter(self._entries.values())) <= now:
            self._pop()

    def remember(self, request_id):
        now = monotonic()
        self._prune(now)
        if request_id in self._entries:
            return
        if len(self._entries) == self.limit:
            self._pop()
            self.context._resource_denied("tombstones", drop=True)
        self._entries[request_id] = now + self.ttl
        self.context._resource_acquired("tombstones")

    def contains_active(self, request_id):
        self._prune(monotonic())
        return request_id in self._entries

    def clear(self):
        while self._entries:
            self._pop()
