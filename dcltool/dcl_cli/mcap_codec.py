"""Standard MCAP 0.1 binary reader/writer with full CRC32 verification (zero private opcodes)."""
from __future__ import annotations

import hashlib
import os
import struct
import zlib
from dataclasses import dataclass, field
from typing import Any, BinaryIO

from dclpy.exceptions import InvalidArgumentError, MiddlewareError

MCAP_MAGIC = b"\x89MCAP0\r\n"

OP_HEADER = 0x01
OP_FOOTER = 0x02
OP_SCHEMA = 0x03
OP_CHANNEL = 0x04
OP_MESSAGE = 0x05
OP_CHUNK = 0x06
OP_MESSAGE_INDEX = 0x07
OP_CHUNK_INDEX = 0x08
OP_ATTACHMENT = 0x09
OP_ATTACHMENT_INDEX = 0x0A
OP_STATISTICS = 0x0B
OP_METADATA = 0x0C
OP_METADATA_INDEX = 0x0D
OP_SUMMARY_OFFSET = 0x0E
OP_DATA_END = 0x0F

_KNOWN_OPCODES = frozenset(range(0x01, 0x10))


class McapFormatError(MiddlewareError):
    """Raised when an MCAP file is malformed, truncated, or fails CRC/digest verification."""


def _pack_str(value: str) -> bytes:
    raw = value.encode("utf-8")
    return struct.pack("<I", len(raw)) + raw


def _pack_bytes(value: bytes) -> bytes:
    return struct.pack("<I", len(value)) + value


def _pack_map(mapping: dict[str, str]) -> bytes:
    parts = []
    for k in sorted(mapping.keys()):
        parts.append(_pack_str(str(k)))
        parts.append(_pack_str(str(mapping[k])))
    body = b"".join(parts)
    return struct.pack("<I", len(body)) + body


def _unpack_str(buf: memoryview, offset: int) -> tuple[str, int]:
    if offset + 4 > len(buf):
        raise McapFormatError("Truncated MCAP string length")
    (length,) = struct.unpack_from("<I", buf, offset)
    offset += 4
    if offset + length > len(buf):
        raise McapFormatError("Truncated MCAP string payload")
    try:
        text = bytes(buf[offset : offset + length]).decode("utf-8")
    except UnicodeDecodeError as exc:
        raise McapFormatError(f"Invalid UTF-8 in MCAP string: {exc}") from exc
    return text, offset + length


def _unpack_bytes(buf: memoryview, offset: int) -> tuple[bytes, int]:
    if offset + 4 > len(buf):
        raise McapFormatError("Truncated MCAP bytes length")
    (length,) = struct.unpack_from("<I", buf, offset)
    offset += 4
    if offset + length > len(buf):
        raise McapFormatError("Truncated MCAP bytes payload")
    return bytes(buf[offset : offset + length]), offset + length


def _unpack_map(buf: memoryview, offset: int) -> tuple[dict[str, str], int]:
    if offset + 4 > len(buf):
        raise McapFormatError("Truncated MCAP map length")
    (byte_len,) = struct.unpack_from("<I", buf, offset)
    offset += 4
    end = offset + byte_len
    if end > len(buf):
        raise McapFormatError("Truncated MCAP map payload")
    out: dict[str, str] = {}
    while offset < end:
        k, offset = _unpack_str(buf, offset)
        v, offset = _unpack_str(buf, offset)
        out[k] = v
    if offset != end:
        raise McapFormatError("MCAP map length mismatch")
    return out, end


@dataclass(frozen=True)
class McapHeader:
    profile: str
    library: str


@dataclass(frozen=True)
class McapSchema:
    id: int
    name: str
    encoding: str
    data: bytes


@dataclass(frozen=True)
class McapChannel:
    id: int
    schema_id: int
    topic: str
    message_encoding: str
    metadata: dict[str, str]


@dataclass(frozen=True)
class McapMessage:
    channel_id: int
    sequence: int
    log_time: int
    publish_time: int
    data: bytes


