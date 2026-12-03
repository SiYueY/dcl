"""Checked Python values for the DMW parameter store."""
from __future__ import annotations
from dataclasses import dataclass
from typing import Any

from . import _dclpy as _native
from .exceptions import InvalidArgumentError

ParameterType = _native.ParameterType
ParameterDescriptor = _native.ParameterDescriptor
IntegerRange = _native.IntegerRange
FloatingPointRange = _native.FloatingPointRange
ParameterListResult = _native.ParameterListResult

_SCALARS = {
    ParameterType.BOOL: (bool, "bool"),
    ParameterType.INTEGER: (int, "integer"),
    ParameterType.DOUBLE: (float, "double"),
    ParameterType.STRING: (str, "string"),
}
_ARRAYS = {
    ParameterType.BOOL_ARRAY: (bool, "bool_array"),
    ParameterType.INTEGER_ARRAY: (int, "integer_array"),
    ParameterType.DOUBLE_ARRAY: (float, "double_array"),
    ParameterType.STRING_ARRAY: (str, "string_array"),
}


def _checked_integer(value: int) -> None:
    if not -(1 << 63) <= value < (1 << 63):
        raise InvalidArgumentError("Parameter integer is outside int64 range")


def _make_value(value: Any, kind: ParameterType | None) -> _native._ParameterValue:
    if kind is None:
        if value is None:
            kind = ParameterType.NOT_SET
        elif type(value) is bool:
            kind = ParameterType.BOOL
        elif type(value) is int:
            kind = ParameterType.INTEGER
        elif type(value) is float:
            kind = ParameterType.DOUBLE
        elif type(value) is str:
            kind = ParameterType.STRING
        elif isinstance(value, (bytes, bytearray)):
            kind = ParameterType.BYTE_ARRAY
        elif isinstance(value, (list, tuple)) and value:
            kind = next((candidate for candidate, (element, _) in _ARRAYS.items()
                         if type(value[0]) is element), None)
        else:
            raise InvalidArgumentError("Empty parameter arrays require an explicit type")
    if kind == ParameterType.NOT_SET:
        if value is not None:
            raise InvalidArgumentError("NotSet parameters require None")
        return _native._ParameterValue()
    if kind == ParameterType.BYTE_ARRAY:
        if not isinstance(value, (bytes, bytearray)):
            raise InvalidArgumentError("ByteArray parameters require bytes or bytearray")
        return _native._ParameterValue.byte_array(list(value))
    if kind in _SCALARS:
        expected, constructor = _SCALARS[kind]
        if type(value) is not expected:
            raise InvalidArgumentError("Parameter value does not match its declared type")
        if expected is int:
            _checked_integer(value)
        return getattr(_native._ParameterValue, constructor)(value)
    if kind in _ARRAYS:
        expected, constructor = _ARRAYS[kind]
        if not isinstance(value, (list, tuple)) or any(type(item) is not expected for item in value):
            raise InvalidArgumentError("Parameter arrays require homogeneous element types")
        if expected is int:
            for item in value:
                _checked_integer(item)
        return getattr(_native._ParameterValue, constructor)(value)
    raise InvalidArgumentError("Unsupported parameter type")


class Parameter:
    Type = ParameterType

    def __init__(
        self,
        name: str,
        value: Any = None,
        *,
        parameter_type: ParameterType | None = None,
        type_: ParameterType | None = None,
    ) -> None:
        if not isinstance(name, str):
            raise InvalidArgumentError("Parameter name must be a string")
        resolved_type = parameter_type if parameter_type is not None else type_
        self._native = _native._Parameter()
        self._native.name = name
        self._native.value = _make_value(value, resolved_type)

    @classmethod
    def _from_native(cls, value: _native._Parameter) -> Parameter:
        instance = cls.__new__(cls)
        instance._native = value
        return instance

    @property
    def name(self) -> str:
        return self._native.name

    @property
    def type_(self) -> ParameterType:
        return self._native.value.type

    @property
    def value(self) -> Any:
        return self._native.value.value


@dataclass(frozen=True)
class SetParameterResult:
    successful: bool
    reason: str = ""


