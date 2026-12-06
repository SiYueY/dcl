from __future__ import annotations
from dataclasses import dataclass
from enum import Enum, IntEnum
from typing import Awaitable, Callable, Generator, Generic, Mapping, Sequence, TypeVar, Protocol, overload, NoReturn, final, TypedDict, Literal
from asyncio import AbstractEventLoop, CancelledError as CancelledError

T = TypeVar("T")
M = TypeVar("M")
Req = TypeVar("Req")
Resp = TypeVar("Resp")
G = TypeVar("G")
R = TypeVar("R")
F = TypeVar("F")
# Generated provider types are not runtime imports in the common stub.
Timeout = float | None
class DclpyError(Exception): ...
class InvalidArgumentError(DclpyError): ...
class InvalidStateError(DclpyError): ...
class InvalidNameError(DclpyError): ...
class TypeMismatchError(DclpyError): ...
class AlreadyExistsError(DclpyError): ...
class NotFoundError(DclpyError): ...
class AlreadyRegisteredError(DclpyError): ...
class NotRegisteredError(DclpyError): ...
class BusyError(DclpyError): ...
class DclpyTimeoutError(DclpyError): ...
class UnsupportedError(DclpyError): ...
class IncompatibleQosError(DclpyError): ...
class ParentDestroyedError(DclpyError): ...
class ResourceExhaustedError(DclpyError): ...
class MiddlewareError(DclpyError): ...
class ContextShutdownError(DclpyError): ...
class EntityClosedError(DclpyError): ...
class ExecutorStoppedError(DclpyError): ...
class InterruptedError(DclpyError): ...
class ProtocolFaultError(DclpyError): ...
class RuntimeMode(Enum):
    DDS = 0
    ROS2 = 1
class ClockType(Enum):
    SYSTEM = 0
    STEADY = 1
    ROS = 2
class GoalState(IntEnum):
    UNKNOWN = 0
    ACCEPTED = 1
    EXECUTING = 2
    CANCELING = 3
    SUCCEEDED = 4
    CANCELED = 5
    ABORTED = 6
class GoalResponse(Enum):
    REJECT = 0
    ACCEPT = 1
class CancelResponse(Enum):
    REJECT = 0
    ACCEPT = 1
class InterfaceKind(Enum):
    MESSAGE = 0
    SERVICE = 1
    ACTION = 2
class TypeIdentityLevel(Enum):
    NAME_ONLY = 0
    MINIMAL = 1
    COMPLETE = 2
    COMPLETE_AND_MINIMAL = 3
class ParameterType(IntEnum):
    NOT_SET = 0
    BOOL = 1
    INTEGER = 2
    DOUBLE = 3
    STRING = 4
    BYTE_ARRAY = 5
    BOOL_ARRAY = 6
    INTEGER_ARRAY = 7
    DOUBLE_ARRAY = 8
    STRING_ARRAY = 9
class HistoryKind(Enum):
    SYSTEM_DEFAULT = 0
    KEEP_LAST = 1
    KEEP_ALL = 2
    UNKNOWN = 3
class ReliabilityKind(Enum):
    SYSTEM_DEFAULT = 0
    BEST_EFFORT = 1
    RELIABLE = 2
    UNKNOWN = 3
class DurabilityKind(Enum):
    SYSTEM_DEFAULT = 0
    VOLATILE = 1
    TRANSIENT_LOCAL = 2
    UNKNOWN = 3
class LivelinessKind(Enum):
    SYSTEM_DEFAULT = 0
    AUTOMATIC = 1
    MANUAL_BY_TOPIC = 2
    UNKNOWN = 3
class QosDurationKind(Enum):
    SYSTEM_DEFAULT = 0
    INFINITE = 1
    FINITE = 2
    UNKNOWN = 3
@final
class QosDuration:
    def __init__(self, _factory: NoReturn, /) -> None: ...
    @staticmethod
    def system_default() -> QosDuration: ...
    @staticmethod
    def infinite() -> QosDuration: ...
    @staticmethod
    def finite(nanoseconds: int) -> QosDuration: ...
    @property
    def kind(self) -> QosDurationKind: ...
    @property
    def value(self) -> int: ...
@dataclass(frozen=True)
class HistoryPolicy:
    kind: HistoryKind
    depth: int
