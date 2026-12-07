"""Service correlation before RequestId registration and bounded staging."""
from __future__ import annotations

import logging
from dataclasses import dataclass
from typing import Any

from . import _dclpy as _native
from ._entity import Entity
from ._tracking import _Tombstones, _TrackedMap, _capture_candidates
from ._time import _timeout
from .exceptions import (
    ContextShutdownError,
    EntityClosedError,
    InterruptedError,
    InvalidStateError,
    ResourceExhaustedError,
)
from .qos import QoSProfile, _profile, qos_profile_services_default

_LOGGER = logging.getLogger(__name__)


@dataclass
class _EarlyResponse:
    response: Any
    candidates: Any
    storage: Any


class Client(Entity):
    _dispatch_kind = "client"

    def __init__(self, node: Any, service_type: type, service_name: str,
                 qos_profile: QoSProfile | int = qos_profile_services_default) -> None:
        node._check_open()
        self.service_type = service_type
        self.service_name = service_name
        binding = node.context._bindings.service(service_type)
        native = _native._Client(node._native, binding, service_name, _profile(qos_profile)._to_native())
        super().__init__(node, native)
        self._pending: dict[Any, int] = {}
        self._early: dict[Any, _EarlyResponse] = _TrackedMap(
            self.context, "early_responses", self.context._resource_policy.max_early_responses)
        self._tombstones = _Tombstones(self.context)
        self._unreconciled: set[int] = set()
        node._add_entity(self)

    def call_async(self, request: Any, *, operation_timeout_sec: float | None = None) -> Any:
        deadline = _native._OperationDeadline(_timeout(operation_timeout_sec))
        self._check_open()
        owner = self._owner
        if owner is None:
            raise InvalidStateError("call_async requires an attached executor")
        with owner._lock:
            owner._check_outbound_admission(self)
            self._tombstones.prune()
            snapshot = None
            try:
                snapshot = self.context._bindings.snapshot(self.service_type.Request, request)
                return owner._submit_request(self, snapshot, deadline)
            finally:
                snapshot = None

    def service_is_ready(self) -> bool:
        self._check_open()
        return self._native.service_is_ready()

    def wait_for_service(self, timeout_sec: float | None = None) -> bool:
        timeout_sec = _timeout(timeout_sec)
        self._check_open()
        if timeout_sec != 0:
            self.context._reject_blocking_owner_wait()
        try:
            return self._native.wait_for_service(timeout_sec)
        except InterruptedError as error:
            cause = self._cause
            if cause is not None:
                raise cause from error
            if not self.context.ok():
                raise ContextShutdownError("Context shut down during availability wait") from error
            raise EntityClosedError("Client closed during availability wait") from error

    def _tombstone(self, request_id: Any, operation: Any = None) -> None:
        self._tombstones.remember(request_id, None if operation is None else operation.tombstone_storage)
        if operation is not None:
            operation.tombstone_storage = None

    def _retire_candidate(self, operation_id: int) -> None:
        self._unreconciled.discard(operation_id)
        for request_id, early in tuple(self._early.items()):
            if operation_id not in early.candidates:
                continue
            early.candidates.discard(operation_id)
            if not early.candidates:
                self._early.pop(request_id)

    def _send_committed(self, operation_id: int, operation: Any, completion: Any) -> bool:
        request_id = completion.request_id
        try:
            completion.check()
        except BaseException as error:
            operation.future._try_set_exception(error)
            self._retire_candidate(operation_id)
            return False
        if completion.skipped or request_id is None:
            self._retire_candidate(operation_id)
            return False
        if self._closing:
            operation.future._try_set_exception(self._cause)
        operation.request_id = request_id
        early = self._early.pop(request_id, None)
        if operation.future.done() or self._closing:
            self._tombstone(request_id, operation)
            keep = False
        elif early is not None:
            self._tombstone(request_id, operation)
            operation.future._try_set_result(early.response)
            keep = False
        else:
            self._pending[request_id] = operation_id
            keep = True
        self._retire_candidate(operation_id)
        return keep

    def _response_loan(self) -> Any:
        with self._owner._lock:
            for operation in self._owner._operations.values():
                if operation.entity is self and operation.native_work is not None:
                    loan = operation.native_work.response_storage.try_loan()
                    if loan is not None:
                        return loan
        # Early responses may retain every original loan. A bounded temporary
        # scratch still drains foreign/duplicate samples on this shared DDS
        # response topic; it never acquires a second operation or ticket.
        return self._native.response_storage().try_loan()

    def _take_response(self, pin: Any) -> None:
        try:
            storage = self._response_loan()
            received = self._native.receive(pin, storage)
        except (ContextShutdownError, EntityClosedError, InterruptedError):
            if self._closing or not self.context.ok():
                return
            raise
        except ResourceExhaustedError as cause:
            self._request_close(cause)
            self._owner._cancel_entity_operations(self, cause)
            self._early.clear()
            return
        if received is None:
            return
        request_id, response = received
        if self._tombstones.contains_active(request_id):
            return
        operation_id = self._pending.pop(request_id, None)
        if operation_id is not None:
            operation = self._owner._operations[operation_id]
            self._tombstone(request_id, operation)
            self._owner._complete_request(operation_id, response)
            return
        if request_id in self._early:
            return
        try:
            candidates = _capture_candidates(self)
        except ResourceExhaustedError as cause:
            self.context._resource_denied("early_responses")
            self._request_close(cause)
            self._owner._cancel_entity_operations(self, cause)
            self._early.clear()
            return
        if not candidates:
            _LOGGER.debug("Dropping unknown service response with no unreconciled native send")
            return
        self._early[request_id] = _EarlyResponse(response, candidates, storage)

    def _cancel_operation(self, operation_id: int, operation: Any) -> None:
        operation.native_work.cancel()
        request_id = operation.request_id
        if request_id is not None:
            self._pending.pop(request_id, None)
            self._early.pop(request_id, None)
            self._tombstone(request_id, operation)
        self._retire_candidate(operation_id)

    def _retire_bindings(self) -> None:
        self._pending.clear()
        self._early.clear()
        self._tombstones.clear()
        self._unreconciled.clear()
        super()._retire_bindings()