class ParameterCallbackHandle:
    """Handle returned by Node.add_{on,post}_set_parameters_callback()."""

    def __init__(self, unregister_fn: Any) -> None:
        self._unregister = unregister_fn
        self._closed = False

    def close(self) -> None:
        if not self._closed:
            self._closed = True
            fn = self._unregister
            self._unregister = None
            if fn is not None:
                fn()


@dataclass(frozen=True)
class ParameterChangeSet:
    new_parameters: tuple[Parameter, ...]
    changed_parameters: tuple[Parameter, ...]
    deleted_parameters: tuple[Parameter, ...]
    revision: int = 0

    @classmethod
    def _from_native(cls, change: _native._ParameterChangeSet) -> ParameterChangeSet:
        return cls(
            *(tuple(Parameter._from_native(value) for value in group)
              for group in (change.new_parameters, change.changed_parameters,
                            change.deleted_parameters)),
            revision=int(getattr(change, "revision", 0)),
        )


def _normalize_node_fqn(node_name: str) -> str:
    if not isinstance(node_name, str) or not node_name.strip():
        raise InvalidArgumentError("Node name must be a non-empty string")
    s = node_name.strip()
    if not s.startswith("/"):
        s = "/" + s
    while "//" in s:
        s = s.replace("//", "/")
    if len(s) > 1 and s.endswith("/"):
        s = s[:-1]
    return s


def _param_to_ros_msg(param: Parameter, msg_mod: Any) -> Any:
    pv = msg_mod.ParameterValue()
    pv.type = int(param.type_)
    val = param.value
    if param.type_ == ParameterType.BOOL:
        pv.bool_value = bool(val)
    elif param.type_ == ParameterType.INTEGER:
        pv.integer_value = int(val)
    elif param.type_ == ParameterType.DOUBLE:
        pv.double_value = float(val)
    elif param.type_ == ParameterType.STRING:
        pv.string_value = str(val)
    elif param.type_ == ParameterType.BYTE_ARRAY:
        pv.byte_array_value = list(val)
    elif param.type_ == ParameterType.BOOL_ARRAY:
        pv.bool_array_value = list(val)
    elif param.type_ == ParameterType.INTEGER_ARRAY:
        pv.integer_array_value = list(val)
    elif param.type_ == ParameterType.DOUBLE_ARRAY:
        pv.double_array_value = list(val)
    elif param.type_ == ParameterType.STRING_ARRAY:
        pv.string_array_value = list(val)
    p = msg_mod.Parameter()
    p.name = param.name
    p.value = pv
    return p


def _ros_value_to_param(name: str, pv: Any) -> Parameter:
    t = int(pv.type)
    if t == int(ParameterType.NOT_SET):
        return Parameter(name, None, type_=ParameterType.NOT_SET)
    if t == int(ParameterType.BOOL):
        return Parameter(name, bool(pv.bool_value), type_=ParameterType.BOOL)
    if t == int(ParameterType.INTEGER):
        return Parameter(name, int(pv.integer_value), type_=ParameterType.INTEGER)
    if t == int(ParameterType.DOUBLE):
        return Parameter(name, float(pv.double_value), type_=ParameterType.DOUBLE)
    if t == int(ParameterType.STRING):
        return Parameter(name, str(pv.string_value), type_=ParameterType.STRING)
    if t == int(ParameterType.BYTE_ARRAY):
        return Parameter(name, bytes(pv.byte_array_value), type_=ParameterType.BYTE_ARRAY)
    if t == int(ParameterType.BOOL_ARRAY):
        return Parameter(name, [bool(x) for x in pv.bool_array_value], type_=ParameterType.BOOL_ARRAY)
    if t == int(ParameterType.INTEGER_ARRAY):
        return Parameter(name, [int(x) for x in pv.integer_array_value], type_=ParameterType.INTEGER_ARRAY)
    if t == int(ParameterType.DOUBLE_ARRAY):
        return Parameter(name, [float(x) for x in pv.double_array_value], type_=ParameterType.DOUBLE_ARRAY)
    if t == int(ParameterType.STRING_ARRAY):
        return Parameter(name, [str(x) for x in pv.string_array_value], type_=ParameterType.STRING_ARRAY)
    raise InvalidArgumentError(f"Unsupported ROS ParameterValue type id: {t}")