@dataclass(frozen=True)
class McapAttachment:
    log_time: int
    create_time: int
    name: str
    media_type: str
    data: bytes


@dataclass(frozen=True)
class McapMetadata:
    name: str
    metadata: dict[str, str]


@dataclass
class McapFileContents:
    path: str
    file_identity: tuple[int, int, int, int]
    file_sha256: str
    header: McapHeader
    schemas: dict[int, McapSchema] = field(default_factory=dict)
    channels: dict[int, McapChannel] = field(default_factory=dict)
    attachments: list[McapAttachment] = field(default_factory=list)
    metadata_records: list[McapMetadata] = field(default_factory=list)
    messages: list[McapMessage] = field(default_factory=list)


class McapWriter:
    """Standard MCAP 0.1 streaming writer with DataEnd, Attachment, and Summary CRC32."""

    def __init__(self, stream: BinaryIO, *, profile: str, library: str) -> None:
        self._stream = stream
        self._data_crc = 0
        self._bytes_written = 0
        self._finished = False
        self._schemas: dict[int, McapSchema] = {}
        self._channels: dict[int, McapChannel] = {}
        self._attachment_count = 0
        self._metadata_count = 0
        self._message_count = 0
        self._min_log_time = 0
        self._max_log_time = 0
        self._channel_message_counts: dict[int, int] = {}
        self._next_schema_id = 1
        self._next_channel_id = 1
        self._pending_metadata: list[McapMetadata] = []

        self._write_data_raw(MCAP_MAGIC)
        body = _pack_str(profile) + _pack_str(library)
        self._write_data_record(OP_HEADER, body)

    @property
    def bytes_written(self) -> int:
        return self._bytes_written

    def _write_data_raw(self, raw: bytes) -> None:
        self._stream.write(raw)
        self._data_crc = zlib.crc32(raw, self._data_crc) & 0xFFFFFFFF
        self._bytes_written += len(raw)

    def _write_data_record(self, opcode: int, body: bytes) -> None:
        header = struct.pack("<BQ", opcode, len(body))
        self._write_data_raw(header)
        if body:
            self._write_data_raw(body)

    def register_schema(self, name: str, encoding: str, data: bytes) -> int:
        sid = self._next_schema_id
        self._next_schema_id += 1
        schema = McapSchema(id=sid, name=name, encoding=encoding, data=data)
        self._schemas[sid] = schema
        body = struct.pack("<H", sid) + _pack_str(name) + _pack_str(encoding) + _pack_bytes(data)
        self._write_data_record(OP_SCHEMA, body)
        return sid

    def register_channel(
        self,
        topic: str,
        message_encoding: str,
        schema_id: int,
        metadata: dict[str, str],
    ) -> int:
        cid = self._next_channel_id
        self._next_channel_id += 1
        ch = McapChannel(
            id=cid,
            schema_id=schema_id,
            topic=topic,
            message_encoding=message_encoding,
            metadata=dict(metadata),
        )
        self._channels[cid] = ch
        body = (
            struct.pack("<HH", cid, schema_id)
            + _pack_str(topic)
            + _pack_str(message_encoding)
            + _pack_map(metadata)
        )
        self._write_data_record(OP_CHANNEL, body)
        return cid

    def add_attachment(
        self,
        *,
        log_time: int,
        create_time: int,
        name: str,
        media_type: str,
        data: bytes,
    ) -> None:
        pre_crc = (
            struct.pack("<QQ", log_time, create_time)
            + _pack_str(name)
            + _pack_str(media_type)
            + struct.pack("<Q", len(data))
            + data
        )
        crc = zlib.crc32(pre_crc) & 0xFFFFFFFF
        body = pre_crc + struct.pack("<I", crc)
        self._write_data_record(OP_ATTACHMENT, body)
        self._attachment_count += 1

    def add_metadata(self, name: str, metadata: dict[str, str]) -> None:
        rec = McapMetadata(name=name, metadata=dict(metadata))
        self._pending_metadata.append(rec)
        body = _pack_str(name) + _pack_map(metadata)
        self._write_data_record(OP_METADATA, body)
        self._metadata_count += 1

    def add_message(
        self,
        *,
        channel_id: int,
        sequence: int,
        log_time: int,
        publish_time: int,
        data: bytes,
    ) -> None:
        body = (
            struct.pack("<HIQQ", channel_id, sequence & 0xFFFFFFFF, log_time, publish_time)
            + data
        )
        self._write_data_record(OP_MESSAGE, body)
        if self._message_count == 0:
            self._min_log_time = log_time
            self._max_log_time = log_time
        else:
            if log_time < self._min_log_time:
                self._min_log_time = log_time
            if log_time > self._max_log_time:
                self._max_log_time = log_time
        self._message_count += 1
        self._channel_message_counts[channel_id] = (
            self._channel_message_counts.get(channel_id, 0) + 1
        )

    def finish(self) -> None:
        if self._finished:
            return
        self._finished = True
        # 1. DataEnd record (not included in data_section_crc)
        data_end_body = struct.pack("<I", self._data_crc)
        data_end_raw = struct.pack("<BQ", OP_DATA_END, len(data_end_body)) + data_end_body
        self._stream.write(data_end_raw)
        self._bytes_written += len(data_end_raw)

        # 2. Summary section (Schemas + Channels + Statistics)
        summary_start = self._bytes_written
        summary_crc = 0

        def write_summary(raw: bytes) -> None:
            nonlocal summary_crc
            self._stream.write(raw)
            summary_crc = zlib.crc32(raw, summary_crc) & 0xFFFFFFFF
            self._bytes_written += len(raw)

        def write_summary_rec(op: int, body: bytes) -> None:
            write_summary(struct.pack("<BQ", op, len(body)) + body)

        for sid in sorted(self._schemas):
            s = self._schemas[sid]
            write_summary_rec(
                OP_SCHEMA,
                struct.pack("<H", s.id)
                + _pack_str(s.name)
                + _pack_str(s.encoding)
                + _pack_bytes(s.data),
            )
        for cid in sorted(self._channels):
            c = self._channels[cid]
            write_summary_rec(
                OP_CHANNEL,
                struct.pack("<HH", c.id, c.schema_id)
                + _pack_str(c.topic)
                + _pack_str(c.message_encoding)
                + _pack_map(c.metadata),
            )
        # Statistics record
        cm_parts = [
            struct.pack("<HQ", cid, cnt)
            for cid, cnt in sorted(self._channel_message_counts.items())
        ]
        cm_bytes = b"".join(cm_parts)
        stats_body = (
            struct.pack(
                "<QHIIIIQQ",
                self._message_count,
                len(self._schemas),
                len(self._channels),
                self._attachment_count,
                self._metadata_count,
                0,  # chunk_count
                self._min_log_time,
                self._max_log_time,
            )
            + struct.pack("<I", len(cm_bytes))
            + cm_bytes
        )
        write_summary_rec(OP_STATISTICS, stats_body)

        # 3. Footer (summary_crc covers everything from summary_start up to summary_crc field)
        footer_prefix = struct.pack("<BQ", OP_FOOTER, 20) + struct.pack(
            "<QQ", summary_start, 0
        )
        write_summary(footer_prefix)
        footer_tail = struct.pack("<I", summary_crc) + MCAP_MAGIC
        self._stream.write(footer_tail)
        self._bytes_written += len(footer_tail)


