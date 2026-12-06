"""Shared source-closure identity and official ROS2 IDL bundle generation."""

import importlib.util
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[3]


@pytest.fixture(
    params=[
        "dclpy/tools/interface_generator/generate.py",
        "dclcpp/tools/generate_cpp_providers.py",
    ]
)
def generator(request):
    name = "schema_generator_" + request.param.split("/")[0]
    spec = importlib.util.spec_from_file_location(name, REPO / request.param)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def test_dclschema1_reference_vector_and_line_normalization(generator):
    expected = "ce26949eb7c7447724f1ed75ff630201bb92bcd27db26c8c4af5c9d71c854979"
    assert (
        generator.compute_dclschema1_digest({"p/msg/T.idl": b"module p {};\r\n"})
        == expected
    )
    assert (
        generator.compute_dclschema1_digest({"p/msg/T.idl": b"module p {};\r"})
        == expected
    )


@pytest.mark.parametrize(
    "path", ["/x.idl", "p//T.idl", "p/./T.idl", "p/../T.idl", "p\\msg\\T.idl", ""]
)
def test_invalid_source_paths_are_rejected(generator, path):
    with pytest.raises(ValueError):
        generator.compute_dclschema1_digest({path: b"source"})


def test_explicit_unused_source_include_is_in_digest_and_bundle(generator, tmp_path):
    package_dir = tmp_path / "p"
    (package_dir / "msg").mkdir(parents=True)
    root = package_dir / "msg/T.idl"
    dependency = package_dir / "msg/Unused.idl"
    root.write_text(
        '#include "p/msg/Unused.idl"\nmodule p { module msg { struct T { long value; }; }; };\n'
    )
    dependency.write_text(
        "module p { module msg { struct Unused { long data; }; }; };\n"
    )
    package = generator.read_package(package_dir)
    loaded = {"p": package}
    message = package.messages["p::msg::T"]
    first = generator.digest_for_message(message, loaded)
    first_digest = first[0] if isinstance(first, tuple) else first
    name, encoding, text = generator.schema_bundle_for_message(message, loaded)
    assert name == "p/msg/T" and encoding == "ros2idl"
    assert text.count("=" * 80 + "\nIDL: ") == 2
    assert "IDL: p/msg/Unused\n" in text
    dependency.write_text(
        "module p { module msg { struct Unused { double data; }; }; };\n"
    )
    changed = generator.digest_for_message(message, loaded)
    changed_digest = changed[0] if isinstance(changed, tuple) else changed
    assert first_digest != changed_digest
    dependency.unlink()
    with pytest.raises(ValueError, match="Missing ROSIDL source"):
        generator.digest_for_message(message, loaded)
