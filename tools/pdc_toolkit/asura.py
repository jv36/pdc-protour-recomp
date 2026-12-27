"""Helpers for Asura engine archives used by PDC Pro Tour.

Chunk IDs are stored byte-reversed on disk (e.g. ``TXTH`` -> ``HTXT``), numeric
chunk sizes/fields are big-endian unless noted, and RSFL pointer fields are
little-endian.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass

ASURA_MAGIC = b"Asura   "


class AsuraError(Exception):
    pass


@dataclass
class Chunk:
    offset: int
    raw_id: bytes
    size: int
    major: int
    minor: int

    @property
    def name(self) -> str:
        return self.raw_id[::-1].decode("latin1")

    @property
    def body_offset(self) -> int:
        return self.offset + 16

    @property
    def body_end(self) -> int:
        return self.offset + self.size


def iter_chunks(data: bytes | bytearray | memoryview) -> list[Chunk]:
    if bytes(data[:8]) != ASURA_MAGIC:
        raise AsuraError("not an Asura archive (missing 'Asura   ' magic)")
    chunks: list[Chunk] = []
    pos = 8
    n = len(data)
    while pos + 4 <= n:
        raw_id = bytes(data[pos:pos + 4])
        if raw_id == b"\0\0\0\0":
            break
        if pos + 16 > n:
            raise AsuraError(f"truncated chunk header at {pos:#x}")
        size, major, minor = struct.unpack_from(">III", data, pos + 4)
        if size < 16 or pos + size > n:
            raise AsuraError(f"invalid chunk size {size} at {pos:#x}")
        chunks.append(Chunk(pos, raw_id, size, major, minor))
        pos += size
    return chunks


def find_chunk(data: bytes | bytearray | memoryview, name: str) -> Chunk | None:
    for chunk in iter_chunks(data):
        if chunk.name == name:
            return chunk
    return None


def chunk_body(data: bytes | bytearray | memoryview, chunk: Chunk) -> bytes:
    return bytes(data[chunk.body_offset:chunk.body_end])


def read_cstr_aligned4(buf: bytes | bytearray | memoryview, pos: int) -> tuple[str, int]:
    start = pos
    n = len(buf)
    while pos < n and buf[pos] != 0:
        pos += 1
    if pos >= n:
        raise AsuraError("unterminated string")
    text = bytes(buf[start:pos]).decode("latin1")
    pos += 1
    while (pos - start) % 4:
        pos += 1
    return text, pos


def write_cstr_aligned4(text: str) -> bytes:
    raw = text.encode("latin1") + b"\0"
    pad = (-len(raw)) % 4
    return raw + b"\0" * pad


def hash31(text: str) -> int:
    value = 0
    for ch in text.lower().replace("\\", "/"):
        value = (value * 31 + ord(ch)) & 0xFFFFFFFF
    return value


@dataclass
class RsflEntry:
    name: str
    target_offset: int
    size: int
    flags: int


def parse_rsfl(data: bytes | bytearray | memoryview) -> list[RsflEntry]:
    chunk = find_chunk(data, "RSFL")
    if chunk is None:
        return []
    body = chunk_body(data, chunk)
    if len(body) < 4:
        return []
    count = struct.unpack_from(">I", body, 0)[0]
    pos = 4
    entries: list[RsflEntry] = []
    for _ in range(count):
        name, pos = read_cstr_aligned4(body, pos)
        if pos + 12 > len(body):
            break
        offset, size, flags = struct.unpack_from("<III", body, pos)
        pos += 12
        entries.append(RsflEntry(name, offset + chunk.size, size, flags))
    return entries


@dataclass
class RscfRef:
    chunk: Chunk
    name: str
    kind: int
    data_type: int
    data_size: int
    data_offset: int


def find_rscf(data: bytes | bytearray | memoryview, name: str,
              exact: bool = False) -> RscfRef | None:
    for chunk in iter_chunks(data):
        if chunk.name != "RSCF":
            continue
        if chunk.body_offset + 12 > len(data):
            continue
        kind, dtype, dsize = struct.unpack_from(">III", data, chunk.body_offset)
        name_start = chunk.body_offset + 12
        end = bytes(data).find(b"\0", name_start, min(chunk.body_end, name_start + 512))
        if end < 0:
            continue
        rname = bytes(data[name_start:end]).decode("latin1")
        if (rname == name) if exact else (rname.lower() == name.lower()):
            name_len = end - name_start + 1
            name_len = (name_len + 3) & ~3
            data_off = name_start + name_len
            return RscfRef(chunk, rname, kind, dtype, dsize, data_off)
    return None


def replace_rscf_payload(dst: bytearray, dst_name: str,
                         src: bytes | bytearray | memoryview, src_name: str) -> None:
    a = find_rscf(dst, dst_name)
    b = find_rscf(src, src_name)
    if a is None:
        raise AsuraError(f"RSCF resource not found in target: {dst_name!r}")
    if b is None:
        raise AsuraError(f"RSCF resource not found in source: {src_name!r}")
    if a.data_size != b.data_size:
        raise AsuraError(
            f"RSCF size mismatch for {dst_name!r}: target {a.data_size} != source {b.data_size}")
    if a.data_offset + a.data_size > len(dst):
        raise AsuraError(f"RSCF payload out of range: {dst_name!r}")
    src_bytes = bytes(src[b.data_offset:b.data_offset + b.data_size])
    dst[a.data_offset:a.data_offset + a.data_size] = src_bytes


# --------------------------------------------------------------------------- archive edits

def iter_rscf_resources(data: bytes | bytearray | memoryview) -> list[RscfRef]:
    """Return every RSCF resource in archive order."""
    result: list[RscfRef] = []
    for chunk in iter_chunks(data):
        if chunk.name != "RSCF" or chunk.body_offset + 12 > len(data):
            continue
        kind, dtype, dsize = struct.unpack_from(">III", data, chunk.body_offset)
        name_start = chunk.body_offset + 12
        end = bytes(data).find(b"\0", name_start, min(chunk.body_end, name_start + 512))
        if end < 0:
            continue
        rname = bytes(data[name_start:end]).decode("latin1")
        name_len = (end - name_start + 1 + 3) & ~3
        result.append(RscfRef(chunk, rname, kind, dtype, dsize, name_start + name_len))
    return result


def parse_raw_chunks(data: bytes | bytearray | memoryview):
    """Split an Asura archive into (chunks, tail): chunks are (pos, size, raw bytes)."""
    if bytes(data[:8]) != ASURA_MAGIC:
        raise AsuraError("not an Asura archive (missing 'Asura   ' magic)")
    chunks: list[tuple[int, int, bytes]] = []
    pos = 8
    n = len(data)
    while pos + 4 <= n:
        if bytes(data[pos:pos + 4]) == b"\0\0\0\0":
            break
        if pos + 16 > n:
            raise AsuraError(f"truncated chunk header at {pos:#x}")
        size = struct.unpack_from(">I", data, pos + 4)[0]
        if size < 16 or pos + size > n:
            raise AsuraError(f"invalid chunk size {size} at {pos:#x}")
        chunks.append((pos, size, bytes(data[pos:pos + size])))
        pos += size
    return chunks, bytes(data[pos:])


def rscf_raw_info(raw: bytes | bytearray | memoryview) -> tuple[int, int, int, str, int]:
    """Parse a raw RSCF chunk (header included): (kind, dtype, data_size, name, data_offset)."""
    if bytes(raw[:4]) != b"FCSR":
        raise AsuraError("not an RSCF chunk")
    kind, dtype, dsize = struct.unpack_from(">III", raw, 16)
    name_start = 28
    end = bytes(raw).find(b"\0", name_start, min(len(raw), name_start + 512))
    if end < 0:
        raise AsuraError("unterminated RSCF resource name")
    name = bytes(raw[name_start:end]).decode("latin1")
    name_len = (end - name_start + 1 + 3) & ~3
    data_off = name_start + name_len
    if data_off + dsize > len(raw):
        raise AsuraError(f"RSCF payload out of range: {name!r}")
    return kind, dtype, dsize, name, data_off


def build_rscf_chunk(template_raw: bytes, name: str, kind: int, dtype: int,
                     payload: bytes) -> bytes:
    major, minor = struct.unpack_from(">II", template_raw, 8)
    nb = name.encode("latin1") + b"\0"
    nb += b"\0" * ((-len(nb)) % 4)
    body = struct.pack(">III", kind, dtype, len(payload)) + nb + payload
    size = 16 + len(body)
    return b"FCSR" + struct.pack(">III", size, major, minor) + body


def replace_chunk_indices(data: bytes, replacements: dict[int, list[bytes]]) -> bytes:
    """Replace raw chunk indices (allowing resizes/renames) and fix RSFL target offsets."""
    chunks, tail = parse_raw_chunks(data)
    old_to_new: dict[int, int] = {}
    cur = 8
    for idx, (pos, size, _raw) in enumerate(chunks):
        repl = replacements.get(idx)
        if repl is not None:
            if repl:
                old_to_new[pos] = cur
            cur += sum(len(r) for r in repl)
        else:
            old_to_new[pos] = cur
            cur += size
    result = bytearray(b"Asura   ")
    for idx, (pos, size, raw) in enumerate(chunks):
        repl = replacements.get(idx)
        items = repl if repl is not None else [raw]
        for nr in items:
            if nr[:4] == b"LFSR":  # RSFL chunk id reversed on disk
                body = bytearray(nr[16:])
                count = struct.unpack_from(">I", body, 0)[0]
                p = 4
                for _ in range(count):
                    z = body.find(b"\0", p)
                    if z < 0:
                        raise AsuraError("truncated RSFL entry")
                    p = z + 1
                    while p % 4:
                        p += 1
                    stored, _sz, _flags = struct.unpack_from("<III", body, p)
                    old_target = stored + size
                    if old_target not in old_to_new:
                        raise AsuraError(
                            f"RSFL target {old_target:#x} was removed or is not a chunk start")
                    new_stored = old_to_new[old_target] - len(nr)
                    struct.pack_into("<I", body, p, new_stored)
                    p += 12
                nr = nr[:16] + bytes(body)
            result += nr
    result += tail
    return bytes(result)


def replace_rscf_payload_resized(data: bytes, name: str, payload: bytes,
                                 keep_name: bool = True,
                                 new_name: str | None = None) -> bytes:
    """Replace an RSCF payload, resizing the archive and fixing RSFL offsets if needed."""
    chunks, _tail = parse_raw_chunks(data)
    target_idx = None
    for idx, (pos, size, raw) in enumerate(chunks):
        if raw[:4] != b"FCSR":
            continue
        _kind, _dtype, _dsize, rname, _off = rscf_raw_info(raw)
        if rname.lower() == name.lower():
            target_idx = idx
            break
    if target_idx is None:
        raise AsuraError(f"RSCF resource not found: {name!r}")
    _pos, _size, raw = chunks[target_idx]
    kind, dtype, _dsize, rname, _off = rscf_raw_info(raw)
    out_name = rname if keep_name else (new_name if new_name is not None else rname)
    new_raw = build_rscf_chunk(raw, out_name, kind, dtype, payload)
    return replace_chunk_indices(data, {target_idx: [new_raw]})


class HText:
    """Editable view of an HTXT localized-text chunk (Text/Menu|Network)."""

    def __init__(self, file_data: bytearray):
        self.original = bytes(file_data)
        chunks = iter_chunks(file_data)
        if not chunks or chunks[0].name != "HTXT":
            raise AsuraError("expected a single HTXT chunk at the start of the archive")
        self.chunk = chunks[0]
        body = chunk_body(file_data, self.chunk)
        if len(body) < 12:
            raise AsuraError("truncated HTXT body")
        self.count, self.dummy1, self.size1 = struct.unpack_from(">III", body, 0)
        self.entries: list[tuple[int, str]] = []
        pos = 12
        for _ in range(self.count):
            if pos + 8 > len(body):
                raise AsuraError("truncated HTXT entry")
            eid, chars = struct.unpack_from(">II", body, pos)
            pos += 8
            raw = body[pos:pos + chars * 2]
            pos += chars * 2
            if pos % 4:
                pos += 4 - (pos % 4)
            text = raw.decode("utf-16-be", errors="replace").rstrip("\0")
            self.entries.append((eid, text))
        trailer_start = pos
        self.trailer = bytes(body[trailer_start:])
        # Trailer: AString4 table name, u32 key-bytes length, then NUL-separated keys.
        table_name, tpos = read_cstr_aligned4(self.trailer, 0)
        self.table_name = table_name
        if tpos + 4 > len(self.trailer):
            raise AsuraError("truncated HTXT key table header")
        key_bytes = struct.unpack_from(">I", self.trailer, tpos)[0]
        keys_blob = self.trailer[tpos + 4:tpos + 4 + key_bytes]
        self.keys = [part.decode("latin1") for part in keys_blob.split(b"\0") if part]
        if len(self.keys) != len(self.entries):
            raise AsuraError(
                f"HTXT key count ({len(self.keys)}) does not match entry count ({len(self.entries)})")
        self.trailer_tail = bytes(file_data[self.chunk.body_end:])

    @classmethod
    def from_bytes(cls, data: bytes | bytearray) -> "HText":
        return cls(bytearray(data))

    def _key_index(self, key: str) -> tuple[int, str]:
        lowered = key.lower()
        for idx, k in enumerate(self.keys):
            if k.lower() == lowered:
                return idx, k
        return -1, key

    def get_text(self, key: str) -> str:
        idx, _ = self._key_index(key)
        if idx < 0 or idx >= len(self.entries):
            raise AsuraError(f"text key not found: {key!r}")
        return self.entries[idx][1]

    def set_text(self, key: str, value: str) -> None:
        idx, _ = self._key_index(key)
        if idx < 0:
            raise AsuraError(f"text key not found: {key!r}")
        eid, _old = self.entries[idx]
        self.entries[idx] = (eid, value)

    def serialize(self) -> bytes:
        out_entries = bytearray()
        text_bytes = 0
        for eid, text in self.entries:
            encoded = text.encode("utf-16-be")
            # The original table counts the UTF-16 NUL terminator and pads the
            # character count to an even number so 8 + count*2 stays 4-aligned.
            chars = len(text) + 1
            if chars & 1:
                chars += 1
            payload = encoded + b"\0\0" * (chars - len(text))
            text_bytes += len(payload)
            out_entries += struct.pack(">II", eid, chars)
            out_entries += payload
        body = struct.pack(">III", len(self.entries), self.dummy1, text_bytes) + out_entries + self.trailer
        chunk_size = 16 + len(body)
        out = bytearray(ASURA_MAGIC)
        out += self.chunk.raw_id + struct.pack(">III", chunk_size, self.chunk.major, self.chunk.minor)
        out += body
        out += self.trailer_tail
        return bytes(out)


@dataclass
class AstsEntry:
    name: str
    dummy: int
    offset: int
    data: bytes


class AstsBank:
    """Editable view of an ASTS streaming-sound bank (e.g. StreamingSounds.asrBE)."""

    def __init__(self, file_data: bytes | bytearray):
        data = bytes(file_data)
        chunks = iter_chunks(data)
        if not chunks or chunks[0].name != "ASTS":
            raise AsuraError("expected a single ASTS chunk at the start of the archive")
        self.chunk = chunks[0]
        body = data[self.chunk.body_offset:self.chunk.body_end]
        if len(body) < 4:
            raise AsuraError("truncated ASTS body")
        count = struct.unpack_from(">I", body, 0)[0]
        pos = 4
        raw_entries: list[tuple[str, int, int, int]] = []
        for _ in range(count):
            name, pos = read_cstr_aligned4(body, pos)
            if pos + 9 > len(body):
                raise AsuraError("truncated ASTS entry")
            dummy = body[pos]
            size, off = struct.unpack_from(">II", body, pos + 1)
            pos += 9
            raw_entries.append((name, dummy, size, off))
        self.entries: list[AstsEntry] = []
        for name, dummy, size, off in raw_entries:
            if off + size > len(data):
                raise AsuraError(f"ASTS stream out of range: {name!r}")
            self.entries.append(AstsEntry(name, dummy, off, data[off:off + size]))
        self.tail = data[self.chunk.body_end:]

    def find(self, name: str) -> AstsEntry | None:
        wanted = name.replace("/", "\\").lower()
        for entry in self.entries:
            if entry.name.replace("/", "\\").lower() == wanted:
                return entry
        base = wanted.rsplit("\\", 1)[-1]
        for entry in self.entries:
            if entry.name.replace("/", "\\").lower().rsplit("\\", 1)[-1] == base:
                return entry
        return None

    def replace_payload(self, target_name: str, payload: bytes) -> None:
        entry = self.find(target_name)
        if entry is None:
            raise AsuraError(f"ASTS stream not found: {target_name!r}")
        entry.data = payload

    def copy_payload(self, target_name: str, source_name: str) -> None:
        src = self.find(source_name)
        if src is None:
            raise AsuraError(f"ASTS source stream not found: {source_name!r}")
        self.replace_payload(target_name, bytes(src.data))

    def serialize(self) -> bytes:
        table = bytearray(struct.pack(">I", len(self.entries)))
        for entry in self.entries:
            raw_name = write_cstr_aligned4(entry.name)
            table += raw_name
            table += bytes([entry.dummy & 0xFF])
            table += b"\0\0\0\0" + b"\0\0\0\0"  # placeholder size/offset
        entries_bytes = len(table) - 4
        payload_offset = 8 + 16 + 4 + entries_bytes
        out_table = bytearray(struct.pack(">I", len(self.entries)))
        payloads = bytearray()
        cursor = payload_offset
        for entry in self.entries:
            raw_name = write_cstr_aligned4(entry.name)
            out_table += raw_name
            out_table += bytes([entry.dummy & 0xFF])
            out_table += struct.pack(">II", len(entry.data), cursor)
            payloads += entry.data
            cursor += len(entry.data)
        body = bytes(out_table + payloads)
        chunk_size = 16 + len(body)
        out = bytearray(ASURA_MAGIC)
        out += self.chunk.raw_id + struct.pack(">III", chunk_size, self.chunk.major, self.chunk.minor)
        out += body
        out += self.tail
        return bytes(out)
