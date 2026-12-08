"""Action client primitives backed by DMW aggregate Action endpoints."""
from __future__ import annotations

import inspect
import logging
import time
import uuid
from dataclasses import dataclass
from enum import Enum
from typing import Any, Generic, NoReturn, TypeVar

from . import _dclpy as _native
from ._entity import Entity
from ._tracking import _Tombstones, _TrackedMap, _capture_candidates
from ._protocols import CancelGoalResponse, GetResultResponse
from ._time import _timeout
from .exceptions import (
    ContextShutdownError,
    EntityClosedError,
    InterruptedError,
    InvalidArgumentError,
    InvalidStateError,
    ResourceExhaustedError,
    ProtocolFaultError,
)
from .future import Future

_LOGGER = logging.getLogger(__name__)
_G = TypeVar("_G")
_R = TypeVar("_R")
_F = TypeVar("_F")


class GoalResponse(Enum):
    REJECT = 1
    ACCEPT = 2


class CancelResponse(Enum):
    REJECT = 1
    ACCEPT = 2


@dataclass
class _EarlyActionResponse:
    response: Any
    kind: str
    candidates: Any
    storage: Any


class ClientGoalHandle(Generic[_R]):
    def __init__(self, _factory: NoReturn, /) -> None:
        raise TypeError("ClientGoalHandle is created by ActionClient")

    @classmethod
    def _create(cls, client: Any, identifier: uuid.UUID, accepted: bool = False,
                status: Any = _native.GoalState.UNKNOWN) -> ClientGoalHandle:
        handle = cls.__new__(cls)
        handle._client = client
        handle._identifier = identifier
        handle._accepted = accepted
        handle._status = status
        return handle

    @property
    def goal_id(self) -> bytes:
        return self._identifier.bytes

    @property
    def accepted(self) -> bool:
        return self._accepted

    @property
    def status(self) -> _native.GoalState:
        return self._status

    def get_result_async(self, *, operation_timeout_sec: float | None = None) -> Future[GetResultResponse[_R]]:
        return self._client._get_result_async(self._identifier, operation_timeout_sec)

    def cancel_goal_async(self, *, operation_timeout_sec: float | None = None) -> Future[CancelGoalResponse]:
        return self._client._cancel_goal_async(self._identifier, operation_timeout_sec)


