"""Bounded sequential MCAP I/O through the official Python SDK.

The SDK validates DataEnd CRCs. Its StreamReader does not validate Summary
CRCs; callers must retain that qualification limit in integrity reports.
"""

from __future__ import annotations

import os
from dataclasses import dataclass
from typing import Any, BinaryIO, Iterator

from mcap.records import (
    Attachment,
    AttachmentIndex,
    Channel,
    Chunk,
    ChunkIndex,
    DataEnd,
    Footer,
    Header,
    Message,
    MessageIndex,
    Metadata,
    MetadataIndex,
    Schema,
    Statistics,
    SummaryOffset,
)
from mcap.stream_reader import StreamReader
from mcap.writer import CompressionType, IndexType, Writer


class McapFormatError(Exception):
    pass


class McapUnsupportedError(McapFormatError):
    pass


@dataclass(frozen=True)
class ReadLimits:
    record_bytes: int = 33554432
    sample_bytes: int = 16777216
    schema_bytes: int = 1048576
    definitions: int = 4096
    cache_bytes: int = 67108864
    file_bytes: int = 68719476736

    def __post_init__(self) -> None:
        if any(type(value) is not int or value <= 0 for value in vars(self).values()):
            raise ValueError("MCAP limits must be positive integers")


class BoundedInput:
    """Limit I/O requests and file extent without interpreting binary records."""

    def __init__(self, stream: BinaryIO, limits: ReadLimits) -> None:
        self.stream, self.limits = stream, limits
        start = stream.tell()
        stream.seek(0, os.SEEK_END)
        self.length = stream.tell()
        stream.seek(start)
        if start != 0 or self.length > limits.file_bytes:
            raise McapFormatError(
                "MCAP input exceeds file limit or is not positioned at start"
            )
        self.read_bytes = 0

    def read(self, length: int = -1) -> bytes:
        if length < 0 or length > self.limits.record_bytes:
            raise McapFormatError("SDK read request exceeds the bounded record limit")
        if length > self.length - self.stream.tell():
            raise McapFormatError("Truncated MCAP input or invalid nested length")
        if self.read_bytes + length > self.limits.file_bytes:
            raise McapFormatError("MCAP cumulative read limit exceeded")
        data = self.stream.read(length)
        if len(data) != length:
            raise McapFormatError("MCAP input changed or was truncated while reading")
        self.read_bytes += length
        return data

    def tell(self) -> int:
        return self.stream.tell()


