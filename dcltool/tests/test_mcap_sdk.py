"""Actual official SDK integrity coverage and bounded sequential file handling."""

import struct
from io import BytesIO

import pytest
from dcl_cli.mcap_io import (
    BoundedInput,
    McapFormatError,
    McapStream,
    McapUnsupportedError,
    ReadLimits,
)
from mcap.data_stream import RecordBuilder
from mcap.records import Channel, DataEnd, Footer, Header, Message, Schema
from mcap.writer import CompressionType, IndexType, Writer

PAYLOAD = b"\x00\x01\x00\x00payload-boundary"


def sdk_file(*, crc=True, chunked=False):
    out = BytesIO()
    writer = Writer(
        out,
        use_chunking=chunked,
        compression=CompressionType.NONE,
        index_types=IndexType.NONE,
        enable_crcs=True,
        enable_data_crcs=crc,
    )
    writer.start(profile="")
    schema = writer.register_schema("p/msg/T", "ros2idl", b"IDL definition")
    channel = writer.register_channel("/t", "cdr", schema, {"key": "value"})
    writer.add_message(channel, 100, PAYLOAD, 90)
    writer.finish()
    return out.getvalue()


def raw_records(records):
    # Corrupt fixtures are encoded with official record objects, not a second
    # production codec. Magic comes from an actual SDK-written file.
    magic = sdk_file()[:8]
    builder = RecordBuilder()
    for record in records:
        record.write(builder)
    return magic + bytes(builder.end()) + magic


def data_records():
    return [
        Header(profile="", library="fixture"),
        Schema(id=1, name="p/msg/T", encoding="ros2idl", data=b"IDL"),
        Channel(id=1, topic="/t", message_encoding="cdr", schema_id=1, metadata={}),
        Message(channel_id=1, sequence=0, log_time=1, publish_time=1, data=PAYLOAD),
    ]


def read(data, **limits):
    stream = McapStream(BytesIO(data), ReadLimits(**limits))
    records = list(stream.records())
    return stream, records


def test_official_writer_full_read_and_independent_reader():
    stream, records = read(sdk_file())
    assert any(
        isinstance(record, Message) and record.data == PAYLOAD for record in records
    )
    assert stream.integrity["complete"] is True
    assert stream.integrity["data_crc"] == "validated_by_sdk"
    from mcap.reader import NonSeekingReader

    independent = NonSeekingReader(BytesIO(sdk_file()), validate_crcs=True)
    assert next(independent.iter_messages())[2].data == PAYLOAD


def test_data_crc_is_checked_after_prior_message_can_be_consumed():
    data = bytearray(sdk_file())
    data[data.index(PAYLOAD) + 5] ^= 1
    stream = McapStream(BytesIO(data))
    delivered = 0
    with pytest.raises(McapFormatError, match="crc validation failed"):
        for record in stream.records():
            delivered += isinstance(record, Message)
    assert delivered == 1 and stream.integrity["complete"] is False
    # Metadata preflight deliberately does not claim this CRC layer.
    preflight = McapStream(BytesIO(data), validate_crcs=False)
    list(preflight.records())
    assert preflight.integrity["data_crc"] == "absent"


def test_summary_crc_limitation_is_explicit_and_reproduced():
    data = bytearray(sdk_file())
    data[-12] ^= 1  # Footer Summary CRC, followed by terminal magic.
    stream, _ = read(data)
    assert stream.integrity["complete"]
    assert stream.integrity["summary_crc"] == "not_checked_by_sdk"


def test_missing_crc_is_not_reported_as_validated():
    stream, _ = read(sdk_file(crc=False))
    assert stream.integrity["data_crc"] == "absent"


@pytest.mark.parametrize(
    "change", ["start_magic", "end_magic", "truncated", "trailing"]
)
def test_magic_truncation_and_trailing_bytes(change):
    data = bytearray(sdk_file())
    if change == "start_magic":
        data[0] ^= 1
    elif change == "end_magic":
        data[-1] ^= 1
    elif change == "truncated":
        data = data[:-5]
    else:
        data += b"illegal"
    with pytest.raises(McapFormatError):
        read(data)


@pytest.mark.parametrize(
    "case",
    [
        "duplicate_header",
        "duplicate_data_end",
        "no_data_end",
        "data_after_end",
        "missing_footer",
        "unknown_channel",
        "conflicting_definition",
    ],
)
def test_observable_record_structure_and_references(case):
    records = data_records()
    if case == "duplicate_header":
        records.insert(1, Header(profile="", library="duplicate"))
    if case == "unknown_channel":
        records[-1].channel_id = 9
    if case == "conflicting_definition":
        records.insert(2, Schema(id=1, name="other", encoding="ros2idl", data=b"IDL"))
    if case != "no_data_end":
        records.append(DataEnd(data_section_crc=0))
    if case == "duplicate_data_end":
        records.append(DataEnd(data_section_crc=0))
    if case == "data_after_end":
        records.append(
            Message(channel_id=1, sequence=0, log_time=2, publish_time=2, data=PAYLOAD)
        )
    if case != "missing_footer":
        records.append(Footer(summary_start=0, summary_offset_start=0, summary_crc=0))
    with pytest.raises(McapFormatError):
        read(raw_records(records))


def test_chunks_are_rejected_without_decompression(monkeypatch):
    import mcap.stream_reader

    def forbidden(*args, **kwargs):
        raise AssertionError("decompression entered")

    monkeypatch.setattr(mcap.stream_reader, "_get_chunk_data", forbidden)
    with pytest.raises(McapUnsupportedError, match="Chunked"):
        read(sdk_file(chunked=True))


@pytest.mark.parametrize(
    "limit",
    [
        dict(record_bytes=12),
        dict(sample_bytes=4),
        dict(schema_bytes=2),
        dict(definitions=1),
        dict(cache_bytes=2),
        dict(file_bytes=8),
    ],
)
def test_resource_boundaries(limit):
    with pytest.raises(McapFormatError):
        read(sdk_file(), **limit)


def test_nested_length_cannot_request_huge_read():
    records = data_records()
    builder = RecordBuilder()
    records[0].write(builder)
    prefix = bytes(builder.end())
    records[1].write(builder)
    schema = bytearray(builder.end())
    schema[11:15] = struct.pack("<I", 0xFFFFFFFF)  # Malformed schema name length.
    magic = sdk_file()[:8]
    with pytest.raises(McapFormatError, match="read request"):
        read(magic + prefix + schema + magic)


@pytest.mark.parametrize("summary", [False, True])
def test_unknown_opcode_is_skipped_by_official_sdk(summary):
    class Unknown:
        def write(self, builder):
            builder.start_record(0x7F)
            builder.write(b"opaque")
            builder.finish_record()

    header = Header(profile="", library="fixture")
    data_end = DataEnd(data_section_crc=0)
    summary_start = 0
    if summary:
        builder = RecordBuilder()
        header.write(builder)
        data_end.write(builder)
        summary_start = 8 + len(builder.end())
    footer = Footer(summary_start=summary_start, summary_offset_start=0, summary_crc=0)
    records = (
        [header, data_end, Unknown(), footer]
        if summary
        else [header, Unknown(), data_end, footer]
    )
    stream, got = read(raw_records(records))
    assert [type(record).__name__ for record in got] == ["Header", "DataEnd", "Footer"]
    assert stream.integrity["unknown_opcodes"] == "skipped_by_sdk"


def test_unbounded_io_request_is_refused():
    bounded = BoundedInput(BytesIO(sdk_file()), ReadLimits())
    with pytest.raises(McapFormatError):
        bounded.read()