def _flatten_ros_parameters(mapping: dict[str, Any], prefix: str = "") -> dict[str, Any]:
    out: dict[str, Any] = {}
    for key, value in mapping.items():
        if not isinstance(key, str) or not key:
            raise InvalidArgumentError("Parameter key must be a non-empty string")
        full = f"{prefix}.{key}" if prefix else key
        if isinstance(value, dict):
            if not value:
                raise InvalidArgumentError(f"Empty parameter mapping at '{full}' is unsupported")
            out.update(_flatten_ros_parameters(value, full))
        else:
            out[full] = value
    return out


def load_parameter_file(path: str, node_fqn: str) -> tuple[Parameter, ...]:
    """Load ROS 2 parameter YAML for normalized node_fqn (/** merged then exact fqn)."""
    import pathlib
    import yaml
    from .exceptions import UnsupportedError

    fqn = _normalize_node_fqn(node_fqn)
    raw = yaml.safe_load(pathlib.Path(path).read_text(encoding="utf-8"))
    if raw is None:
        return ()
    if not isinstance(raw, dict):
        raise InvalidArgumentError("Parameter YAML root must be a mapping")

    merged: dict[str, Any] = {}
    candidates = ["/**", fqn, fqn.lstrip("/")]
    for key in candidates:
        section = raw.get(key)
        if section is None:
            continue
        if not isinstance(section, dict) or "ros__parameters" not in section:
            raise InvalidArgumentError(f"Section '{key}' must contain 'ros__parameters'")
        rp = section["ros__parameters"]
        if rp is None:
            continue
        if not isinstance(rp, dict):
            raise InvalidArgumentError(f"'{key}.ros__parameters' must be a mapping")
        merged.update(_flatten_ros_parameters(rp))

    params: list[Parameter] = []
    for name in sorted(merged.keys()):
        val = merged[name]
        if val is None:
            raise UnsupportedError(f"Unsupported null parameter value for '{name}'")
        params.append(Parameter(name, val))
    return tuple(params)


def format_parameter_file(node_fqn: str, parameters: list[Parameter]) -> str:
    """Format parameters deterministically as ROS 2 YAML for normalized node_fqn."""
    import yaml
    from .exceptions import UnsupportedError

    fqn = _normalize_node_fqn(node_fqn)
    ros_params: dict[str, Any] = {}
    for p in sorted(parameters, key=lambda item: item.name):
        if p.type_ == ParameterType.NOT_SET:
            raise UnsupportedError(f"Cannot dump NOT_SET parameter '{p.name}'")
        val = p.value
        if p.type_ == ParameterType.BYTE_ARRAY:
            val = list(bytes(val))
        ros_params[p.name] = val
    doc = {fqn: {"ros__parameters": ros_params}}
    return yaml.safe_dump(doc, sort_keys=True, allow_unicode=True)


