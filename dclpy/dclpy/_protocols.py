"""Runtime-importable Protocol, TypedDict, and TypeAlias definitions matching frozen __init__.pyi."""
from __future__ import annotations

from collections.abc import Sequence
from typing import Any, Protocol, TypedDict, TypeVar, Union

Timeout = Union[float, None]
ParameterInput = Union[
    bool,
    int,
    float,
    str,
    bytes,
    bytearray,
    Sequence[bool],
    Sequence[int],
    Sequence[float],
    Sequence[str],
    None,
]
BuiltinValue = Union[bool, int, float, str, bytes, list[Any], dict[str, Any], None]


class BuildInfo(TypedDict):
    dclpy_version: str
    dclpy_interface_abi: int
    dmw_version: str
    dmw_soversion: str
    python_version: str
    python_abi: str
    compiler: str
    cxx_standard: str
    fastdds_version: str
    fastcdr_version: str
    ros_profile: str
    build_type: str


F_co = TypeVar("F_co", covariant=True)
Req_co = TypeVar("Req_co", covariant=True)
Resp_co = TypeVar("Resp_co", covariant=True)
G_co = TypeVar("G_co", covariant=True)
R_co = TypeVar("R_co", covariant=True)


class UuidMessage(Protocol):
    @property
    def uuid(self) -> Sequence[int]: ...


class TimeMessage(Protocol):
    @property
    def sec(self) -> int: ...
    @property
    def nanosec(self) -> int: ...


class GoalInfoMessage(Protocol):
    @property
    def goal_id(self) -> UuidMessage: ...
    @property
    def stamp(self) -> TimeMessage: ...


class FeedbackMessage(Protocol[F_co]):
    @property
    def goal_id(self) -> UuidMessage: ...
    @property
    def feedback(self) -> F_co: ...


class ServiceType(Protocol[Req_co, Resp_co]):
    @property
    def Request(self) -> type[Req_co]: ...
    @property
    def Response(self) -> type[Resp_co]: ...


class ActionType(Protocol[G_co, R_co, F_co]):
    @property
    def Goal(self) -> type[G_co]: ...
    @property
    def Result(self) -> type[R_co]: ...
    @property
    def Feedback(self) -> type[F_co]: ...


class GetResultResponse(Protocol[R_co]):
    @property
    def status(self) -> int: ...
    @property
    def result(self) -> R_co: ...


class CancelGoalResponse(Protocol):
    @property
    def return_code(self) -> int: ...
    @property
    def goals_canceling(self) -> Sequence[GoalInfoMessage]: ...


class ParameterValueMessage(Protocol):
    @property
    def type(self) -> int: ...
    @property
    def bool_value(self) -> bool: ...
    @property
    def integer_value(self) -> int: ...
    @property
    def double_value(self) -> float: ...
    @property
    def string_value(self) -> str: ...
    @property
    def byte_array_value(self) -> Sequence[int]: ...
    @property
    def bool_array_value(self) -> Sequence[bool]: ...
    @property
    def integer_array_value(self) -> Sequence[int]: ...
    @property
    def double_array_value(self) -> Sequence[float]: ...
    @property
    def string_array_value(self) -> Sequence[str]: ...


class GetParametersResponse(Protocol):
    @property
    def values(self) -> Sequence[ParameterValueMessage]: ...


class GetParameterTypesResponse(Protocol):
    @property
    def types(self) -> Sequence[int]: ...


class ParameterDescriptorMessage(Protocol):
    @property
    def name(self) -> str: ...
    @property
    def type(self) -> int: ...
    @property
    def description(self) -> str: ...
    @property
    def additional_constraints(self) -> str: ...
    @property
    def read_only(self) -> bool: ...
    @property
    def dynamic_typing(self) -> bool: ...


class DescribeParametersResponse(Protocol):
    @property
    def descriptors(self) -> Sequence[ParameterDescriptorMessage]: ...


class ParameterListResultMessage(Protocol):
    @property
    def names(self) -> Sequence[str]: ...
    @property
    def prefixes(self) -> Sequence[str]: ...


class ListParametersResponse(Protocol):
    @property
    def result(self) -> ParameterListResultMessage: ...


class SetParameterResultMessage(Protocol):
    @property
    def successful(self) -> bool: ...
    @property
    def reason(self) -> str: ...


class SetParametersResponse(Protocol):
    @property
    def results(self) -> Sequence[SetParameterResultMessage]: ...


class SetParametersAtomicallyResponse(Protocol):
    @property
    def result(self) -> SetParameterResultMessage: ...