class Qos:
    def __init__(self) -> None: ...
    @staticmethod
    def keep_last(depth: int) -> Qos: ...
    @staticmethod
    def system_default() -> Qos: ...
    @staticmethod
    def ros2_default() -> Qos: ...
    @staticmethod
    def ros2_services_default() -> Qos: ...
    @staticmethod
    def ros2_sensor_data() -> Qos: ...
    @staticmethod
    def ros2_parameters() -> Qos: ...
    @staticmethod
    def ros2_parameter_events() -> Qos: ...
    @staticmethod
    def ros2_action_status_default() -> Qos: ...
    def history(self) -> HistoryPolicy: ...
    def reliability(self) -> ReliabilityKind: ...
    def durability(self) -> DurabilityKind: ...
    def liveliness(self) -> LivelinessKind: ...
    def deadline(self) -> QosDuration: ...
    def lifespan(self) -> QosDuration: ...
    def liveliness_lease_duration(self) -> QosDuration: ...
    def max_blocking_time(self) -> QosDuration: ...
    def set_history(self, value: HistoryPolicy) -> None: ...
    def set_reliability(self, value: ReliabilityKind) -> None: ...
    def set_durability(self, value: DurabilityKind) -> None: ...
    def set_liveliness(self, value: LivelinessKind) -> None: ...
    def set_deadline(self, value: QosDuration) -> None: ...
    def set_lifespan(self, value: QosDuration) -> None: ...
    def set_liveliness_lease_duration(self, value: QosDuration) -> None: ...
    def set_max_blocking_time(self, value: QosDuration) -> None: ...
class QosCompatibility(Enum):
    COMPATIBLE = 0
    WARNING = 1
    INCOMPATIBLE = 2
@dataclass(frozen=True)
class QosCompatibilityResult:
    compatibility: QosCompatibility
    reason: str
def check_qos_compatibility(offered: Qos, requested: Qos) -> QosCompatibilityResult: ...
class TransportPolicy(Enum):
    DEFAULT = 0
    UDPV4 = 1
    SHM = 2
    UDPV4_AND_SHM = 3
class DiscoveryMode(Enum):
    SIMPLE = 0
    DISCOVERY_SERVER = 1
@dataclass(frozen=True)
class NetworkEndpoint:
    ipv4: str
    port: int
@dataclass(frozen=True)
class FastDdsProfileRef:
    xml_path: str
    participant_profile: str
@dataclass(frozen=True)
class DeploymentOptions:
    profile: FastDdsProfileRef | None = None
    transport: TransportPolicy | None = None
    interface_allowlist: Sequence[str] | None = None
    initial_peers: Sequence[NetworkEndpoint] | None = None
    discovery: DiscoveryMode | None = None
    discovery_servers: Sequence[NetworkEndpoint] | None = None
@dataclass(frozen=True)
class NativeResourceLimits:
    max_samples: int = 4096
    max_instances: int = 1024
    max_samples_per_instance: int = 4096
    allocated_samples: int = 32
    extra_samples: int = 1
    max_blocking_time: int = 100000000
    max_serialized_bytes: int = 16777216
    max_live_serialized_payload_bytes: int = 134217728



    max_nodes: int = 256
    max_endpoints: int = 4096
    max_discovered_participants: int = 1024
    max_discovered_endpoints: int = 16384
    max_metadata_bytes: int = 4194304
@dataclass(frozen=True)
class EffectiveDeployment:
    transport: TransportPolicy
    discovery: DiscoveryMode
    interface_allowlist: tuple[str, ...]
    initial_peers: tuple[NetworkEndpoint, ...]
    discovery_servers: tuple[NetworkEndpoint, ...]
    profile_digest: str
    native_limits: NativeResourceLimits
@dataclass(frozen=True)
class ResourceCounter:
    current: int
    high_watermark: int
    rejects: int
    drops: int
ResourceKind = Literal["io_tickets", "pending_operations", "owned_payload_bytes", "goal_storage_bytes", "await_bridges", "future_callbacks", "tombstones", "early_responses", "goal_records", "callback_tasks", "service_tasks", "execute_tasks"]
ResourceUsage = Mapping[ResourceKind, ResourceCounter]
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
@dataclass(frozen=True)
class GraphSnapshot:
    revision: int
    degraded: bool
    nodes: tuple[NodeGraphInfo, ...]
    topics: tuple[TopicGraphInfo, ...]
    services: tuple[ServiceGraphInfo, ...]
    actions: tuple[ActionGraphInfo, ...]
@dataclass(frozen=True)
class GraphChangeInfo:
    previous: int
    current: int
class ShutdownState(Enum):
    ACTIVE = 0
    SHUTTING_DOWN = 1
    SHUTDOWN = 2
    DESTROYED = 3
    FAULT_RETAINED = 4
class ShutdownInfo:
    @property
    def state(self) -> ShutdownState: ...
    @property
    def first_error(self) -> DclpyError | None: ...
    @property
    def retained_native_roots(self) -> int: ...
@dataclass(frozen=True)
class TimerInfo:
    expected_call_time: TimePoint
    actual_call_time: TimePoint
    elapsed_since_last_call: int
