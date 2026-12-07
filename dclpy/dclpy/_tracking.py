"""Owner-side request records with captured per-entity limits and counters."""
from collections import OrderedDict
import threading
from time import monotonic

from .exceptions import ResourceExhaustedError
from . import _dclpy as _native


class _TrackedMap(dict):
    def __init__(self, context, kind, limit):
        super().__init__()
        self.context, self.kind, self.limit = context, kind, limit
        self._lock = threading.RLock()
        self._storage = {}

    def __setitem__(self, key, value):
        with self._lock:
            if key in self:
                super().__setitem__(key, value)
                return
            if len(self) >= self.limit:
                self.context._resource_denied(self.kind)
                raise ResourceExhaustedError(f"{self.kind} capacity exhausted")
            # Count the pre-admission reservation before allocation/publication.
            self.context._resource_acquired(self.kind)
            storage = None
            try:
                if self.kind == "goal_records":
                    try:
                        storage = self.context._sample_budget.reserve_goal_record()
                    except ResourceExhaustedError:
                        self.context._resource_denied(self.kind)
                        raise
                    self._storage[key] = storage
                super().__setitem__(key, value)
            except BaseException:
                self._storage.pop(key, None)
                self.context._resource_released(self.kind)
                raise
            finally:
                storage = None

    def pop(self, key, default=None):
        with self._lock:
            if key not in self:
                return default
            self.context._resource_released(self.kind)
            value = super().pop(key)
            self._storage.pop(key, None)
            return value

    def clear(self):
        with self._lock:
            self.context._resource_released(self.kind, len(self))
            super().clear()
            self._storage.clear()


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


def _capture_candidates(entity, kind=None):
    owner = entity._owner
    with owner._lock:
        def eligible(identifier):
            operation = owner._operations[identifier]
            return kind is None or operation.future._action_operation == kind

        if not any(eligible(identifier) and owner._operations[identifier].native_work.send_started
                   for identifier in entity._unreconciled):
            return None
        if len(entity._early) >= min(entity.context._resource_policy.max_early_responses,
                                     len(entity._unreconciled)):
            raise ResourceExhaustedError("Early response staging capacity exhausted")
        # Freeze the admission watermark/count, then allocate outside this
        # owner domain. IDs are monotonic: later sends cannot join this entry.
        watermark = owner._next_operation
        capacity = sum(eligible(identifier) for identifier in entity._unreconciled)
    candidates = _native._EarlyResponseStorage(entity.context._sample_budget, capacity)
    with owner._lock:
        for identifier in entity._unreconciled:
            if (identifier < watermark and eligible(identifier) and
                    owner._operations[identifier].native_work.send_started):
                candidates.append(identifier)
    return candidates