class McapStream:
    def __init__(
        self,
        stream: BinaryIO,
        limits: ReadLimits = ReadLimits(),
        *,
        validate_crcs: bool = True,
    ) -> None:
        self.input = BoundedInput(stream, limits)
        self.validate_crcs = validate_crcs
        self.limits = limits
        self.schemas: dict[int, Schema] = {}
        self.channels: dict[int, Channel] = {}
        self.integrity = {
            "complete": False,
            "data_crc": "absent",
            "summary_crc": "not_checked_by_sdk",
            "unknown_opcodes": "skipped_by_sdk",
        }
        self._cache_bytes = 0
        self._used = False

    def _definition(self, record: Schema | Channel) -> None:
        if isinstance(record, Schema):
            cache: dict[int, Any] = self.schemas
            if not record.id or len(record.data) > self.limits.schema_bytes:
                raise McapFormatError("Invalid schema ID or schema size limit exceeded")
            if record.encoding not in {"ros2idl", "ros2msg", "omgidl"}:
                raise McapUnsupportedError(
                    f"Unsupported schema encoding: {record.encoding}"
                )
            record.data.decode("utf-8", errors="strict")
            size = (
                len(record.data)
                + len(record.name.encode())
                + len(record.encoding.encode())
            )
        else:
            cache = self.channels
            if not record.id or record.schema_id not in self.schemas:
                raise McapFormatError(
                    "Channel references an unknown schema or invalid ID"
                )
            if record.message_encoding != "cdr":
                raise McapUnsupportedError("Only CDR channels are supported")
            size = len(record.topic.encode()) + len(record.message_encoding.encode())
            size += sum(
                len(k.encode()) + len(v.encode()) for k, v in record.metadata.items()
            )
        previous = cache.get(record.id)
        if previous is not None:
            if previous != record:
                raise McapFormatError("Duplicate definition ID has conflicting content")
            return
        if len(self.schemas) + len(self.channels) >= self.limits.definitions:
            raise McapFormatError("MCAP definition count limit exceeded")
        if self._cache_bytes + size > self.limits.cache_bytes:
            raise McapFormatError("MCAP definition/metadata cache limit exceeded")
        cache[record.id] = record
        self._cache_bytes += size

    def records(self) -> Iterator[Any]:
        if self._used:
            raise McapFormatError("MCAP stream is single-pass")
        self._used = True
        phase = "header"
        data_end_position = 0
        summary_seen = False
        try:
            sdk = StreamReader(
                self.input,
                validate_crcs=self.validate_crcs,
                emit_chunks=True,
                record_size_limit=self.limits.record_bytes,
            )
            for record in sdk.records:
                if isinstance(record, Chunk):
                    # emit_chunks prevents SDK decompression before this check.
                    raise McapUnsupportedError(
                        "Chunked/compressed MCAP is outside initial V1"
                    )
                if phase == "header" and not isinstance(record, Header):
                    raise McapFormatError("First observable record must be Header")
                if isinstance(record, Header):
                    if phase != "header":
                        raise McapFormatError("Duplicate or out-of-order Header")
                    if record.profile:
                        raise McapUnsupportedError(
                            "Initial V1 requires an empty MCAP profile"
                        )
                    phase = "data"
                elif isinstance(record, DataEnd):
                    if phase != "data":
                        raise McapFormatError("Duplicate or out-of-order DataEnd")
                    phase = "summary"
                    data_end_position = self.input.tell()
                    if record.data_section_crc and self.validate_crcs:
                        self.integrity["data_crc"] = "validated_by_sdk"
                elif isinstance(record, Footer):
                    if phase != "summary":
                        raise McapFormatError(
                            "Footer requires exactly one preceding DataEnd"
                        )
                    expected = data_end_position if summary_seen else 0
                    # Unknown opcodes are not emitted by the SDK. A Summary
                    # made entirely of such records can still start at DataEnd.
                    allowed_starts = (
                        {expected} if summary_seen else {0, data_end_position}
                    )
                    if record.summary_start not in allowed_starts:
                        raise McapFormatError(
                            "Footer Summary offset disagrees with observed records"
                        )
                    if record.summary_offset_start and not (
                        expected <= record.summary_offset_start < self.input.tell()
                    ):
                        raise McapFormatError(
                            "Footer SummaryOffset position is outside Summary"
                        )
                    phase = "footer"
                elif isinstance(record, (Schema, Channel)):
                    if phase == "summary":
                        summary_seen = True
                        cache = (
                            self.schemas
                            if isinstance(record, Schema)
                            else self.channels
                        )
                        if record.id not in cache:
                            raise McapFormatError(
                                "Summary introduces a definition absent from Data"
                            )
                    self._definition(record)
                elif isinstance(record, Message):
                    if phase != "data" or record.channel_id not in self.channels:
                        raise McapFormatError(
                            "Message outside Data or references unknown channel"
                        )
                    if len(record.data) > self.limits.sample_bytes:
                        raise McapFormatError("MCAP sample limit exceeded")
                elif isinstance(
                    record, (Attachment, AttachmentIndex, ChunkIndex, MessageIndex)
                ):
                    raise McapUnsupportedError(
                        "Attachments and chunk/message indexes are outside initial V1"
                    )
                elif isinstance(record, Metadata):
                    if phase != "data":
                        raise McapFormatError("Metadata must be in Data section")
                elif isinstance(record, (Statistics, SummaryOffset, MetadataIndex)):
                    if phase != "summary":
                        raise McapFormatError("Summary record appears before DataEnd")
                    summary_seen = True
                else:
                    raise McapUnsupportedError(
                        f"Unsupported SDK record: {type(record).__name__}"
                    )
                yield record
            # StreamReader reads the terminal magic only when resumed after Footer.
            if phase != "footer" or self.input.tell() != self.input.length:
                raise McapFormatError("Incomplete MCAP or illegal trailing bytes")
            self.integrity["complete"] = True
        except McapFormatError:
            raise
        except Exception as exc:
            raise McapFormatError(
                f"Official MCAP reader rejected input: {exc}"
            ) from exc


def create_writer(stream: BinaryIO) -> Writer:
    writer = Writer(
        stream,
        use_chunking=False,
        compression=CompressionType.NONE,
        index_types=IndexType.NONE,
        enable_crcs=True,
        enable_data_crcs=True,
    )
    writer.start(profile="", library="dcl-cli/1.0.0; mcap-python/1.7.0")
    return writer