def read_and_verify_mcap_fd(fd: int, path: str) -> McapFileContents:
    """Read an already-opened MCAP file descriptor and strictly verify magic, opcodes, and all CRCs."""
    st = os.fstat(fd)
    file_identity = (int(st.st_dev), int(st.st_ino), int(st.st_size), int(st.st_mtime_ns))
    os.lseek(fd, 0, os.SEEK_SET)
    chunks: list[bytes] = []
    while True:
        chunk = os.read(fd, 1024 * 1024)
        if not chunk:
            break
        chunks.append(chunk)
    raw = b"".join(chunks)
    if len(raw) < len(MCAP_MAGIC) * 2 + 29:
        raise McapFormatError(f"MCAP file '{path}' is truncated")
    if not raw.startswith(MCAP_MAGIC) or not raw.endswith(MCAP_MAGIC):
        raise McapFormatError(f"MCAP file '{path}' missing valid start/end magic")

    file_sha256 = hashlib.sha256(raw).hexdigest()
    view = memoryview(raw)
    pos = len(MCAP_MAGIC)
    end_before_tail_magic = len(raw) - len(MCAP_MAGIC)

    header: McapHeader | None = None
    schemas: dict[int, McapSchema] = {}
    channels: dict[int, McapChannel] = {}
    attachments: list[McapAttachment] = []
    metadata_records: list[McapMetadata] = []
    messages: list[McapMessage] = []

    saw_data_end = False
    saw_footer = False
    data_end_offset = 0

    while pos < end_before_tail_magic:
        if pos + 9 > end_before_tail_magic:
            raise McapFormatError(f"Truncated record header at offset {pos} in '{path}'")
        opcode, rec_len = struct.unpack_from("<BQ", view, pos)
        if opcode not in _KNOWN_OPCODES:
            raise McapFormatError(
                f"Forbidden/unknown MCAP opcode 0x{opcode:02x} at offset {pos} in '{path}'"
            )
        body_start = pos + 9
        body_end = body_start + rec_len
        if body_end > end_before_tail_magic:
            raise McapFormatError(f"Truncated record body at offset {pos} in '{path}'")
        body = view[body_start:body_end]

        if not saw_data_end:
            if opcode == OP_HEADER:
                if header is not None:
                    raise McapFormatError("Duplicate MCAP Header record")
                prof, o = _unpack_str(body, 0)
                lib, o = _unpack_str(body, o)
                if o != len(body):
                    raise McapFormatError("Trailing bytes in MCAP Header")
                header = McapHeader(profile=prof, library=lib)
            elif opcode == OP_SCHEMA:
                if len(body) < 2:
                    raise McapFormatError("Truncated Schema record")
                (sid,) = struct.unpack_from("<H", body, 0)
                name, o = _unpack_str(body, 2)
                enc, o = _unpack_str(body, o)
                sdata, o = _unpack_bytes(body, o)
                if o != len(body):
                    raise McapFormatError("Trailing bytes in Schema record")
                schemas[sid] = McapSchema(id=sid, name=name, encoding=enc, data=sdata)
            elif opcode == OP_CHANNEL:
                if len(body) < 4:
                    raise McapFormatError("Truncated Channel record")
                cid, sid = struct.unpack_from("<HH", body, 0)
                topic, o = _unpack_str(body, 4)
                menc, o = _unpack_str(body, o)
                meta, o = _unpack_map(body, o)
                if o != len(body):
                    raise McapFormatError("Trailing bytes in Channel record")
                channels[cid] = McapChannel(
                    id=cid, schema_id=sid, topic=topic, message_encoding=menc, metadata=meta
                )
            elif opcode == OP_MESSAGE:
                if len(body) < 22:
                    raise McapFormatError("Truncated Message record")
                cid, seq, log_t, pub_t = struct.unpack_from("<HIQQ", body, 0)
                payload = bytes(body[22:])
                messages.append(
                    McapMessage(
                        channel_id=cid,
                        sequence=seq,
                        log_time=log_t,
                        publish_time=pub_t,
                        data=payload,
                    )
                )
            elif opcode == OP_ATTACHMENT:
                if len(body) < 16 + 4:
                    raise McapFormatError("Truncated Attachment record")
                log_t, create_t = struct.unpack_from("<QQ", body, 0)
                aname, o = _unpack_str(body, 16)
                mtype, o = _unpack_str(body, o)
                if o + 8 > len(body):
                    raise McapFormatError("Truncated Attachment data length")
                (dlen,) = struct.unpack_from("<Q", body, o)
                o += 8
                if o + dlen + 4 != len(body):
                    raise McapFormatError("Attachment length/CRC mismatch")
                adata = bytes(body[o : o + dlen])
                (recorded_crc,) = struct.unpack_from("<I", body, o + dlen)
                if recorded_crc != 0:
                    computed_crc = zlib.crc32(body[: o + dlen]) & 0xFFFFFFFF
                    if computed_crc != recorded_crc:
                        raise McapFormatError(
                            f"Attachment '{aname}' CRC32 mismatch "
                            f"(expected 0x{recorded_crc:08x}, got 0x{computed_crc:08x})"
                        )
                attachments.append(
                    McapAttachment(
                        log_time=log_t,
                        create_time=create_t,
                        name=aname,
                        media_type=mtype,
                        data=adata,
                    )
                )
            elif opcode == OP_METADATA:
                mname, o = _unpack_str(body, 0)
                mmap, o = _unpack_map(body, o)
                if o != len(body):
                    raise McapFormatError("Trailing bytes in Metadata record")
                metadata_records.append(McapMetadata(name=mname, metadata=mmap))
            elif opcode == OP_DATA_END:
                if len(body) != 4:
                    raise McapFormatError("Invalid DataEnd record length")
                (recorded_data_crc,) = struct.unpack_from("<I", body, 0)
                if recorded_data_crc != 0:
                    computed_data_crc = zlib.crc32(view[:pos]) & 0xFFFFFFFF
                    if computed_data_crc != recorded_data_crc:
                        raise McapFormatError(
                            f"MCAP data section CRC32 mismatch in '{path}' "
                            f"(expected 0x{recorded_data_crc:08x}, got 0x{computed_data_crc:08x})"
                        )
                saw_data_end = True
                data_end_offset = body_end
            elif opcode == OP_CHUNK:
                raise McapFormatError("Compressed chunks are not enabled in this DCL reader profile")
            elif opcode == OP_FOOTER:
                raise McapFormatError("Footer encountered before DataEnd")
        else:
            if opcode == OP_FOOTER:
                if len(body) != 20:
                    raise McapFormatError("Invalid Footer record length")
                summary_start, _summary_offset_start, recorded_summary_crc = struct.unpack_from(
                    "<QQI", body, 0
                )
                if summary_start != 0 and recorded_summary_crc != 0:
                    if summary_start < data_end_offset or summary_start > pos:
                        raise McapFormatError("Invalid Footer summary_start offset")
                    computed_summary_crc = (
                        zlib.crc32(view[summary_start : body_end - 4]) & 0xFFFFFFFF
                    )
                    if computed_summary_crc != recorded_summary_crc:
                        raise McapFormatError(
                            f"MCAP summary CRC32 mismatch in '{path}' "
                            f"(expected 0x{recorded_summary_crc:08x}, got 0x{computed_summary_crc:08x})"
                        )
                saw_footer = True
                if body_end != end_before_tail_magic:
                    raise McapFormatError("Trailing bytes after Footer before magic")
        pos = body_end

    if header is None:
        raise McapFormatError(f"MCAP file '{path}' missing Header record")
    if not saw_data_end or not saw_footer:
        raise McapFormatError(f"MCAP file '{path}' incomplete (missing DataEnd or Footer)")

    return McapFileContents(
        path=path,
        file_identity=file_identity,
        file_sha256=file_sha256,
        header=header,
        schemas=schemas,
        channels=channels,
        attachments=attachments,
        metadata_records=metadata_records,
        messages=messages,
    )


def verify_path_identity_unchanged(path: str, expected_identity: tuple[int, int, int, int]) -> None:
    """Detect TOCTOU path replacement or modification between preflight and execution."""
    try:
        st = os.stat(path)
    except OSError as exc:
        raise McapFormatError(f"File '{path}' disappeared during preflight/replay: {exc}") from exc
    current = (int(st.st_dev), int(st.st_ino), int(st.st_size), int(st.st_mtime_ns))
    if current != expected_identity:
        raise McapFormatError(
            f"TOCTOU violation: file '{path}' changed identity or content during replay"
        )