@dataclass(frozen=True)
class TimeJumpInfo:
    kind: TimeJumpKind
    previous: TimePoint
    current: TimePoint
    revision: int
    skipped: int
@dataclass(frozen=True)
class DeadlineMissedInfo:
    total_count: int
    total_count_change: int
@dataclass(frozen=True)
class LivelinessLostInfo:
    total_count: int
    total_count_change: int
@dataclass(frozen=True)
class LivelinessChangedInfo:
    alive_count: int
    not_alive_count: int
    alive_count_change: int
    not_alive_count_change: int
@dataclass(frozen=True)
class IncompatibleQosInfo:
    total_count: int
    total_count_change: int
    last_policy_kind: QosPolicyKind
@dataclass(frozen=True)
class MessageLostInfo:
    total_count: int
    total_count_change: int
EventInfo = DeadlineMissedInfo | LivelinessLostInfo | LivelinessChangedInfo | IncompatibleQosInfo | MessageLostInfo
class EventType(Enum):
    LIVELINESS_CHANGED = 0
    REQUESTED_DEADLINE_MISSED = 1
    REQUESTED_INCOMPATIBLE_QOS = 2
    MESSAGE_LOST = 3
    LIVELINESS_LOST = 4
    OFFERED_DEADLINE_MISSED = 5
    OFFERED_INCOMPATIBLE_QOS = 6
class QosPolicyKind(Enum):
    UNKNOWN = 0
    HISTORY = 1
    RELIABILITY = 2
    DURABILITY = 3
    DEADLINE = 4
    LIFESPAN = 5
    LIVELINESS = 6
qos_profile_default: Qos
qos_profile_sensor_data: Qos
qos_profile_services_default: Qos
@dataclass(frozen=True)
class TimePoint:
    nanoseconds: int
    clock_type: ClockType
@dataclass(frozen=True)
class InterfaceInfo:
    canonical_name: str
    kind: InterfaceKind
    provider_id: str
    schema_digest: str | None
    availability: str
    wire_type_name: str | None
    schema_name: str | None
    schema_encoding: str | None
    schema_text: str | None
@dataclass(frozen=True)
class TopicIdentity:
    topic_name: str
    wire_type_name: str
class TypeIdentifierValue:
    def __init__(self, _factory: NoReturn, /) -> None: ...
    @property
    def valid(self) -> bool: ...
    @property
    def bytes(self) -> bytes: ...
class TypeIdentity:
    def __init__(self, _factory: NoReturn, /) -> None: ...
    @property
    def wire_type_name(self) -> str: ...
    @property
    def level(self) -> TypeIdentityLevel: ...
    @property
    def minimal_identifier(self) -> TypeIdentifierValue | None: ...
    @property
    def complete_identifier(self) -> TypeIdentifierValue | None: ...
class MessageInfo:
    @property
    def writer_gid(self) -> bytes: ...
    @property
    def writer_timestamp(self) -> int: ...
    @property
    def reader_timestamp(self) -> int: ...
    @property
    def to_writer_sequence(self) -> int: ...
    @property
    def writer_timestamp_valid(self) -> bool: ...
    @property
    def reader_timestamp_valid(self) -> bool: ...
    @property
    def writer_sequence_valid(self) -> bool: ...
class DataRepresentation(Enum):
    XCDR1 = 0
    XCDR2 = 1
class CdrEndianness(Enum):
    BIG = 0
    LITTLE = 1
class OwnedPayload:
    def __init__(self, _factory: NoReturn, /) -> None: ...
    @property
    def data(self) -> memoryview: ...
    @property
    def size(self) -> int: ...
    @property
    def representation(self) -> DataRepresentation: ...
    @property
    def endianness(self) -> CdrEndianness: ...
    @property
    def encapsulation_identifier(self) -> int: ...
    @property
    def encapsulation_options(self) -> int: ...
class SerializedSample:
    def __init__(self, _factory: NoReturn, /) -> None: ...
    @property
    def type(self) -> TypeIdentity: ...
    @property
    def topic(self) -> TopicIdentity: ...
    @property
    def payload(self) -> memoryview: ...
    @property
    def info(self) -> MessageInfo: ...
    @property
    def provider_schema_digest(self) -> str | None: ...
class Future(Generic[T]):
    def __init__(self, _factory: NoReturn, /) -> None: ...
    def done(self) -> bool: ...
    def cancelled(self) -> bool: ...
    def cancel(self) -> bool: ...
    def result(self, timeout_sec: Timeout = None) -> T: ...
    def exception(self, timeout_sec: Timeout = None) -> BaseException | None: ...
    def add_done_callback(self, callback: Callable[[Future[T]], None]) -> None: ...
    def remove_done_callback(self, callback: Callable[[Future[T]], None]) -> int: ...
    def __await__(self) -> Generator[object, None, T]: ...
