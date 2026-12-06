from example_interfaces_dclpy.srv import AddTwoInts
from rcl_interfaces_dclpy.msg import ParameterValue
from std_msgs_dclpy.msg import Int32MultiArray, MultiArrayDimension, String

from dclpy import Context


def test_provider_measure_counts_fixed_storage_and_dynamic_field_growth():
    context = Context(domain_id=187)
    try:
        def measure(cls, value):
            return context._bindings.snapshot(cls, value).measure()

        baseline = measure(String, String())
        # The inline C++ string object and dynamic upper bound both count;
        # this is deliberately distinct from the eight-byte empty CDR sample.
        assert baseline > 8
        assert measure(String, String(data="x" * 1000)) == baseline + 1000
        assert measure(String, String(data="中文")) == baseline + len("中文".encode("utf-8"))
        # Two C++ int64 fields occupy 16 bytes; CDR additionally has encapsulation.
        assert measure(AddTwoInts.Request, AddTwoInts.Request()) == 16
        parameter = ParameterValue()
        empty_parameter = measure(ParameterValue, parameter)
        parameter.bool_value = True
        assert measure(ParameterValue, parameter) == empty_parameter
        parameter.bool_array_value = [True]
        assert measure(ParameterValue, parameter) >= empty_parameter + 8
        array = Int32MultiArray()
        empty = measure(Int32MultiArray, array)
        array.data = [1, 2, 3]
        assert measure(Int32MultiArray, array) == empty + 12
        array.layout.dim = [MultiArrayDimension(label="x")]
        nested = measure(Int32MultiArray, array)
        assert nested > empty + 12
        dimensions = array.layout.dim
        dimensions[0].label = "x" * 501
        array.layout.dim = dimensions
        assert array.layout.dim[0].label == "x" * 501
        assert measure(Int32MultiArray, array) == nested + 500
    finally:
        context.shutdown(timeout=5)