class AsyncParametersClient:
    """Public remote ROS 2 Parameter Client over the six rcl_interfaces services."""

    def __init__(self, node: Any, remote_node_name: str) -> None:
        from rcl_interfaces_dclpy import msg as rcl_msg, srv as rcl_srv
        from .qos import qos_profile_parameters

        self._node = node
        self.context = node.context
        self._closed = False
        self._remote = _normalize_node_fqn(remote_node_name)
        self._rcl_msg = rcl_msg
        self._rcl_srv = rcl_srv
        self._list_client = node.create_client(
            rcl_srv.ListParameters, f"{self._remote}/list_parameters", qos_profile=qos_profile_parameters
        )
        self._get_client = node.create_client(
            rcl_srv.GetParameters, f"{self._remote}/get_parameters", qos_profile=qos_profile_parameters
        )
        self._get_types_client = node.create_client(
            rcl_srv.GetParameterTypes, f"{self._remote}/get_parameter_types", qos_profile=qos_profile_parameters
        )
        self._set_client = node.create_client(
            rcl_srv.SetParameters, f"{self._remote}/set_parameters", qos_profile=qos_profile_parameters
        )
        self._set_atomic_client = node.create_client(
            rcl_srv.SetParametersAtomically,
            f"{self._remote}/set_parameters_atomically",
            qos_profile=qos_profile_parameters,
        )
        self._describe_client = node.create_client(
            rcl_srv.DescribeParameters, f"{self._remote}/describe_parameters", qos_profile=qos_profile_parameters
        )

    @property
    def remote_node_name(self) -> str:
        return self._remote

    def wait_for_service(self, timeout_sec: float | None = None) -> bool:
        return self.wait_for_services(timeout_sec=timeout_sec)

    def wait_for_services(self, timeout_sec: float | None = None) -> bool:
        import time

        deadline = None if timeout_sec is None else time.monotonic() + float(timeout_sec)
        for client in (
            self._list_client,
            self._get_client,
            self._get_types_client,
            self._set_client,
            self._set_atomic_client,
            self._describe_client,
        ):
            rem = None if deadline is None else max(0.0, deadline - time.monotonic())
            if not client.wait_for_service(timeout_sec=rem):
                return False
        return True

    def list_parameters(
        self, prefixes: Any = (), depth: int = 0
    ) -> Any:
        req = self._rcl_srv.ListParameters.Request()
        req.prefixes = list(prefixes or ())
        req.depth = int(depth)
        return self._list_client.call_async(req)

    def get_parameters(self, names: Any) -> Any:
        req = self._rcl_srv.GetParameters.Request()
        req.names = list(names)
        return self._get_client.call_async(req)

    def get_parameter_types(self, names: Any) -> Any:
        req = self._rcl_srv.GetParameterTypes.Request()
        req.names = list(names)
        return self._get_types_client.call_async(req)

    def set_parameters(self, parameters: Any) -> Any:
        req = self._rcl_srv.SetParameters.Request()
        req.parameters = [_param_to_ros_msg(p, self._rcl_msg) for p in parameters]
        return self._set_client.call_async(req)

    def set_parameters_atomically(self, parameters: Any) -> Any:
        req = self._rcl_srv.SetParametersAtomically.Request()
        req.parameters = [_param_to_ros_msg(p, self._rcl_msg) for p in parameters]
        return self._set_atomic_client.call_async(req)

    def describe_parameters(self, names: Any) -> Any:
        req = self._rcl_srv.DescribeParameters.Request()
        req.names = list(names)
        return self._describe_client.call_async(req)

    def close(self) -> None:
        self._closed = True
        for client in (
            self._list_client,
            self._get_client,
            self._get_types_client,
            self._set_client,
            self._set_atomic_client,
            self._describe_client,
        ):
            client.close()

    def is_closed(self) -> bool:
        return self._closed

    def wait_closed(self, timeout: float | None = None) -> bool:
        import time
        deadline = None if timeout is None else time.monotonic() + float(timeout)
        for client in (
            self._list_client,
            self._get_client,
            self._get_types_client,
            self._set_client,
            self._set_atomic_client,
            self._describe_client,
        ):
            rem = None if deadline is None else max(0.0, deadline - time.monotonic())
            if not client.wait_closed(rem):
                return False
        return True

    def shutdown_info(self) -> Any:
        return self.context.shutdown_info()


