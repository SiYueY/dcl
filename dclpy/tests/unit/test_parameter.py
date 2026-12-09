import pytest

from dclpy import Parameter, ParameterType
from dclpy import Context
from dclpy.exceptions import InvalidArgumentError
from dclpy.node import Node


@pytest.mark.parametrize("value,kind", [
    (None, ParameterType.NOT_SET), (True, ParameterType.BOOL),
    (5, ParameterType.INTEGER), (0.5, ParameterType.DOUBLE),
    ("robot", ParameterType.STRING), (b"\x00\xff", ParameterType.BYTE_ARRAY),
    ([True, False], ParameterType.BOOL_ARRAY), ([1, 2], ParameterType.INTEGER_ARRAY),
    ([1.0, 2.0], ParameterType.DOUBLE_ARRAY), (["a", "b"], ParameterType.STRING_ARRAY),
])
def test_parameter_mapping(value, kind):
    parameter = Parameter("test", value)
    assert parameter.type_ == kind
    assert parameter.value == value


@pytest.mark.parametrize("value", [1 << 63, -(1 << 63) - 1, [1, True], [1, 1.0], [], [None]])
def test_invalid_parameter_values_are_rejected_before_native_access(value):
    with pytest.raises(InvalidArgumentError):
        Parameter("test", value)


def test_explicit_empty_array_and_snapshot():
    original = [1, 2]
    parameter = Parameter("test", original)
    original.append(3)
    assert parameter.value == [1, 2]
    result = parameter.value
    result.append(4)
    assert parameter.value == [1, 2]
    assert Parameter("empty", [], parameter_type=ParameterType.INTEGER_ARRAY).value == []
    with pytest.raises(InvalidArgumentError):
        Parameter("wrong", True, parameter_type=ParameterType.INTEGER)


def test_node_atomic_parameter_change_set_and_validation():
    context = Context(participant_name="dclpy-parameter-test")
    try:
        node = context.create_node("parameter_node")
        observed = []
        h = node.add_post_set_parameters_callback(observed.append)
        assert node.declare_parameter("enabled", False).value is False
        res = node.set_parameters_atomically([Parameter("enabled", True)])
        assert res.successful
        assert node.get_parameter("enabled").value is True
        node.undeclare_parameter("enabled")
        h.close()
        assert [p.name for p in observed[0].new_parameters] == ["enabled"]
        assert [p.name for p in observed[1].changed_parameters] == ["enabled"]
        assert [p.name for p in observed[2].deleted_parameters] == ["enabled"]
    finally:
        context.shutdown()
