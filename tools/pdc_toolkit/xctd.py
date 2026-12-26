"""XCTD (Xbox 360 XMemDecompressSegmentTD, magic 0x0FF512ED) decoder."""

from __future__ import annotations

import struct
from .lzx import LZXDecoder

XCTD_MAGIC = b"\x0f\xf5\x12\xed"


class XCTDError(Exception):
    pass


def is_xctd(data: bytes | bytearray | memoryview) -> bool:
    return len(data) >= 16 and bytes(data[:4]) == XCTD_MAGIC


def parse_header(data: bytes | bytearray | memoryview) -> dict:
    if not is_xctd(data):
        raise XCTDError("not an XCTD file")
    version, reserved, crc, flags = struct.unpack(">HHII", bytes(data[4:16]))
    segs = (flags >> 6) & 0xFFFF
    bps_code = (flags >> 22) & 3
    bits_per_size = (20, 32, 0, 0)[bps_code]
    block_size = 0x8000 << ((flags >> 4) & 3)
    window_bits = (flags & 0xF) + 15
    window_size = 1 << window_bits
    table_bits = 20 + (12 if (flags & 0x00C00000) else 0)
    table_words = ((table_bits * segs) + 31) >> 5
    return {
        "version": version,
        "reserved": reserved,
        "crc": crc,
        "flags": flags,
        "segments": segs,
        "bits_per_size": bits_per_size,
        "block_size": block_size,
        "window_bits": window_bits,
        "window_size": window_size,
        "table_bytes": table_words * 4,
    }


def parse_segment_sizes(data: bytes | bytearray | memoryview, hdr: dict) -> list[int]:
    segs = hdr["segments"]
    if segs == 0:
        return []
    table = bytes(data[16:16 + hdr["table_bytes"]])
    if len(table) < hdr["table_bytes"]:
        raise XCTDError("truncated size table")
    sizes: list[int] = []
    if hdr["bits_per_size"] == 32:
        for i in range(segs):
            sizes.append(struct.unpack_from(">I", table, i * 4)[0])
        return sizes
    bits = 0
    old = 0
    num = 0
    pos = 0
    for _ in range(segs):
        bits = (bits + 20) & 31
        if 0 < bits <= 20:
            num = struct.unpack_from(">I", table, pos)[0]
            pos += 4
        else:
            num = old
            old = 0
        if bits == 0:
            sizes.append(num & 0xFFFFFFFF)
            old = 0
        else:
            sz = ((num >> (32 - bits)) | (old << bits)) & 0xFFFFFFFF
            sizes.append(sz)
            old = num & ((1 << (32 - bits)) - 1)
    return sizes


def _parse_chunks(segment: bytes | bytearray | memoryview,
                  expected: int) -> list[tuple[int, bytes]]:
    chunks: list[tuple[int, bytes]] = []
    pos = 0
    n = len(segment)
    covered = 0
    while pos < n and covered < expected:
        if segment[pos] == 0xFF:
            if pos + 5 > n:
                raise XCTDError("truncated 5-byte chunk header")
            dst = (segment[pos + 1] << 8) | segment[pos + 2]
            src = (segment[pos + 3] << 8) | segment[pos + 4]
            pos += 5
        else:
            if pos + 2 > n:
                raise XCTDError("truncated 2-byte chunk header")
            dst = 0x8000
            src = (segment[pos] << 8) | segment[pos + 1]
            pos += 2
        if src == 0 or pos + src > n:
            raise XCTDError(f"invalid chunk source size {src} at {pos}")
        chunks.append((dst, bytes(segment[pos:pos + src])))
        pos += src
        covered += dst
    return chunks


def decompress_bytes(data: bytes | bytearray | memoryview, verify_magic: bool = False) -> bytes:
    if not is_xctd(data):
        raise XCTDError("not an XCTD file")
    hdr = parse_header(data)
    segs = hdr["segments"]
    if segs == 0:
        return bytes(data[16:])
    sizes = parse_segment_sizes(data, hdr)
    payload_off = 16 + hdr["table_bytes"]
    block_size = hdr["block_size"]
    out = bytearray()
    total = len(data)
    for si, usize in enumerate(sizes):
        start = payload_off if si == 0 else si * block_size
        end = total if si + 1 == segs else min(total, (si + 1) * block_size)
        if start >= total or end < start:
            raise XCTDError(f"segment {si} out of range")
        chunks = _parse_chunks(memoryview(data)[start:end], usize)
        if not chunks:
            raise XCTDError(f"segment {si} has no chunks")
        stream = b"".join(body for _, body in chunks)
        decoder = LZXDecoder(hdr["window_bits"])
        seg_out = decoder.decompress(stream, usize)
        out += seg_out
    if verify_magic and not out.startswith(b"Asura   "):
        raise XCTDError("decompressed payload does not start with 'Asura   '")
    return bytes(out)


def decompress_file(src_path: str, dst_path: str) -> None:
    with open(src_path, "rb") as f:
        data = f.read()
    if not is_xctd(data):
        raw = data
    else:
        raw = decompress_bytes(data)
    with open(dst_path, "wb") as f:
        f.write(raw)