class ParameterEventPublisher:
    """Publishes rcl_interfaces/msg/ParameterEvent on /parameter_events for a Node."""

    def __init__(self, node: Any) -> None:
        from rcl_interfaces_dclpy import msg as rcl_msg
        from .qos import qos_profile_parameter_events

        self._node = node
        self._rcl_msg = rcl_msg
        self._pub = node.create_publisher(
            rcl_msg.ParameterEvent, "/parameter_events", qos_profile_parameter_events
        )

    def publish_change_set(self, changes: ParameterChangeSet) -> None:
        if self._pub.is_closed():
            return
        if not (changes.new_parameters or changes.changed_parameters or changes.deleted_parameters):
            return
        ev = self._rcl_msg.ParameterEvent()
        try:
            now = self._node.get_clock().now()
            ev.stamp.sec = int(now.nanoseconds // 1_000_000_000)
            ev.stamp.nanosec = int(now.nanoseconds % 1_000_000_000)
        except Exception:
            pass
        ev.node = self._node.get_fully_qualified_name()
        ev.new_parameters = [_param_to_ros_msg(p, self._rcl_msg) for p in changes.new_parameters]
        ev.changed_parameters = [_param_to_ros_msg(p, self._rcl_msg) for p in changes.changed_parameters]
        ev.deleted_parameters = [_param_to_ros_msg(p, self._rcl_msg) for p in changes.deleted_parameters]
        try:
            self._pub.publish(ev)
        except Exception:
            pass

    def close(self) -> None:
        self._pub.close()


class ParameterServices:
    """Expose a DCLPY Node's ParameterStore over the six standard ROS 2 parameter services."""

    def __init__(self, node: Any) -> None:
        from rcl_interfaces_dclpy import msg as rcl_msg, srv as rcl_srv
        from .qos import qos_profile_parameters

        self._node = node
        self._rcl_msg = rcl_msg
        existing = getattr(node, "_parameter_services", None)
        if existing is not None:
            self._services = list(existing._services)
            self._owns_services = False
            return
        self._owns_services = True
        fqn = _normalize_node_fqn(node.get_fully_qualified_name())
        self._services = [
            node.create_service(
                rcl_srv.ListParameters,
                f"{fqn}/list_parameters",
                self._on_list,
                qos_profile=qos_profile_parameters,
            ),
            node.create_service(
                rcl_srv.GetParameters,
                f"{fqn}/get_parameters",
                self._on_get,
                qos_profile=qos_profile_parameters,
            ),
            node.create_service(
                rcl_srv.GetParameterTypes,
                f"{fqn}/get_parameter_types",
                self._on_get_types,
                qos_profile=qos_profile_parameters,
            ),
            node.create_service(
                rcl_srv.SetParameters,
                f"{fqn}/set_parameters",
                self._on_set,
                qos_profile=qos_profile_parameters,
            ),
            node.create_service(
                rcl_srv.SetParametersAtomically,
                f"{fqn}/set_parameters_atomically",
                self._on_set_atomic,
                qos_profile=qos_profile_parameters,
            ),
            node.create_service(
                rcl_srv.DescribeParameters,
                f"{fqn}/describe_parameters",
                self._on_describe,
                qos_profile=qos_profile_parameters,
            ),
        ]

    def _on_list(self, req: Any, resp: Any) -> Any:
        res = self._node.list_parameters(prefixes=list(req.prefixes), depth=int(req.depth))
        resp.result.names = list(res.names)
        resp.result.prefixes = list(res.prefixes)
        return resp

    def _on_get(self, req: Any, resp: Any) -> Any:
        vals = []
        for name in req.names:
            try:
                p = self._node.get_parameter(name)
                vals.append(_param_to_ros_msg(p, self._rcl_msg).value)
            except Exception:
                pv = self._rcl_msg.ParameterValue()
                pv.type = int(ParameterType.NOT_SET)
                vals.append(pv)
        resp.values = vals
        return resp

    def _on_get_types(self, req: Any, resp: Any) -> Any:
        types = []
        for name in req.names:
            try:
                p = self._node.get_parameter(name)
                types.append(int(p.type_))
            except Exception:
                types.append(int(ParameterType.NOT_SET))
        resp.types = types
        return resp

    def _on_set(self, req: Any, resp: Any) -> Any:
        results = []
        for item in req.parameters:
            sr = self._rcl_msg.SetParametersResult()
            try:
                param = _ros_value_to_param(item.name, item.value)
                r = self._node.set_parameters_atomically([param])
                sr.successful = bool(r.successful)
                sr.reason = str(r.reason)
            except Exception as exc:
                sr.successful = False
                sr.reason = str(exc)
            results.append(sr)
        resp.results = results
        return resp

    def _on_set_atomic(self, req: Any, resp: Any) -> Any:
        try:
            params = [_ros_value_to_param(item.name, item.value) for item in req.parameters]
            r = self._node.set_parameters_atomically(params)
            resp.result.successful = bool(r.successful)
            resp.result.reason = str(r.reason)
        except Exception as exc:
            resp.result.successful = False
            resp.result.reason = str(exc)
        return resp

    def _on_describe(self, req: Any, resp: Any) -> Any:
        descs = []
        for name in req.names:
            d = self._rcl_msg.ParameterDescriptor()
            d.name = name
            try:
                p = self._node.get_parameter(name)
                d.type = int(p.type_)
                nd = self._node.describe_parameter(name)
                d.description = nd.description
                d.additional_constraints = nd.additional_constraints
                d.read_only = bool(nd.read_only)
                d.dynamic_typing = bool(nd.dynamic_typing)
            except Exception:
                d.type = int(ParameterType.NOT_SET)
            descs.append(d)
        resp.descriptors = descs
        return resp

    def close(self) -> None:
        if getattr(self, "_owns_services", True):
            for srv in self._services:
                srv.close()