class ActionClient(Entity):
    _dispatch_kind = "action_client"

    def __init__(self, node: Any, action_type: type, action_name: str) -> None:
        node._check_open()
        self.action_type, self.action_name = action_type, action_name
        self._native = _native._ActionClient(node._native, node.context._bindings, action_type, action_name)
        super().__init__(node, self._native)
        self._records: dict[uuid.UUID, ClientGoalHandle] = _TrackedMap(
            self.context, "goal_records", self.context._resource_policy.max_goal_records)
        self._pending: dict[Any, tuple[int, Any, str]] = {}
        self._early: dict[Any, _EarlyActionResponse] = _TrackedMap(
            self.context, "early_responses", self.context._resource_policy.max_early_responses)
        self._unreconciled: set[int] = set()
        self._tombstones = _Tombstones(self.context)
        self._feedback_callbacks: dict[uuid.UUID, Any] = {}
        self._max_goal_records = self.context._resource_policy.max_goal_records
        node._add_entity(self)

    @staticmethod
    def _uuid(value: Any) -> uuid.UUID:
        if value is None:
            return uuid.uuid4()
        if isinstance(value, bytes) and len(value) == 16:
            return uuid.UUID(bytes=bytes(value))
        raise InvalidArgumentError("goal_id must be 16 bytes")

    def _new_request(self, service: Any) -> Any:
        request = storage = None
        try:
            storage = self.context._sample_budget.reserve_sample()
            limit = storage.bytes
            request = service.Request()
            size = self.context._bindings.measure(service.Request, request)
            if size > limit:
                self.context._sample_budget.reserve_sample(size)  # Single-sample rejection before copying fields.
            storage.shrink(size)
            return request, storage, limit
        finally:
            request = storage = None

    def send_goal_async(self, goal: Any, feedback_callback: Any = None, goal_id: Any = None,
                        *, operation_timeout_sec: float | None = None) -> Any:
        deadline = _native._OperationDeadline(_timeout(operation_timeout_sec))
        self._check_open()
        if feedback_callback is not None and not callable(feedback_callback):
            raise TypeError("feedback_callback must be callable")
        identifier = self._uuid(goal_id)
        owner = self._owner
        if owner is None:
            raise InvalidStateError("send_goal_async requires an attached executor")
        # Public send may enter from another thread while the owner reconciles
        # native work. Reserve the record and submit in the same owner domain.
        with owner._lock:
            owner._check_outbound_admission(self)
            self._tombstones.prune()
            if identifier in self._records:
                raise InvalidArgumentError("goal_id is already tracked by this ActionClient")
            if len(self._records) >= self._max_goal_records:
                self.context._resource_denied("goal_records")
                raise ResourceExhaustedError("ActionClient goal record capacity exhausted")
            request = snapshot = handle = frozen = goal_value = None
            envelope_storage = goal_storage = goal_copy_storage = None
            try:
                handle = ClientGoalHandle._create(self, identifier)
                self._records[identifier] = handle
                if feedback_callback is not None:
                    self._feedback_callbacks[identifier] = feedback_callback
                # Capture mutable caller data once. The private materialized
                # value and field-assignment scratch each have their own lease.
                frozen = self.context._bindings.snapshot(self.action_type.Goal, goal)
                goal_bytes = frozen.measure()
                goal_value, goal_storage = frozen.materialize_owned()
                frozen = None
                request_type = self.action_type.Impl.SendGoalService.Request
                request, envelope_storage, limit = self._new_request(self.action_type.Impl.SendGoalService)
                default_goal_bytes = self.context._bindings.measure(self.action_type.Goal, request.goal)
                if default_goal_bytes > envelope_storage.bytes:
                    raise InvalidStateError("Provider Goal measurement exceeds its envelope")
                envelope_bytes = envelope_storage.bytes - default_goal_bytes + goal_bytes
                if envelope_bytes > limit:
                    self.context._sample_budget.reserve_sample(envelope_bytes)
                goal_copy_storage = self.context._sample_budget.reserve_sample(goal_bytes)
                request.goal_id.uuid = list(identifier.bytes)
                request.goal = goal_value
                goal_value = goal_storage = None
                snapshot = self.context._bindings.snapshot(request_type, request)
                # Destroy the temporary envelope before its two byte owners
                # retire and before the original native request is admitted.
                request = None
                envelope_storage = goal_copy_storage = None
                return owner._submit_action_request(self, snapshot, _native._ActionRequestKind.GOAL,
                                                    deadline, identifier)
            except BaseException:
                self._retire_goal(identifier)
                raise
            finally:
                request = snapshot = handle = frozen = goal_value = None
                envelope_storage = goal_storage = goal_copy_storage = None

    def server_is_ready(self) -> bool:
        self._check_open()
        return self._native.server_is_ready()

    def wait_for_server(self, timeout_sec: float | None = None) -> bool:
        timeout_sec = _timeout(timeout_sec)
        self._check_open()
        if timeout_sec != 0:
            self.context._reject_blocking_owner_wait()
        try:
            return self._native.wait_for_server(timeout_sec)
        except InterruptedError as error:
            if self._cause is not None:
                raise self._cause from error
            if not self.context.ok():
                raise ContextShutdownError("Context shut down during Action availability wait") from error
            raise EntityClosedError("ActionClient closed during availability wait") from error

    def _get_result_async(self, goal_id: uuid.UUID, operation_timeout_sec: float | None = None) -> Any:
        deadline = _native._OperationDeadline(_timeout(operation_timeout_sec))
        self._check_open()
        owner = self._owner
        if owner is None:
            raise InvalidStateError("get_result_async requires an attached executor")
        with owner._lock:
            owner._check_outbound_admission(self)
            self._tombstones.prune()
            request = snapshot = storage = None
            try:
                request, storage, _ = self._new_request(self.action_type.Impl.GetResultService)
                request.goal_id.uuid = list(goal_id.bytes)
                snapshot = self.context._bindings.snapshot(self.action_type.Impl.GetResultService.Request, request)
                request = storage = None
                return owner._submit_action_request(self, snapshot, _native._ActionRequestKind.RESULT,
                                                    deadline, goal_id)
            finally:
                request = snapshot = storage = None

    def _cancel_goal_async(self, goal_id: uuid.UUID, operation_timeout_sec: float | None = None) -> Any:
        deadline = _native._OperationDeadline(_timeout(operation_timeout_sec))
        self._check_open()
        owner = self._owner
        if owner is None:
            raise InvalidStateError("cancel_goal_async requires an attached executor")
        with owner._lock:
            owner._check_outbound_admission(self)
            self._tombstones.prune()
            request = snapshot = storage = None
            try:
                request, storage, _ = self._new_request(self.action_type.Impl.CancelGoalService)
                request.goal_info.goal_id.uuid = list(goal_id.bytes)
                snapshot = self.context._bindings.snapshot(self.action_type.Impl.CancelGoalService.Request, request)
                request = storage = None
                return owner._submit_action_request(self, snapshot, _native._ActionRequestKind.CANCEL,
                                                    deadline, goal_id)
            finally:
                request = snapshot = storage = None

    def _retire_candidate(self, operation_id: int) -> None:
        self._unreconciled.discard(operation_id)
        for request_id, early in tuple(self._early.items()):
            if operation_id not in early.candidates:
                continue
            early.candidates.discard(operation_id)
            if not early.candidates:
                self._early.pop(request_id)

    def _tombstone(self, request_id: Any, operation: Any = None) -> None:
        self._tombstones.remember(request_id, None if operation is None else operation.tombstone_storage)
        if operation is not None:
            operation.tombstone_storage = None

    def _send_committed(self, operation_id: int, operation: Any, completion: Any) -> bool:
        try:
            completion.check()
        except BaseException as error:
            operation.future._try_set_exception(error)
            self._retire_goal_future(operation.future)
            self._retire_candidate(operation_id)
            return False
        if completion.skipped or completion.request_id is None:
            self._retire_goal_future(operation.future)
            self._retire_candidate(operation_id)
            return False
        request_id = completion.request_id
        operation.request_id = request_id
        kind = { _native._JobKind.GOAL_REQUEST: "goal", _native._JobKind.CANCEL_REQUEST: "cancel",
                 _native._JobKind.RESULT_REQUEST: "result" }[completion.kind]
        early = self._early.pop(request_id, None)
        if operation.future.done() or self._closing:
            self._tombstone(request_id, operation)
            self._retire_goal_future(operation.future)
            self._retire_candidate(operation_id)
            return False
        if early is not None:
            if early.kind != kind:
                error = InvalidStateError("Action response kind does not match its request")
                operation.future._try_set_exception(error)
                self._retire_goal_future(operation.future)
                self._tombstone(request_id, operation)
                self._retire_candidate(operation_id)
                return False
            self._tombstone(request_id, operation)
            self._complete_response(operation_id, operation, kind, early.response)
            self._retire_candidate(operation_id)
            return False
        self._pending[request_id] = (operation_id, operation, kind)
        self._retire_candidate(operation_id)
        return True

    def _complete_response(self, operation_id: int, operation: Any, kind: str, response: Any) -> None:
        if kind == "goal":
            accepted = bool(response.accepted)
            handle = self._records.get(operation.future._action_goal_id)
            if handle is None:
                self._owner._fail_operation(
                    operation_id, InvalidStateError("Goal response has no client record"))
            else:
                handle._accepted = accepted
                if accepted and handle._status == _native.GoalState.UNKNOWN:
                    handle._status = _native.GoalState.ACCEPTED
                if not accepted:
                    handle._status = _native.GoalState.UNKNOWN
                if not accepted or self._terminal(handle.status):
                    self._retire_goal(handle._identifier)
                self._owner._complete_operation(operation_id, handle)
            return
        if kind == "result":
            try:
                state = _native.GoalState(response.status)
            except (AttributeError, TypeError, ValueError):
                state = _native.GoalState.UNKNOWN
            goal_id = getattr(operation.future, "_action_goal_id", None)
            handle = self._records.get(goal_id)
            if handle is not None and self._terminal(state):
                handle._status = state
                self._retire_goal(goal_id)
        self._owner._complete_operation(operation_id, response)

    def _response_loan(self, kind: str) -> Any:
        with self._owner._lock:
            for operation in self._owner._operations.values():
                if (operation.entity is self and operation.native_work is not None and
                        operation.future._action_operation == kind):
                    loan = operation.native_work.response_storage.try_loan()
                    if loan is not None:
                        return loan
        # Already-staged bodies can hold every original loan. Bound any
        # additional foreign/duplicate receive scratch without new operations.
        return self._native.response_storage(kind).try_loan()

    def _take_response(self, pin: Any, mask: int) -> None:
        for receiver, kind, bit in (
                (self._native.receive_goal_response, "goal", _native._ACTION_GOAL_RESPONSE),
                (self._native.receive_cancel_response, "cancel", _native._ACTION_CANCEL_RESPONSE),
                (self._native.receive_result_response, "result", _native._ACTION_RESULT_RESPONSE)):
            if not mask & bit:
                continue
            try:
                storage = self._response_loan(kind)
                received = receiver(pin, storage)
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
                continue
            request_id, response = received
            if self._tombstones.contains_active(request_id):
                continue
            pending = self._pending.pop(request_id, None)
            if pending is not None:
                self._tombstone(request_id, pending[1])
                if pending[2] != kind:
                    self._retire_goal_future(pending[1].future)
                    self._owner._fail_operation(
                        pending[0], InvalidStateError("Action response kind does not match its request"))
                    continue
                self._complete_response(pending[0], pending[1], kind, response)
                continue
            if request_id in self._early:
                continue
            try:
                candidates = _capture_candidates(self, kind)
            except ResourceExhaustedError as cause:
                self.context._resource_denied("early_responses")
                self._request_close(cause)
                self._owner._cancel_entity_operations(self, cause)
                self._early.clear()
                return
            if not candidates:
                _LOGGER.debug("Dropping unknown Action response with no unreconciled native send")
                continue
            self._early[request_id] = _EarlyActionResponse(response, kind, candidates, storage)

    @staticmethod
    def _goal_id(message: Any) -> uuid.UUID | None:
        try:
            value = bytes(message.uuid)
            return uuid.UUID(bytes=value) if len(value) == 16 else None
        except (AttributeError, TypeError, ValueError):
            return None

    @staticmethod
    def _terminal(status: Any) -> bool:
        return status in (_native.GoalState.SUCCEEDED, _native.GoalState.CANCELED,
                          _native.GoalState.ABORTED)

    def _receive_topic(self, reader: Any, pin: Any, discard_on_fallback: bool = False) -> Any:
        try:
            return reader(pin)
        except (ContextShutdownError, EntityClosedError, InterruptedError):
            if self._closing or not self.context.ok():
                return None
            raise
        except ResourceExhaustedError as cause:
            # A synchronous Status application (or explicit Feedback discard)
            # may borrow an original response byte slot. No user coroutine may
            # retain that loan and block the RPC whose response it guarantees.
            owner = self._owner
            with owner._lock:
                for operation in owner._operations.values():
                    if operation.entity is self and operation.native_work is not None:
                        scratch = operation.native_work.response_storage.try_loan()
                        if scratch is not None:
                            return reader(pin, scratch, discard_on_fallback)
            self._request_close(cause)
            owner._cancel_entity_operations(self, cause)
            self._early.clear()
            return None

    def _take_ready(self, pin: Any, executor: Any, mask: int) -> None:
        # Take one item from each aggregate sub-channel. Coroutine feedback
        # keeps a WorkLease until its owner-loop task has completed.
        self._take_response(pin, mask)
        if self._closing:
            return
        received = feedback = status = storage = result = None
        try:
            received = self._receive_topic(self._native.receive_feedback, pin, True) if mask & _native._ACTION_FEEDBACK else None
            if received is not None:
                feedback, _, storage = received
                identifier = self._goal_id(feedback.goal_id)
                callback = None if identifier is None else self._feedback_callbacks.get(identifier)
                if callback is not None:
                    result = callback(feedback)
                    if inspect.isawaitable(result):
                        executor._schedule_action_feedback(self, result, storage)
            received = feedback = storage = result = None
            if self._closing:
                return
            received = self._receive_topic(self._native.receive_status, pin) if mask & _native._ACTION_STATUS else None
            if received is None:
                return
            status, _, storage = received
            for entry in status.status_list:
                identifier = self._goal_id(entry.goal_info.goal_id)
                handle = None if identifier is None else self._records.get(identifier)
                if handle is None:
                    continue
                try:
                    state = _native.GoalState(entry.status)
                except (TypeError, ValueError):
                    continue
                if not (self._terminal(handle.status) and not self._terminal(state)):
                    handle._status = state
                if handle.accepted and self._terminal(handle.status):
                    self._retire_goal(identifier)
        finally:
            received = feedback = status = storage = result = None

    def _cancel_operation(self, operation_id: int, operation: Any) -> None:
        operation.native_work.cancel()
        request_id = getattr(operation, "request_id", None)
        if request_id is not None:
            self._pending.pop(request_id, None)
            self._early.pop(request_id, None)
            self._tombstone(request_id, operation)
        self._retire_goal_future(operation.future)
        self._retire_candidate(operation_id)

    def _retire_goal_future(self, future: Any) -> None:
        if getattr(future, "_action_operation", None) != "goal":
            return
        identifier = getattr(future, "_action_goal_id", None)
        if identifier is not None:
            self._retire_goal(identifier)

    def _retire_goal(self, identifier: uuid.UUID) -> None:
        self._feedback_callbacks.pop(identifier, None)
        self._records.pop(identifier, None)

    def _retire_bindings(self) -> None:
        self._records.clear(); self._pending.clear(); self._early.clear(); self._unreconciled.clear(); self._tombstones.clear()
        self._feedback_callbacks.clear()
        super()._retire_bindings()