class Entity:
    def close(self) -> None: ...
    def wait_closed(self, timeout: Timeout = None) -> bool: ...
    def is_closed(self) -> bool: ...
    def shutdown_info(self) -> ShutdownInfo: ...
class Context:
    def __init__(self, domain_id: int = 0, runtime_mode: RuntimeMode = RuntimeMode.ROS2, arguments: Sequence[str] = (), deployment: DeploymentOptions = ..., resource_policy: ResourcePolicy = ..., native_limits: NativeResourceLimits = ...) -> None: ...
    def create_node(self, name: str, namespace: str = "/", arguments: Sequence[str] = (), allow_undeclared_parameters: bool = False, enable_parameter_services: bool = True, enable_parameter_events: bool = True, *, parameter_overrides: Sequence[Parameter] = ()) -> Node: ...
    def request_shutdown(self) -> None: ...
    def shutdown(self, timeout: Timeout = None) -> None: ...
    async def shutdown_async(self, cancel_tasks: bool = True, timeout: Timeout = None) -> None: ...
    def is_shutdown(self) -> bool: ...
    def shutdown_info(self) -> ShutdownInfo: ...
    def create_clock(self, clock_type: ClockType) -> Clock: ...
    def create_graph_event(self) -> GraphEvent: ...
    def graph_snapshot(self) -> GraphSnapshot: ...
    def make_owned_payload(self, data: bytes | memoryview) -> OwnedPayload: ...
    def build_info(self) -> BuildInfo: ...
    def effective_deployment(self) -> EffectiveDeployment: ...
    def resource_usage(self) -> ResourceUsage: ...
class SingleThreadedExecutor:
    def __init__(self, context: Context) -> None: ...
    def add_node(self, node: Node) -> None: ...
    def remove_node(self, node: Node) -> None: ...
    def spin(self) -> None: ...
    def spin_once(self, timeout_sec: Timeout = None) -> bool: ...
    def spin_until_future_complete(self, future: Future[T], timeout_sec: Timeout = None) -> bool: ...
    def wake(self) -> None: ...
    def request_shutdown(self) -> None: ...
    def shutdown(self, timeout: Timeout = None) -> None: ...
class AsyncIOExecutor:
    def __init__(self, context: Context, loop: AbstractEventLoop | None = None, max_callback_tasks: int | None = None, max_service_tasks_per_service: int | None = None, max_execute_tasks_per_server: int | None = None) -> None: ...
    def add_node(self, node: Node) -> None: ...
    def remove_node(self, node: Node) -> None: ...
    def start(self) -> None: ...
    def request_shutdown(self, cancel_tasks: bool = True) -> None: ...
    def shutdown(self, timeout: Timeout = None) -> None: ...
    async def shutdown_async(self, cancel_tasks: bool = True, timeout: Timeout = None) -> None: ...
class Publisher(Entity, Generic[M]):
    def __init__(self, _factory: NoReturn, /) -> None: ...
    def publish(self, message: M) -> None: ...
    def publish_async(self, message: M) -> Future[None]: ...
    @property
    def topic_name(self) -> str: ...
    @property
    def message_type(self) -> type[M]: ...
    def wait_for_all_acked(self, timeout_sec: Timeout = None) -> bool: ...
    def assert_liveliness(self) -> None: ...
    def actual_qos(self) -> Qos: ...
    def matched_subscriber_count(self) -> int: ...
    def create_event(self, event_type: EventType, callback: Callable[[EventInfo], None | Awaitable[None]]) -> Event: ...
class Subscription(Entity, Generic[M]):
    def __init__(self, _factory: NoReturn, /) -> None: ...
    @property
    def topic_name(self) -> str: ...
    @property
    def message_type(self) -> type[M]: ...
    def actual_qos(self) -> Qos: ...
    def matched_publisher_count(self) -> int: ...
    def create_event(self, event_type: EventType, callback: Callable[[EventInfo], None | Awaitable[None]]) -> Event: ...
class Client(Entity, Generic[Req, Resp]):
    def __init__(self, _factory: NoReturn, /) -> None: ...
    def service_is_ready(self) -> bool: ...
    def wait_for_service(self, timeout_sec: Timeout = None) -> bool: ...
    def call_async(self, request: Req, *, operation_timeout_sec: Timeout = None) -> Future[Resp]: ...
class Service(Entity, Generic[Req, Resp]):
    def __init__(self, _factory: NoReturn, /) -> None: ...
class Timer(Entity):
    def __init__(self, _factory: NoReturn, /) -> None: ...
    def cancel(self) -> None: ...
    def reset(self) -> None: ...
    def is_canceled(self) -> bool: ...
    def is_ready(self) -> bool: ...
    def time_until_next_call(self) -> int: ...