class ServerGoalHandle(Generic[_G, _R, _F]):
    def __init__(self, _factory: NoReturn, /) -> None:
        raise TypeError("ServerGoalHandle is created by ActionServer")

    @classmethod
    def _create(cls, server: Any, identifier: uuid.UUID, request: Any) -> ServerGoalHandle:
        handle = cls.__new__(cls)
        handle._server = server
        handle._identifier = identifier
        handle._request = request
        handle._status = _native.GoalState.ACCEPTED
        handle._execution_storage = None
        return handle

    @property
    def request(self) -> _G:
        return self._request

    @property
    def goal_id(self) -> bytes:
        return self._identifier.bytes

    @property
    def _is_active(self) -> bool:
        return self._status in (_native.GoalState.ACCEPTED, _native.GoalState.EXECUTING,
                                _native.GoalState.CANCELING)

    @property
    def is_cancel_requested(self) -> bool:
        return self._status == _native.GoalState.CANCELING

    def execute(self) -> None:
        self._server._check_open()
        self._server._execute(self)

    def _finish(self, event: Any, result: Any) -> None:
        self._server._check_open()
        if not isinstance(result, self._server.action_type.Result):
            raise TypeError("result has the wrong generated Action type")
        self._server._terminal(self, event, result)

    def succeed(self, result: _R) -> None:
        self._finish(_native._GoalEvent.SUCCEED, result)

    def abort(self, result: _R) -> None:
        self._finish(_native._GoalEvent.ABORT, result)

    def canceled(self, result: _R) -> None:
        self._finish(_native._GoalEvent.CANCELED, result)

    def publish_feedback(self, feedback: _F) -> None:
        self._server._check_open()
        self._server._publish_feedback(self, feedback)


class ActionServer(Entity):
    _dispatch_kind = "action_server"

    def __init__(self, node: Any, action_type: type, action_name: str, execute_callback: Any, *,
                 goal_callback: Any = None, cancel_callback: Any = None,
                 result_timeout_sec: float = 10.0) -> None:
        if not callable(execute_callback):
            raise TypeError("execute_callback must be callable")
        if goal_callback is not None and not callable(goal_callback):
            raise TypeError("goal_callback must be callable")
        if cancel_callback is not None and not callable(cancel_callback):
            raise TypeError("cancel_callback must be callable")
        if type(result_timeout_sec) not in (int, float) or result_timeout_sec < 0:
            raise InvalidArgumentError("result_timeout_sec must be non-negative")
        node._check_open()
        node.context._bindings.validate_action(action_type)
        self._validate_control_envelopes(node.context, action_type)
        self.action_type, self.action_name = action_type, action_name
        self._native = _native._ActionServer(
            node._native, node.context._bindings, action_type, action_name,
            int(result_timeout_sec * 1_000_000_000), node.context._resource_policy.max_goal_records)
        super().__init__(node, self._native)
        self._max_goal_records = node.context._resource_policy.max_goal_records
        self._execute_callback = execute_callback
        self._goal_callback = goal_callback or (lambda goal: GoalResponse.ACCEPT)
        self._cancel_callback = cancel_callback or (lambda handle: CancelResponse.REJECT)
        self._lane_busy = False
        self._cancel_slot = None
        self._suppressed_requests = 0
        self._request_cursor = 0
        self._protocol: dict[int, tuple[str, Any]] = {}
        self._goals: dict[uuid.UUID, ServerGoalHandle] = {}
        self._goal_storage: dict[uuid.UUID, Any] = {}
        self._results: dict[uuid.UUID, Any] = {}
        self._pending_results: dict[Any, tuple[uuid.UUID, Any]] = {}
        # Status has one bounded protocol slot.  A revision that changes
        # during delivery is folded into the next immutable status snapshot.
        self._status_revision = 0
        self._status_inflight_ticket: int | None = None
        self._status_inflight_revision = 0
        self._status_retry_capacity = False
        self._status_work_pin = None
        measure = node.context._bindings.measure
        res_resp_type = action_type.Impl.GetResultService.Response
        default_res_resp = res_resp_type()
        self._default_result_response_bytes = measure(res_resp_type, default_res_resp)
        self._default_result_bytes = measure(action_type.Result, default_res_resp.result)
        default_res_resp = None
        node._add_entity(self)

    @staticmethod
    def _validate_control_envelopes(context: Any, action_type: type) -> None:
        from action_msgs_dclpy.msg import GoalStatus

        policy = context._resource_policy
        measure = context._bindings.measure
        cancel_type = action_type.Impl.CancelGoalService.Response
        status_type = action_type.Impl.GoalStatusMessage
        cancel, status = cancel_type(), status_type()
        cancel_base, status_base = measure(cancel_type, cancel), measure(status_type, status)
        item = GoalStatus()
        cancel.goals_canceling = [item.goal_info]
        status.status_list = [item]
        envelopes = (
            cancel_base + (measure(cancel_type, cancel) - cancel_base) * policy.max_goal_records,
            status_base + (measure(status_type, status) - status_base) * policy.max_goal_records,
        )
        if max(envelopes) > policy.max_control_sample_bytes:
            raise InvalidArgumentError("max_goal_records exceeds the Cancel/Status control envelope limit")

    @staticmethod
    def _uuid_from_goal(message: Any) -> uuid.UUID | None:
        try:
            value = bytes(message.uuid)
            return uuid.UUID(bytes=value) if len(value) == 16 else None
        except (AttributeError, TypeError, ValueError):
            return None

    @staticmethod
    def _native_goal_id(identifier: uuid.UUID) -> Any:
        value = _native._GoalId()
        value.data = list(identifier.bytes)
        return value

    def _attach_cancel_slot(self, executor: Any, record: Any) -> None:
        executor._ensure_route()
        completion = _native._Completion()
        completion.attachment_generation = record.generation
        completion.entity_id = self._native.entity_id
        self._cancel_slot = _native._CancelResponseSlot(executor._dispatcher, executor._port,
                                                       completion, self._native)

    def _detach_cancel_slot(self) -> None:
        if self._cancel_slot is not None:
            self._cancel_slot.release()
            self._cancel_slot = None

    def _apply_interest(self, executor: Any, token: int) -> None:
        mask = (_native._ACTION_GOAL_REQUEST | _native._ACTION_CANCEL_REQUEST |
                _native._ACTION_RESULT_REQUEST | _native._ACTION_GOAL_EXPIRED)
        executor._wait_set.set_interest(token, mask & ~self._suppressed_requests)

    def _refresh_interest(self) -> None:
        if not self._suppressed_requests or not self._execution_allowed():
            return
        owner = self._owner
        record = owner._records.get(self)
        if record is None:
            return
        completion = _native._Completion()
        completion.entity_id = self._native.entity_id
        completion.attachment_generation = record.generation
        before = self._suppressed_requests
        for bit, kind in (
            (_native._ACTION_GOAL_REQUEST, _native._JobKind.GOAL_RESPONSE),
            (_native._ACTION_RESULT_REQUEST, _native._JobKind.RESULT_RESPONSE),
        ):
            if self._suppressed_requests & bit:
                completion.kind = kind
                try:
                    if owner._dispatcher.action_receive_available(owner._port, completion, self._native):
                        self._suppressed_requests &= ~bit
                except (ContextShutdownError, EntityClosedError, InterruptedError):
                    if not self._execution_allowed():
                        return
                    raise
        if before != self._suppressed_requests and record.registration is not None:
            self._apply_interest(owner, record.registration)

    def _begin_lane(self, executor: Any) -> None:
        if self._lane_busy:
            raise InvalidStateError("ActionServer ProtocolLane is already busy")
        self._lane_busy = True
        executor._suspend_registration(self)

    def _finish_lane(self, executor: Any) -> None:
        self._lane_busy = False
        executor._restore_registration(self)

    def _new_work(self, executor: Any, kind: Any) -> Any:
        executor._ensure_route()
        completion = _native._Completion()
        record = executor._records.get(self)
        if record is None:
            raise InvalidStateError("ActionServer has no executor attachment")
        completion.attachment_generation = record.generation
        completion.entity_id = self._native.entity_id
        return _native._ActionServerRequestWork(executor._dispatcher, executor._port,
                                                completion, self._native, kind,
                                                self._cancel_slot if kind == _native._ActionServerRequestKind.CANCEL else None)

    def _take_ready(self, pin: Any, executor: Any, mask: int) -> None:
        if self._lane_busy:
            return
        self._begin_lane(executor)
        retained_lane = False
        try:
            expired = self._native.take_expired_goals()
            if expired:
                for native_id in expired:
                    identifier = uuid.UUID(bytes=bytes(native_id.data))
                    self._goals.pop(identifier, None)
                    self._results.pop(identifier, None)
                    self._goal_storage.pop(identifier, None)
                self._publish_status()
            requests = (
                (_native._ActionServerRequestKind.GOAL, _native._ACTION_GOAL_REQUEST),
                (_native._ActionServerRequestKind.CANCEL, _native._ACTION_CANCEL_REQUEST),
                (_native._ActionServerRequestKind.RESULT, _native._ACTION_RESULT_REQUEST),
            )
            for offset in range(3):
                index = (self._request_cursor + offset) % 3
                kind, bit = requests[index]
                if not mask & bit or self._suppressed_requests & bit:
                    continue
                try:
                    work = self._new_work(executor, kind)
                except ResourceExhaustedError:
                    if kind == _native._ActionServerRequestKind.CANCEL:
                        raise  # Dedicated capacity is already reserved; this is not queue backpressure.
                    self._suppressed_requests |= bit
                    continue
                try:
                    self._protocol[work.ticket] = ("discard", None)
                    request = work.receive(self._native, pin)
                    if request is None:
                        if work.was_taken:
                            return  # Oversized taken input discards through this original owner.
                        continue
                    self._request_cursor = (index + 1) % 3
                    if kind == _native._ActionServerRequestKind.GOAL:
                        self._take_goal(work, request)
                    elif kind == _native._ActionServerRequestKind.CANCEL:
                        self._take_cancel(work, request)
                    else:
                        if self._take_result(work, request, executor):
                            work = None
                    return
                finally:
                    request = None
                    if work is not None:
                        retained_lane = work.was_taken
                        if not retained_lane:
                            self._protocol.pop(work.ticket, None)
                        work.release()
                        work = None
            self._finish_lane(executor)
        except (ContextShutdownError, EntityClosedError, InterruptedError):
            if not retained_lane:
                self._finish_lane(executor)
            if self._execution_allowed():
                raise
        except BaseException:
            if not retained_lane:
                self._finish_lane(executor)
            raise

    def _new_goal_response(self) -> tuple[Any, Any]:
        response = storage = None
        try:
            storage = self.context._sample_budget.reserve_control_sample()
            limit = storage.bytes
            resp_type = self.action_type.Impl.SendGoalService.Response
            response = resp_type()
            size = self.context._bindings.measure(resp_type, response)
            if size > limit:
                self.context._sample_budget.reserve_control_sample(size)
            storage.shrink(size)
            return response, storage
        finally:
            response = storage = None

    def _take_goal(self, work: Any, request: Any) -> None:
        identifier = self._uuid_from_goal(request.goal_id)
        response = response_storage = fallback = fallback_storage = None
        handle = None
        resolve = None
        accepted = False
        # Keep a protocol owner for discard even if preparation raises.
        self._protocol[work.ticket] = ("discard", None)
        try:
            if (identifier is not None and identifier not in self._goals and
                    len(self._goals) < self._max_goal_records):
                handle = ServerGoalHandle._create(self, identifier, request.goal)
                handle._execution_storage = _native._ActionGoalStorage(
                    self._native, handle.request, self._native_goal_id(identifier),
                    self.context._resource_policy.total_io_tickets)
                fallback_storage = self.context._goal_storage_budget.reserve_scratch(
                    self._native.entity_id, self._default_result_response_bytes)
                fallback = self.action_type.Impl.GetResultService.Response()
                fallback.status = int(_native.GoalState.ABORTED)
                fallback.result = self.action_type.Result()
                handle._fallback_payload = _native._ActionResultPayload(self._native, fallback)
                fallback = fallback_storage = None
                handle._cleanup_pin = work.cleanup_pin()
                prepare = getattr(self._owner, "_prepare_action_execute", None)
                if prepare is not None:
                    resolve = prepare(self, handle, handle._cleanup_pin)
                else:
                    def resolve(success: bool) -> None:
                        try:
                            if success:
                                if self._execution_allowed():
                                    self._run_execute(handle)
                                else:
                                    self._finish_execute(handle, None, InterruptedError("Action owner is closing"),
                                                         cleanup_pin=handle._cleanup_pin)
                        finally:
                            handle._cleanup_pin.release()
                            handle._cleanup_pin = None
                            handle._fallback_payload = None
                            handle._execution_storage = None
                try:
                    accepted = self._goal_callback(request.goal) is GoalResponse.ACCEPT
                except BaseException as error:
                    _LOGGER.error("Action goal callback failed", exc_info=(type(error), error, error.__traceback__))
                    accepted = False
            response, response_storage = self._new_goal_response()
            response.accepted = accepted
            if not response.accepted:
                if resolve is not None:
                    resolve(False)
                    resolve = None
                work.respond(self._native, response)
                self._protocol[work.ticket] = ("reject", None)
                return
            now = time.time_ns()
            response.stamp.sec = now // 1_000_000_000
            response.stamp.nanosec = now % 1_000_000_000
            info = _native._GoalInfo()
            info.goal_id = self._native_goal_id(identifier)
            info.accepted_stamp_ns = now
            self._goals[identifier] = handle
            self._results[identifier] = handle._fallback_payload
            self._goal_storage[identifier] = handle._execution_storage
            self._protocol[work.ticket] = ("accept", (handle, resolve))
            work.accept(self._native, response, info, False)
        except ResourceExhaustedError:
            fallback = fallback_storage = None
            if resolve is not None:
                resolve(False)
            if handle is not None and self._goals.get(identifier) is handle:
                self._goals.pop(identifier, None)
                self._results.pop(identifier, None)
                self._goal_storage.pop(identifier, None)
            if resolve is None and handle is not None:
                handle._execution_storage = None
                handle._fallback_payload = None
            if response is None:
                try:
                    response, response_storage = self._new_goal_response()
                except BaseException:
                    response = response_storage = None
            if response is not None:
                response.accepted = False
                work.respond(self._native, response)
                self._protocol[work.ticket] = ("reject", None)
        except BaseException as error:
            fallback = fallback_storage = None
            if resolve is not None:
                resolve(False)
            elif handle is not None and getattr(handle, "_cleanup_pin", None) is not None:
                handle._cleanup_pin.release()
            if handle is not None and self._goals.get(identifier) is handle:
                self._goals.pop(identifier, None)
                self._results.pop(identifier, None)
                self._goal_storage.pop(identifier, None)
            if resolve is None and handle is not None:
                handle._execution_storage = None
                handle._fallback_payload = None
            self._protocol[work.ticket] = ("discard", None)
            _LOGGER.error("Action preparation failed", exc_info=(type(error), error, error.__traceback__))
            # The original work owns RequestId and ticket; its release sends
            # discard, whose completion retires this lane.
        finally:
            response = response_storage = fallback = fallback_storage = None

    def _execution_allowed(self) -> bool:
        from .executors import ExecutorState
        return (not self._closing and self.node.context.ok() and
                self._owner.state is ExecutorState.RUNNING)

    @staticmethod
    def _stamp_ns(stamp: Any) -> int:
        try:
            return int(stamp.sec) * 1_000_000_000 + int(stamp.nanosec)
        except AttributeError:
            return 0

    def _cancel_goal_info(self, info: Any, template: Any) -> Any:
        message = template.__class__()
        message.goal_id.uuid = list(info.goal_id.data)
        message.stamp.sec = info.accepted_stamp_ns // 1_000_000_000
        message.stamp.nanosec = info.accepted_stamp_ns % 1_000_000_000
        return message

    def _take_cancel(self, work: Any, request: Any) -> None:
        self._protocol[work.ticket] = ("cancel", None)
        response = self.action_type.Impl.CancelGoalService.Response()
        identifier = self._uuid_from_goal(request.goal_info.goal_id)
        stamp_ns = self._stamp_ns(request.goal_info.stamp)
        exact = identifier is not None and identifier.int != 0 and stamp_ns == 0
        if exact:
            try:
                state = self._native.goal_state(self._native_goal_id(identifier))
            except BaseException:
                response.return_code = response.ERROR_UNKNOWN_GOAL_ID
                self._respond_cancel(work, response, [])
                return
            if state not in (_native.GoalState.ACCEPTED, _native.GoalState.EXECUTING):
                response.return_code = response.ERROR_GOAL_TERMINATED
                self._respond_cancel(work, response, [])
                return
        native_id = self._native_goal_id(identifier) if identifier is not None else _native._GoalId()
        candidates = self._native.select_cancel_goals(native_id, stamp_ns)
        accepted: list[Any] = []
        try:
            for info in candidates:
                candidate_id = uuid.UUID(bytes=bytes(info.goal_id.data))
                handle = self._goals.get(candidate_id)
                if handle is not None and self._cancel_callback(handle) is CancelResponse.ACCEPT:
                    accepted.append((info, handle))
        except BaseException:
            accepted.clear()
        accepted = [(info, handle) for info, handle in accepted
                    if handle._status in (_native.GoalState.ACCEPTED, _native.GoalState.EXECUTING)]
        response.goals_canceling = [self._cancel_goal_info(info, request.goal_info) for info, _ in accepted]
        response.return_code = response.ERROR_NONE if accepted else response.ERROR_REJECTED
        self._respond_cancel(work, response, accepted)

    def _respond_cancel(self, work: Any, response: Any, accepted: list[Any]) -> None:
        try:
            # Freeze and charge the complete wire response before any FSM
            # transition. Both the response and its ticket already have owners.
            work.prepare_response(self._native, response)
            work.commit_cancel_prepared([info.goal_id for info, _ in accepted])
        except ProtocolFaultError as error:
            self._request_close(error)
            return
        except BaseException as error:
            _LOGGER.error("Cancel preparation failed", exc_info=(type(error), error, error.__traceback__))
            return
        for _, handle in accepted:
            handle._status = _native.GoalState.CANCELING
        work.send_prepared_response()
        if accepted:
            self._publish_status()

    def _respond_unknown_result(self, work: Any) -> None:
        response = storage = None
        try:
            storage = self.context._sample_budget.reserve_sample()
            limit = storage.bytes
            resp_type = self.action_type.Impl.GetResultService.Response
            response = resp_type()
            response.status = int(_native.GoalState.UNKNOWN)
            response.result = self.action_type.Result()
            size = self.context._bindings.measure(resp_type, response)
            if size > limit:
                self.context._sample_budget.reserve_sample(size)
            storage.shrink(size)
            work.respond(self._native, response)
        finally:
            response = storage = None

    def _take_result(self, work: Any, request: Any, executor: Any) -> bool:
        # Install the completion owner before association, response enqueue or
        # retaining a pending request. Terminal commit only replaces this
        # existing entry and must not allocate a new protocol-map slot.
        self._protocol[work.ticket] = ("result", None)
        identifier = self._uuid_from_goal(request.goal_id)
        if identifier is None:
            self._respond_unknown_result(work)
            self._protocol[work.ticket] = ("result", None)
            return False
        disposition = self._native.associate_result_request(
            work.request_id, self._native_goal_id(identifier))
        if disposition == _native._ResultRequestDisposition.PENDING:
            self._pending_results[work.request_id] = (identifier, work)
            self._protocol[work.ticket] = ("result_delivery", None)
            self._finish_lane(executor)
            return True
        payload = self._results.get(identifier)
        if disposition == _native._ResultRequestDisposition.UNKNOWN_GOAL or payload is None:
            self._respond_unknown_result(work)
        else:
            work.respond_payload(payload)
        self._protocol[work.ticket] = ("result", None)
        return False

    def _protocol_completion(self, ticket: int, completion: Any, executor: Any) -> None:
        operation = self._protocol.pop(ticket, None)
        if operation is None:
            raise InvalidStateError("ActionServer completion has no protocol owner")
        try:
            if operation[0] == "accept":
                handle, resolve = operation[1]
                try:
                    if completion.cleanup_failed:
                        raise ProtocolFaultError("Action accept could not prove safe cleanup")
                    completion.check()
                    if completion.skipped:
                        self._goals.pop(handle._identifier, None)
                        self._results.pop(handle._identifier, None)
                        self._goal_storage.pop(handle._identifier, None)
                        resolve(False)
                        return
                except ProtocolFaultError as error:
                    self._protocol[ticket] = operation
                    self._request_close(error)
                    raise
                except BaseException as error:
                    self._goals.pop(handle._identifier, None)
                    self._results.pop(handle._identifier, None)
                    self._goal_storage.pop(handle._identifier, None)
                    resolve(False)
                    _LOGGER.warning("Action accept failed before commit", exc_info=(type(error), error,
                                                                                    error.__traceback__))
                    return
                resolve(True)
                self._publish_status()
            else:
                if completion.cleanup_failed:
                    error = ProtocolFaultError("Action response could not prove safe cleanup")
                    self._protocol[ticket] = operation
                    self._request_close(error)
                    raise error
                try:
                    completion.check()
                except ProtocolFaultError as error:
                    self._protocol[ticket] = operation
                    self._request_close(error)
                    raise
        finally:
            # A retained GetResult request releases the protocol lane before
            # its response is available.  Its later delivery must still be
            # tracked for completion errors, but cannot unlock a newer
            # request that is using the lane.
            if operation[0] != "result_delivery":
                self._finish_lane(executor)

    def _execute(self, handle: ServerGoalHandle) -> None:
        self._assert_owner_thread()
        if self._goals.get(handle._identifier) is not handle:
            raise InvalidStateError("Goal does not belong to this ActionServer")
        transition = self._native.update_goal_state(
            self._native_goal_id(handle._identifier), _native._GoalEvent.EXECUTE)
        handle._status = transition.current

    def _execute_with_work(self, handle: ServerGoalHandle, pin: Any) -> None:
        transition = self._native.update_goal_state_with_work(
            pin, self._native_goal_id(handle._identifier), _native._GoalEvent.EXECUTE)
        handle._status = transition.current
        self._publish_status()

    def _run_execute(self, handle: ServerGoalHandle) -> None:
        self._assert_owner_thread()
        if not handle._is_active:
            return
        error = None
        result = None
        try:
            self._execute_with_work(handle, handle._cleanup_pin)
            result = self._execute_callback(handle)
            if inspect.isawaitable(result):
                if inspect.iscoroutine(result):
                    result.close()
                raise InvalidStateError("Coroutine action execution requires AsyncIOExecutor")
        except BaseException as failure:
            error = failure
        self._finish_execute(handle, result, error, cleanup_pin=handle._cleanup_pin)

    def _finish_execute(self, handle: ServerGoalHandle, result: Any | None,
                        error: BaseException | None, *, cleanup_pin: Any = None) -> None:
        self._assert_owner_thread()
        if not handle._is_active:
            return
        if handle._status == _native.GoalState.ACCEPTED:
            self._execute_with_work(handle, cleanup_pin)
        payload = handle._fallback_payload
        if error is None and result is not None:
            try:
                payload = self._result_payload(_native._GoalEvent.ABORT, result)
            except BaseException as failure:
                error = failure
        if error is not None:
            import asyncio
            if not isinstance(error, asyncio.CancelledError):
                _LOGGER.error("Action execute callback failed", exc_info=(type(error), error, error.__traceback__))
        try:
            self._terminal(handle, _native._GoalEvent.ABORT, result,
                           cleanup_pin=cleanup_pin, prepared_payload=payload)
        finally:
            # Log handlers may retain the failure traceback and this frame.
            # The result cache and accepted work owner retain native storage.
            payload = None
            cleanup_pin = None

    def _assert_owner_thread(self) -> None:
        if self._owner is None or not self._owner._in_owner_thread():
            raise InvalidStateError("Action goal mutation must run on its owner Executor")

    def abort_goal(self, handle: ServerGoalHandle, result: Any | None = None) -> None:
        self._terminal(handle, _native._GoalEvent.ABORT, result)

    def _terminal(self, handle: ServerGoalHandle, event: Any, result: Any | None,
                  *, cleanup_pin: Any = None, prepared_payload: Any = None) -> None:
        self._assert_owner_thread()
        if self._goals.get(handle._identifier) is not handle or not handle._is_active:
            raise InvalidStateError("Goal is not active on this ActionServer")
        storage = self._goal_storage[handle._identifier]
        payload = None
        pending = ()
        try:
            payload = prepared_payload if prepared_payload is not None else self._result_payload(event, result)
            pending = tuple((request_id, work) for request_id, (identifier, work) in self._pending_results.items()
                            if identifier == handle._identifier)
            storage.prepare(payload, [work for _, work in pending])
            storage.commit(self._native, cleanup_pin, event)
            handle._status = storage.state
            self._results[handle._identifier] = payload
            for request_id, work in pending:
                self._pending_results.pop(request_id)
                work.release()
            storage.finish()
        except BaseException:
            if storage.committed:
                fault = ProtocolFaultError("Goal terminal committed without safe Result transfer")
                self._request_close(fault)
                self._owner._record_fault(fault)
            else:
                storage.rollback()
            raise
        finally:
            # Retained user exception tracebacks must not accidentally keep
            # a failed terminal's extra backing or already-released work.
            payload = storage = work = None
            prepared_payload = cleanup_pin = None
            pending = ()
        self._publish_status()

    def _result_payload(self, event: Any, result: Any) -> Any:
        response = scratch = payload = None
        try:
            max_sample = self.context._resource_policy.max_sample_bytes
            if result is not None:
                res_bytes = self.context._bindings.measure(self.action_type.Result, result)
                if res_bytes > max_sample:
                    raise ResourceExhaustedError("Action result exceeds max_sample_bytes")
                needed = self._default_result_response_bytes - self._default_result_bytes + res_bytes
            else:
                needed = self._default_result_response_bytes
            if needed > max_sample:
                raise ResourceExhaustedError("Action result envelope exceeds max_sample_bytes")
            scratch = self.context._goal_storage_budget.reserve_scratch(
                self._native.entity_id, needed)
            response = self.action_type.Impl.GetResultService.Response()
            response.status = {_native._GoalEvent.SUCCEED: 4, _native._GoalEvent.ABORT: 6,
                               _native._GoalEvent.CANCELED: 5}[event]
            response.result = self.action_type.Result() if result is None else result
            payload = _native._ActionResultPayload(self._native, response)
            response = scratch = None
            return payload
        finally:
            response = scratch = payload = None

    def _publish(self, message: Any, *, feedback: bool, cleanup_pin: Any = None) -> int:
        self._assert_owner_thread()
        owner = self._owner
        owner._ensure_route()
        record = owner._records.get(self)
        if record is None:
            raise InvalidStateError("ActionServer has no executor attachment")
        completion = _native._Completion()
        completion.attachment_generation = record.generation
        completion.entity_id = self._native.entity_id
        if not feedback:
            return owner._dispatcher.publish_status(owner._port, completion, self._native, message, cleanup_pin)
        return owner._dispatcher.publish_feedback(owner._port, completion, self._native, message)

    def _publish_feedback(self, handle: ServerGoalHandle, feedback: Any) -> None:
        self._assert_owner_thread()
        if self._goals.get(handle._identifier) is not handle or not handle._is_active:
            raise InvalidStateError("Goal is not active on this ActionServer")
        if not isinstance(feedback, self.action_type.Feedback):
            raise TypeError("feedback has the wrong generated Action type")
        frozen = fb_value = fb_storage = message = envelope_storage = fb_copy_storage = None
        try:
            frozen = self.context._bindings.snapshot(self.action_type.Feedback, feedback)
            fb_bytes = frozen.measure()
            fb_value, fb_storage = frozen.materialize_owned()
            frozen = None
            fb_msg_type = self.action_type.Impl.FeedbackMessage
            envelope_storage = self.context._sample_budget.reserve_sample()
            limit = envelope_storage.bytes
            message = fb_msg_type()
            env_size = self.context._bindings.measure(fb_msg_type, message)
            if env_size > limit:
                self.context._sample_budget.reserve_sample(env_size)
            envelope_storage.shrink(env_size)
            default_fb_bytes = self.context._bindings.measure(self.action_type.Feedback, message.feedback)
            if default_fb_bytes > envelope_storage.bytes:
                raise InvalidStateError("Provider Feedback measurement exceeds its envelope")
            envelope_bytes = envelope_storage.bytes - default_fb_bytes + fb_bytes
            if envelope_bytes > limit:
                self.context._sample_budget.reserve_sample(envelope_bytes)
            fb_copy_storage = self.context._sample_budget.reserve_sample(fb_bytes)
            message.goal_id.uuid = list(handle._identifier.bytes)
            message.feedback = fb_value
            fb_value = fb_storage = None
            self._publish(message, feedback=True)
            message = envelope_storage = fb_copy_storage = None
        finally:
            frozen = fb_value = fb_storage = message = envelope_storage = fb_copy_storage = None

    def _publish_status(self) -> None:
        self._assert_owner_thread()
        self._status_revision += 1
        if self._status_inflight_ticket is None:
            self._start_status_publication()

    def _abandon_pending_status(self) -> None:
        self._status_retry_capacity = False
        if self._status_work_pin is not None:
            self._status_work_pin.release()
            self._status_work_pin = None

    def _flush_status(self) -> None:
        if not self._execution_allowed():
            self._abandon_pending_status()
        elif self._status_retry_capacity:
            self._start_status_publication()

    def _start_status_publication(self) -> None:
        """One pending revision and accepted lease, retried by owner control."""
        self._assert_owner_thread()
        if not self._execution_allowed():
            self._abandon_pending_status()
            return
        if self._status_inflight_ticket is not None:
            return
        import importlib
        message = statuses = storage = None
        try:
            if self._status_work_pin is None:
                self._status_work_pin = self._native.work_lease()
            storage = self.context._sample_budget.reserve_sample()
            limit = storage.bytes
            goal_status_type = importlib.import_module("action_msgs_dclpy.msg").GoalStatus
            status_msg_type = self.action_type.Impl.GoalStatusMessage
            message = status_msg_type()
            statuses = []
            for item in self._native.status_snapshot_with_work(self._status_work_pin):
                status = goal_status_type()
                status.goal_info.goal_id.uuid = list(item.goal.goal_id.data)
                status.goal_info.stamp.sec = item.goal.accepted_stamp_ns // 1_000_000_000
                status.goal_info.stamp.nanosec = item.goal.accepted_stamp_ns % 1_000_000_000
                status.status = int(item.state)
                statuses.append(status)
            message.status_list = statuses
            statuses = None
            size = self.context._bindings.measure(status_msg_type, message)
            if size > limit:
                self.context._sample_budget.reserve_sample(size)
            storage.shrink(size)
            ticket = self._publish(message, feedback=False, cleanup_pin=self._status_work_pin)
            message = storage = None
        except ResourceExhaustedError:
            message = statuses = storage = None
            self._status_retry_capacity = True
            return
        except (ContextShutdownError, EntityClosedError):
            message = statuses = storage = None
            self._abandon_pending_status()
            return
        finally:
            message = statuses = storage = None
        self._status_inflight_revision = self._status_revision
        self._status_inflight_ticket = ticket
        self._abandon_pending_status()

    def _status_completion(self, ticket: int, completion: Any) -> None:
        self._assert_owner_thread()
        if ticket != self._status_inflight_ticket:
            raise InvalidStateError("ActionServer Status completion has no in-flight snapshot")
        delivered_revision = self._status_inflight_revision
        self._status_inflight_ticket = None
        try:
            completion.check()
        except BaseException as error:
            # Native I/O has already performed its bounded retry sequence.
            # Keep this revision dirty; the next state change will submit a
            # fresh snapshot without unbounded retry traffic.
            _LOGGER.error("Action status delivery failed", exc_info=(type(error), error,
                                                                        error.__traceback__))
            return
        if self._status_revision > delivered_revision:
            self._start_status_publication()

    def _retire_bindings(self) -> None:
        # ResultPayload owns ABI samples and must be released before Context
        # clears its provider registry, even if Python retains this server.
        self._abandon_pending_status()
        self._pending_results.clear()
        self._results.clear()
        self._goal_storage.clear()
        self._goals.clear()
        self._protocol.clear()
        self._status_inflight_ticket = None
        super()._retire_bindings()