class Clock(Entity):
    def __init__(self, _factory: NoReturn, /) -> None: ...
    def now(self) -> TimePoint: ...
    def ros_time_override_enabled(self) -> bool: ...
    def enable_ros_time_override(self, enabled: bool) -> None: ...
    def set_ros_time(self, time: TimePoint) -> None: ...
class TimeJumpEvent(Entity):
    def __init__(self, _factory: NoReturn, /) -> None: ...
    def take(self) -> TimeJumpInfo | None: ...
class GraphEvent(Entity):
    def __init__(self, _factory: NoReturn, /) -> None: ...
    def take(self) -> GraphChangeInfo | None: ...
class Event(Entity):
    def __init__(self, _factory: NoReturn, /) -> None: ...
class GuardCondition(Entity):
    def __init__(self, _factory: NoReturn, /) -> None: ...
    def trigger(self) -> None: ...
class Parameter:
    def __init__(self, name: str, value: ParameterInput, *, parameter_type: ParameterType | None = None) -> None: ...
    @property
    def name(self) -> str: ...
    @property
    def value(self) -> ParameterInput: ...
@dataclass(frozen=True)
class ParameterDescriptor:
    description: str = ""
    additional_constraints: str = ""
    read_only: bool = False
    dynamic_typing: bool = False
    integer_ranges: tuple[IntegerRange, ...] = ()
    floating_point_ranges: tuple[FloatingPointRange, ...] = ()
@dataclass(frozen=True)
class ParameterChangeSet:
    new_parameters: tuple[Parameter, ...]
    changed_parameters: tuple[Parameter, ...]
    deleted_parameters: tuple[Parameter, ...]
    revision: int
@dataclass(frozen=True)
class ParameterListResult:
    names: tuple[str, ...]
    prefixes: tuple[str, ...]
@dataclass(frozen=True)
class SetParameterResult:
    successful: bool
    reason: str
class ParameterCallbackHandle:
    def __init__(self, _factory: NoReturn, /) -> None: ...
    def close(self) -> None: ...
class AsyncParametersClient(Entity):
    def __init__(self, node: Node, remote_node_name: str) -> None: ...
    def wait_for_service(self, timeout_sec: Timeout = None) -> bool: ...
    def get_parameters(self, names: Sequence[str]) -> Future[GetParametersResponse]: ...
    def get_parameter_types(self, names: Sequence[str]) -> Future[GetParameterTypesResponse]: ...
    def describe_parameters(self, names: Sequence[str]) -> Future[DescribeParametersResponse]: ...
    def list_parameters(self, prefixes: Sequence[str] = (), depth: int = 0) -> Future[ListParametersResponse]: ...
    def set_parameters(self, parameters: Sequence[Parameter]) -> Future[SetParametersResponse]: ...
    def set_parameters_atomically(self, parameters: Sequence[Parameter]) -> Future[SetParametersAtomicallyResponse]: ...
class ClientGoalHandle(Generic[R]):
    def __init__(self, _factory: NoReturn, /) -> None: ...
    @property
    def accepted(self) -> bool: ...
    @property
    def goal_id(self) -> bytes: ...
    @property
    def status(self) -> GoalState: ...
    def get_result_async(self, *, operation_timeout_sec: Timeout = None) -> Future[GetResultResponse[R]]: ...
    def cancel_goal_async(self, *, operation_timeout_sec: Timeout = None) -> Future[CancelGoalResponse]: ...
class ServerGoalHandle(Generic[G, R, F]):
    def __init__(self, _factory: NoReturn, /) -> None: ...
    @property
    def request(self) -> G: ...
    @property
    def goal_id(self) -> bytes: ...
    @property
    def is_cancel_requested(self) -> bool: ...
    def execute(self) -> None: ...
    def publish_feedback(self, feedback: F) -> None: ...
    def succeed(self, result: R) -> None: ...
    def abort(self, result: R) -> None: ...
    def canceled(self, result: R) -> None: ...
class ActionClient(Entity, Generic[G, R, F]):
    def __init__(self, node: Node, action_type: ActionType[G, R, F], action_name: str) -> None: ...
    def wait_for_server(self, timeout_sec: Timeout = None) -> bool: ...
    def send_goal_async(self, goal: G, feedback_callback: Callable[[FeedbackMessage[F]], None | Awaitable[None]] | None = None, goal_id: bytes | None = None, *, operation_timeout_sec: Timeout = None) -> Future[ClientGoalHandle[R]]: ...

class ActionServer(Entity, Generic[G, R, F]):
    def __init__(self, node: Node, action_type: ActionType[G, R, F], action_name: str, execute_callback: Callable[[ServerGoalHandle[G,R,F]], R | Awaitable[R]], *, goal_callback: Callable[[G], GoalResponse] | None = None, cancel_callback: Callable[[ServerGoalHandle[G,R,F]], CancelResponse] | None = None) -> None: ...
class Node(Entity):
    def __init__(self, _factory: NoReturn, /) -> None: ...
    def get_name(self) -> str: ...
    def get_namespace(self) -> str: ...
    def get_fully_qualified_name(self) -> str: ...
    def get_logger(self) -> Logger: ...
    def get_node_names_and_namespaces(self) -> tuple[tuple[str, str], ...]: ...
    def get_topics(self) -> tuple[TopicGraphInfo, ...]: ...
    def get_services(self) -> tuple[ServiceGraphInfo, ...]: ...
    def get_actions(self) -> tuple[ActionGraphInfo, ...]: ...
    def count_publishers(self, topic_name: str) -> int: ...
    def count_subscribers(self, topic_name: str) -> int: ...
    def get_publishers_info_by_topic(self, topic_name: str) -> tuple[TopicEndpointInfo, ...]: ...
    def get_subscriptions_info_by_topic(self, topic_name: str) -> tuple[TopicEndpointInfo, ...]: ...
    def create_publisher(self, message_type: type[M], topic_name: str, qos_profile: Qos | int = ...) -> Publisher[M]: ...
    def create_subscription(self, message_type: type[M], topic_name: str, callback: Callable[[M], None | Awaitable[None]] | Callable[[M, MessageInfo], None | Awaitable[None]], qos_profile: Qos | int = ..., *, with_message_info: bool = False) -> Subscription[M]: ...
    def create_client(self, service_type: ServiceType[Req, Resp], service_name: str, qos_profile: Qos = ...) -> Client[Req, Resp]: ...
    def create_service(self, service_type: ServiceType[Req, Resp], service_name: str, callback: Callable[[Req], Resp | Awaitable[Resp]], qos_profile: Qos = ...) -> Service[Req, Resp]: ...
    def create_timer(self, timer_period_sec: float, callback: Callable[[], None | Awaitable[None]] | Callable[[TimerInfo], None | Awaitable[None]], *, clock: Clock | None = None, with_timer_info: bool = False) -> Timer: ...
    def create_wall_timer(self, timer_period_sec: float, callback: Callable[[], None | Awaitable[None]] | Callable[[TimerInfo], None | Awaitable[None]], *, with_timer_info: bool = False) -> Timer: ...
    def get_clock(self) -> Clock: ...
    def create_time_jump_event(self, callback: Callable[[TimeJumpInfo], None | Awaitable[None]] | None = None) -> TimeJumpEvent: ...
    def create_graph_event(self, callback: Callable[[GraphChangeInfo], None | Awaitable[None]]) -> GraphEvent: ...
    def create_guard_condition(self, callback: Callable[[], None | Awaitable[None]]) -> GuardCondition: ...
    def graph_snapshot(self) -> GraphSnapshot: ...
    def declare_parameter(self, name: str, value: ParameterInput, descriptor: ParameterDescriptor | None = None, *, ignore_override: bool = False, parameter_type: ParameterType | None = None) -> Parameter: ...
    def undeclare_parameter(self, name: str) -> None: ...
    def get_parameter(self, name: str) -> Parameter: ...
    def get_parameters(self, names: Sequence[str]) -> tuple[Parameter, ...]: ...
    def describe_parameter(self, name: str) -> ParameterDescriptor: ...
    def describe_parameters(self, names: Sequence[str]) -> tuple[ParameterDescriptor, ...]: ...
    def list_parameters(self, prefixes: Sequence[str] = (), depth: int = 0) -> ParameterListResult: ...
    def set_parameters(self, parameters: Sequence[Parameter]) -> tuple[SetParameterResult, ...]: ...
    def set_parameters_atomically(self, parameters: Sequence[Parameter]) -> SetParameterResult: ...
    def add_on_set_parameters_callback(self, callback: Callable[[Sequence[Parameter]], SetParameterResult]) -> ParameterCallbackHandle: ...
    def add_post_set_parameters_callback(self, callback: Callable[[ParameterChangeSet], None]) -> ParameterCallbackHandle: ...
def list_interfaces(kind: InterfaceKind | None = None) -> tuple[InterfaceInfo, ...]: ...
def describe_interface(canonical_name: str) -> InterfaceInfo: ...
def resolve_interface(canonical_name: str) -> type: ...
def serialize_message(message: M, topic_identity: TopicIdentity, *, context: Context) -> SerializedSample: ...
@overload
def deserialize_message(sample: SerializedSample, message_type: type[M], *, context: Context) -> M: ...
@overload
def deserialize_message(sample: bytes | memoryview, message_type: type[M], *, context: Context, topic_identity: TopicIdentity, recorded_schema_digest: str) -> M: ...
def build_info() -> BuildInfo: ...
def load_parameter_file(path: str, node_fqn: str) -> tuple[Parameter, ...]: ...
def format_parameter_file(node_fqn: str, parameters: Sequence[Parameter]) -> str: ...
class Logger:
    def __init__(self, _factory: NoReturn, /) -> None: ...
    def debug(self, message: str) -> None: ...
    def info(self, message: str) -> None: ...
    def warning(self, message: str) -> None: ...
    def error(self, message: str) -> None: ...
    def fatal(self, message: str) -> None: ...
    def set_level(self, level: int) -> None: ...
def init(*, args: Sequence[str] | None = None, domain_id: int | None = None) -> None: ...
def create_node(name: str, namespace: str = "/", *, parameter_overrides: Sequence[Parameter] = ()) -> Node: ...
def ok() -> bool: ...
def spin(node: Node) -> None: ...
def spin_once(node: Node, timeout_sec: Timeout = None) -> bool: ...
def spin_until_future_complete(node: Node, future: Future[T], timeout_sec: Timeout = None) -> bool: ...
def shutdown(timeout: Timeout = None) -> None: ...

@dataclass(frozen=True)
class ResourcePolicy:
    total_io_tickets: int = 256
    reserved_goal_cancel_tickets: int = 32
    max_pending_operations: int = 4096
    max_pending_operations_per_entity: int = 1024
    max_owned_payload_bytes: int = 134217728
    max_sample_bytes: int = 16777216
    reserved_control_operations: int = 32
    reserved_cancel_operations: int = 8
    reserved_cancel_tickets: int = 8
    max_goal_storage_bytes: int = 134217728
    max_goal_storage_bytes_per_server: int = 33554432
    max_await_bridges_per_future: int = 64
    reserved_control_payload_bytes: int = 33554432
    max_control_sample_bytes: int = 1048576
    max_future_callbacks: int = 64
    max_tombstones: int = 4096
    tombstone_ttl_sec: float = 60.0
    max_early_responses: int = 4096
    max_goal_records: int = 4096
    max_callback_tasks: int = 64
    max_service_tasks_per_service: int = 8
    max_execute_tasks_per_server: int = 8

# Candidate Python presentations of common DMW values. The concrete constructors and
# provider-generated associated types still require language-binding qualification.
ParameterInput = bool | int | float | str | bytes | bytearray | Sequence[bool] | Sequence[int] | Sequence[float] | Sequence[str] | None
BuiltinValue = bool | int | float | str | bytes | list["BuiltinValue"] | dict[str, "BuiltinValue"] | None
@dataclass(frozen=True)
class NodeGraphInfo:
    node_name: str
    node_namespace: str
@dataclass(frozen=True)
class TopicEndpointInfo:
    kind: EndpointKind
    endpoint_gid: bytes
    node_name: str
    node_namespace: str
    topic_name: str
    wire_type: str
    qos: Qos
    participant_gid: bytes
    type_identity: TypeIdentity
    partitions: tuple[str, ...]
@dataclass(frozen=True)
class TopicGraphInfo:
    topic_name: str
    endpoints: tuple[TopicEndpointInfo, ...]
@dataclass(frozen=True)
class ServiceEndpointInfo:
    kind: ServiceEndpointKind
    service_name: str
    node_name: str
    node_namespace: str
    request_endpoint_gid: bytes
    response_endpoint_gid: bytes
    request_wire_type: str
    response_wire_type: str
@dataclass(frozen=True)
class ServiceGraphInfo:
    service_name: str
    endpoints: tuple[ServiceEndpointInfo, ...]
@dataclass(frozen=True)
class ActionEndpointInfo:
    kind: ActionEndpointKind
    action_name: str
    node_name: str
    node_namespace: str
    endpoint_gids: tuple[bytes, ...]
@dataclass(frozen=True)
class ActionGraphInfo:
    action_name: str
    endpoints: tuple[ActionEndpointInfo, ...]
class TimeJumpKind(Enum):
    ACTIVATED = 0
    DEACTIVATED = 1
    FORWARD = 2
    BACKWARD = 3
@dataclass(frozen=True)
class IntegerRange:
    from_value: int
    to_value: int
    step: int
@dataclass(frozen=True)
class FloatingPointRange:
    from_value: float
    to_value: float
    step: float
F_co = TypeVar("F_co", covariant=True)
class FeedbackMessage(Protocol[F_co]):
    @property
    def goal_id(self) -> UuidMessage: ...
    @property
    def feedback(self) -> F_co: ...

Req_co = TypeVar("Req_co", covariant=True)
Resp_co = TypeVar("Resp_co", covariant=True)
G_co = TypeVar("G_co", covariant=True)
R_co = TypeVar("R_co", covariant=True)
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


class EndpointKind(Enum):
    PUBLISHER = 0
    SUBSCRIBER = 1
class ServiceEndpointKind(Enum):
    CLIENT = 0
    SERVER = 1
class ActionEndpointKind(Enum):
    CLIENT = 0
    SERVER = 1

__all__ = [
    "ActionClient",
    "ActionEndpointInfo",
    "ActionEndpointKind",
    "ActionGraphInfo",
    "ActionServer",
    "ActionType",
    "AlreadyExistsError",
    "AlreadyRegisteredError",
    "AsyncIOExecutor",
    "AsyncParametersClient",
    "BuildInfo",
    "BuiltinValue",
    "BusyError",
    "CancelGoalResponse",
    "CancelResponse",
    "CancelledError",
    "CdrEndianness",
    "Client",
    "ClientGoalHandle",
    "Clock",
    "ClockType",
    "Context",
    "ContextShutdownError",
    "DataRepresentation",
    "DclpyError",
    "DclpyTimeoutError",
    "DeadlineMissedInfo",
    "DeploymentOptions",
    "DescribeParametersResponse",
    "DiscoveryMode",
    "DurabilityKind",
    "EffectiveDeployment",
    "EndpointKind",
    "Entity",
    "EntityClosedError",
    "Event",
    "EventInfo",
    "EventType",
    "ExecutorStoppedError",
    "FastDdsProfileRef",
    "FeedbackMessage",
    "FloatingPointRange",
    "Future",
    "GetParameterTypesResponse",
    "GetParametersResponse",
    "GetResultResponse",
    "GoalInfoMessage",
    "GoalResponse",
    "GoalState",
    "GraphChangeInfo",
    "GraphEvent",
    "GraphSnapshot",
    "GuardCondition",
    "HistoryKind",
    "HistoryPolicy",
    "IncompatibleQosError",
    "IncompatibleQosInfo",
    "IntegerRange",
    "InterfaceInfo",
    "InterfaceKind",
    "InterruptedError",
    "InvalidArgumentError",
    "InvalidNameError",
    "InvalidStateError",
    "ListParametersResponse",
    "LivelinessChangedInfo",
    "LivelinessKind",
    "LivelinessLostInfo",
    "MessageInfo",
    "MessageLostInfo",
    "MiddlewareError",
    "NativeResourceLimits",
    "NetworkEndpoint",
    "Node",
    "NodeGraphInfo",
    "NotFoundError",
    "NotRegisteredError",
    "OwnedPayload",
    "Parameter",
    "ParameterCallbackHandle",
    "ParameterChangeSet",
    "ParameterDescriptor",
    "ParameterDescriptorMessage",
    "ParameterInput",
    "ParameterListResult",
    "ParameterListResultMessage",
    "ParameterType",
    "ParameterValueMessage",
    "ParentDestroyedError",
    "ProtocolFaultError",
    "Publisher",
    "Qos",
    "QosCompatibility",
    "QosCompatibilityResult",
    "QosDuration",
    "QosDurationKind",
    "QosPolicyKind",
    "ReliabilityKind",
    "ResourceCounter",
    "ResourceExhaustedError",
    "ResourceKind",
    "ResourcePolicy",
    "ResourceUsage",
    "RuntimeMode",
    "SerializedSample",
    "ServerGoalHandle",
    "Service",
    "ServiceEndpointInfo",
    "ServiceEndpointKind",
    "ServiceGraphInfo",
    "ServiceType",
    "SetParameterResult",
    "SetParameterResultMessage",
    "SetParametersAtomicallyResponse",
    "SetParametersResponse",
    "ShutdownInfo",
    "ShutdownState",
    "SingleThreadedExecutor",
    "Subscription",
    "TimeJumpEvent",
    "TimeJumpInfo",
    "TimeJumpKind",
    "TimeMessage",
    "TimePoint",
    "Timeout",
    "Timer",
    "TimerInfo",
    "TopicEndpointInfo",
    "TopicGraphInfo",
    "TopicIdentity",
    "TransportPolicy",
    "TypeIdentifierValue",
    "TypeIdentity",
    "TypeIdentityLevel",
    "TypeMismatchError",
    "UnsupportedError",
    "UuidMessage",
    "Logger",
    "init",
    "create_node",
    "ok",
    "spin",
    "spin_once",
    "spin_until_future_complete",
    "shutdown",
    "build_info",
    "load_parameter_file",
    "format_parameter_file",
    "check_qos_compatibility",
    "describe_interface",
    "deserialize_message",
    "list_interfaces",
    "qos_profile_default",
    "qos_profile_sensor_data",
    "qos_profile_services_default",
    "resolve_interface",
    "serialize_message",
]
