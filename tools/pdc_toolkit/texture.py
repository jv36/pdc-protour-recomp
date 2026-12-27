"""Pure-Python DDS (DXT1/BC1, DXT5/BC3) and PNG helpers for the mod toolkit.

The game stores most diffuse and arena textures as DDS payloads inside RSCF resources
(``DDS `` header, 128 bytes, followed by DXT1 or DXT5 mip data).  This module can decode
those payloads to PNG, encode edited PNG/DDS files back to the exact same byte size, and
inspect DDS headers.  No third-party packages are required (PNG uses zlib from stdlib).

Limitations: 8-bit non-interlaced PNG (RGB/RGBA/grey/grey+alpha/palette, no 16-bit or
Adam7), DXT1/DXT5 DDS only.  Xbox 360 ``XPR2`` texture payloads (normal/reflection maps in
some assets) are listed but are not decoded/encoded here.
"""

from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass


class TextureError(Exception):
    pass


# --------------------------------------------------------------------------- DDS header

@dataclass
class DdsInfo:
    width: int
    height: int
    fourcc: str
    mips: int
    header_size: int
    data_size: int


def parse_dds_header(payload: bytes) -> DdsInfo:
    if len(payload) < 128 or payload[:4] != b"DDS ":
        raise TextureError("not a DDS payload")
    if struct.unpack_from("<I", payload, 4)[0] != 124:
        raise TextureError("unsupported DDS header size")
    height, width = struct.unpack_from("<II", payload, 12)
    mip_field = struct.unpack_from("<I", payload, 28)[0]
    fourcc = payload[84:88].decode("latin1")
    if fourcc not in ("DXT1", "DXT5"):
        raise TextureError(f"unsupported DDS format {fourcc!r} (only DXT1/DXT5)")
    mips = _infer_mip_count(width, height, fourcc, len(payload) - 128, mip_field)
    return DdsInfo(width, height, fourcc, mips, 128, len(payload) - 128)


def _level_size(w: int, h: int, fourcc: str) -> int:
    blocks = ((w + 3) // 4) * ((h + 3) // 4)
    return blocks * (16 if fourcc == "DXT5" else 8)


def _mip_dims(width: int, height: int):
    w, h = width, height
    while True:
        yield w, h
        if w == 1 and h == 1:
            break
        w = max(1, w // 2)
        h = max(1, h // 2)


def _infer_mip_count(width: int, height: int, fourcc: str, data_size: int,
                     header_mips: int) -> int:
    dims = list(_mip_dims(width, height))
    if header_mips > 1:
        count = min(header_mips, len(dims))
    else:
        count = 0
        total = 0
        for w, h in dims:
            total += _level_size(w, h, fourcc)
            count += 1
            if total >= data_size:
                break
    expected = sum(_level_size(w, h, fourcc) for w, h in dims[:count])
    if expected != data_size:
        raise TextureError(
            f"DDS payload size mismatch: {data_size} bytes for {width}x{height} "
            f"{fourcc} with {count} mip(s) (expected {expected})")
    return count


def describe_payload(payload: bytes) -> str:
    tag = payload[:4]
    if tag == b"DDS ":
        try:
            info = parse_dds_header(payload)
            return f"DDS {info.width}x{info.height} {info.fourcc} mips={info.mips}"
        except TextureError as exc:
            return f"DDS (invalid: {exc})"
    if tag == b"XPR2":
        return "XPR2 (Xbox 360 packed texture; read-only)"
    return f"unknown ({tag!r})"


# --------------------------------------------------------------------------- DXT decode

def _unpack565(c: int):
    r = (c >> 11) & 31
    g = (c >> 5) & 63
    b = c & 31
    return (r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)


def _decode_dxt_level(data: bytes, width: int, height: int, fourcc: str):
    rgba = bytearray(width * height * 4)
    bw = (width + 3) // 4
    bh = (height + 3) // 4
    dxt5 = fourcc == "DXT5"
    stride = 16 if dxt5 else 8
    pos = 0
    for by in range(bh):
        for bx in range(bw):
            blk = data[pos:pos + stride]
            pos += stride
            if dxt5:
                a0, a1 = blk[0], blk[1]
                if a0 > a1:
                    apal = [a0, a1] + [((7 - i) * a0 + i * a1) // 7 for i in range(1, 7)]
                else:
                    apal = [a0, a1] + [((5 - i) * a0 + i * a1) // 5 for i in range(1, 5)] + [0, 255]
                abits = int.from_bytes(blk[2:8], "little")
                c0, c1 = struct.unpack_from("<HH", blk, 8)
                cbits = int.from_bytes(blk[12:16], "little")
                p0, p1 = _unpack565(c0), _unpack565(c1)
                cpal = [p0, p1,
                        ((2 * p0[0] + p1[0]) // 3, (2 * p0[1] + p1[1]) // 3, (2 * p0[2] + p1[2]) // 3),
                        ((p0[0] + 2 * p1[0]) // 3, (p0[1] + 2 * p1[1]) // 3, (p0[2] + 2 * p1[2]) // 3)]
                alpha_mode = 0
            else:
                c0, c1 = struct.unpack_from("<HH", blk, 0)
                cbits = int.from_bytes(blk[4:8], "little")
                p0, p1 = _unpack565(c0), _unpack565(c1)
                if c0 > c1:
                    cpal = [p0, p1,
                            ((2 * p0[0] + p1[0]) // 3, (2 * p0[1] + p1[1]) // 3,
                             (2 * p0[2] + p1[2]) // 3),
                            ((p0[0] + 2 * p1[0]) // 3, (p0[1] + 2 * p1[1]) // 3,
                             (p0[2] + 2 * p1[2]) // 3)]
                else:
                    cpal = [p0, p1,
                            ((p0[0] + p1[0]) // 2, (p0[1] + p1[1]) // 2, (p0[2] + p1[2]) // 2),
                            (0, 0, 0)]
                alpha_mode = 1
            for py in range(4):
                y = by * 4 + py
                if y >= height:
                    continue
                for px in range(4):
                    x = bx * 4 + px
                    if x >= width:
                        continue
                    pi = py * 4 + px
                    ci = (cbits >> (2 * pi)) & 3
                    if alpha_mode and ci == 3:
                        r = g = b = a = 0
                    else:
                        r, g, b = cpal[ci]
                        if dxt5:
                            a = apal[(abits >> (3 * pi)) & 7]
                        else:
                            a = 255
                    o = (y * width + x) * 4
                    rgba[o:o + 4] = bytes((r, g, b, a))
    return rgba


def decode_dds_to_rgba(payload: bytes) -> tuple[int, int, bytearray]:
    info = parse_dds_header(payload)
    data = payload[info.header_size:]
    # Decode the largest (first) mip level.
    level = data[:_level_size(info.width, info.height, info.fourcc)]
    rgba = _decode_dxt_level(level, info.width, info.height, info.fourcc)
    return info.width, info.height, rgba


# --------------------------------------------------------------------------- DXT encode

def _pack565(r: int, g: int, b: int) -> int:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def _encode_block(block, dxt5: bool) -> bytes:
    # block: list of 16 (r,g,b,a) tuples
    if dxt5:
        amin = min(p[3] for p in block)
        amax = max(p[3] for p in block)
        if amax == amin:
            a0 = a1 = amax
            apal = [a0] * 8
            aidx = [0] * 16
            abits = 0
        else:
            a0, a1 = amax, amin
            apal = [a0, a1] + [((7 - i) * a0 + i * a1) // 7 for i in range(1, 7)]
            abits = 0
            for i, p in enumerate(block):
                a = p[3]
                d0 = abs(a - apal[0])
                d1 = abs(a - apal[1])
                # beta test / nearest by distance
                best = 0
                bestd = d0
                if d1 < bestd:
                    best, bestd = 1, d1
                for k in range(2, 8):
                    dk = abs(a - apal[k])
                    if dk < bestd:
                        best, bestd = k, dk
                abits |= best << (3 * i)
        alpha_bytes = bytes((a0, a1)) + abits.to_bytes(6, "little")
    else:
        alpha_bytes = b""

    def lum(p):
        return p[0] * 299 + p[1] * 587 + p[2] * 114

    imin = 0
    imax = 0
    lmin = lmax = lum(block[0])
    for i in range(1, 16):
        l = lum(block[i])
        if l < lmin:
            lmin, imin = l, i
        elif l > lmax:
            lmax, imax = l, i
    cmin, cmax = block[imin], block[imax]
    c0 = _pack565(cmax[0], cmax[1], cmax[2])
    c1 = _pack565(cmin[0], cmin[1], cmin[2])
    if c0 < c1:
        c0, c1 = c1, c0
    p0, p1 = _unpack565(c0), _unpack565(c1)
    if dxt5 or c0 > c1:
        cpal = (p0, p1,
                ((2 * p0[0] + p1[0]) // 3, (2 * p0[1] + p1[1]) // 3, (2 * p0[2] + p1[2]) // 3),
                ((p0[0] + 2 * p1[0]) // 3, (p0[1] + 2 * p1[1]) // 3, (p0[2] + 2 * p1[2]) // 3))
    else:
        cpal = (p0, p1,
                ((p0[0] + p1[0]) // 2, (p0[1] + p1[1]) // 2, (p0[2] + p1[2]) // 2),
                (0, 0, 0))
    cr, cg, cb = cpal[0][0], cpal[0][1], cpal[0][2]
    r1, g1, b1 = cpal[1]
    r2, g2, b2 = cpal[2]
    r3, g3, b3 = cpal[3]
    cbits = 0
    for i, p in enumerate(block):
        r, g, b = p[0], p[1], p[2]
        d0 = (r - cr) * (r - cr) + (g - cg) * (g - cg) + (b - cb) * (b - cb)
        d1 = (r - r1) * (r - r1) + (g - g1) * (g - g1) + (b - b1) * (b - b1)
        d2 = (r - r2) * (r - r2) + (g - g2) * (g - g2) + (b - b2) * (b - b2)
        d3 = (r - r3) * (r - r3) + (g - g3) * (g - g3) + (b - b3) * (b - b3)
        best = 0
        if d1 < d0:
            best, d0 = 1, d1
        if d2 < d0:
            best, d0 = 2, d2
        if d3 < d0:
            best = 3
        cbits |= best << (2 * i)
    color_bytes = struct.pack("<HH", c0, c1) + cbits.to_bytes(4, "little")
    return alpha_bytes + color_bytes


def _downsample(rgba: bytearray, w: int, h: int) -> tuple[bytearray, int, int]:
    nw = max(1, w // 2)
    nh = max(1, h // 2)
    out = bytearray(nw * nh * 4)
    for y in range(nh):
        y0 = min(h - 1, y * 2)
        y1 = min(h - 1, y0 + 1)
        for x in range(nw):
            x0 = min(w - 1, x * 2)
            x1 = min(w - 1, x0 + 1)
            o = (y * nw + x) * 4
            i00 = (y0 * w + x0) * 4
            i01 = (y0 * w + x1) * 4
            i10 = (y1 * w + x0) * 4
            i11 = (y1 * w + x1) * 4
            out[o] = (rgba[i00] + rgba[i01] + rgba[i10] + rgba[i11] + 2) >> 2
            out[o + 1] = (rgba[i00 + 1] + rgba[i01 + 1] + rgba[i10 + 1] + rgba[i11 + 1] + 2) >> 2
            out[o + 2] = (rgba[i00 + 2] + rgba[i01 + 2] + rgba[i10 + 2] + rgba[i11 + 2] + 2) >> 2
            out[o + 3] = (rgba[i00 + 3] + rgba[i01 + 3] + rgba[i10 + 3] + rgba[i11 + 3] + 2) >> 2
    return out, nw, nh


def encode_dxt_level(rgba: bytearray, width: int, height: int, fourcc: str) -> bytes:
    dxt5 = fourcc == "DXT5"
    bw = (width + 3) // 4
    bh = (height + 3) // 4
    out = bytearray()
    for by in range(bh):
        for bx in range(bw):
            block = []
            for py in range(4):
                y = min(height - 1, by * 4 + py)
                for px in range(4):
                    x = min(width - 1, bx * 4 + px)
                    o = (y * width + x) * 4
                    block.append((rgba[o], rgba[o + 1], rgba[o + 2], rgba[o + 3]))
            out += _encode_block(block, dxt5)
    return bytes(out)


def encode_dds_like(template_payload: bytes, width: int, height: int,
                    rgba: bytearray) -> bytes:
    """Encode RGBA pixels to a DDS payload with the template's exact format and size."""
    template = parse_dds_header(template_payload)
    if (width, height) != (template.width, template.height):
        raise TextureError(
            f"image is {width}x{height}, target texture is {template.width}x{template.height}; "
            "resize the image before importing")
    fourcc = template.fourcc
    mips = template.mips
    header = bytearray(template_payload[:128])
    data = bytearray()
    cur_rgba, cw, ch = rgba, width, height
    for _ in range(mips):
        data += encode_dxt_level(cur_rgba, cw, ch, fourcc)
        if cw == 1 and ch == 1:
            break
        cur_rgba, cw, ch = _downsample(cur_rgba, cw, ch)
    out = bytes(header) + bytes(data)
    if len(out) != len(template_payload):
        raise TextureError(
            f"encoded DDS size {len(out)} does not match target texture size "
            f"{len(template_payload)} (header/format mismatch)")
    return out


def preserve_dxt5_alpha(payload: bytes, template_payload: bytes) -> bytes:
    """Copy every DXT5 alpha block (first 8 bytes of each 16-byte block) from template."""
    template = parse_dds_header(template_payload)
    if template.fourcc != "DXT5":
        return payload
    if len(payload) != len(template_payload):
        raise TextureError("DDS size mismatch while preserving alpha blocks")
    out = bytearray(payload)
    for off in range(template.header_size, len(out), 16):
        out[off:off + 8] = template_payload[off:off + 8]
    return bytes(out)


# --------------------------------------------------------------------------- PNG

def _png_chunk(tag: bytes, data: bytes) -> bytes:
    return (struct.pack(">I", len(data)) + tag + data +
            struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))


def encode_png_rgba(width: int, height: int, rgba: bytes | bytearray,
                    include_alpha: bool = True) -> bytes:
    if include_alpha:
        raw = bytearray()
        stride = width * 4
        for y in range(height):
            raw.append(0)
            raw += rgba[y * stride:(y + 1) * stride]
        ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    else:
        raw = bytearray()
        stride = width * 4
        for y in range(height):
            raw.append(0)
            row = rgba[y * stride:(y + 1) * stride]
            for x in range(width):
                raw += row[x * 4:x * 4 + 3]
        ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", ihdr) +
            _png_chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + _png_chunk(b"IEND", b""))


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def decode_png_rgba(data: bytes) -> tuple[int, int, bytearray]:
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise TextureError("not a PNG file")
    pos = 8
    width = height = 0
    bit_depth = color_type = interlace = 0
    palette = b""
    trns = b""
    idat = bytearray()
    while pos + 12 <= len(data):
        length = struct.unpack_from(">I", data, pos)[0]
        tag = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if tag == b"IHDR":
            width, height, bit_depth, color_type, _comp, _filt, interlace = struct.unpack(
                ">IIBBBBB", body)
        elif tag == b"PLTE":
            palette = body
        elif tag == b"tRNS":
            trns = body
        elif tag == b"IDAT":
            idat += body
        elif tag == b"IEND":
            break
    if bit_depth != 8:
        raise TextureError(f"PNG bit depth {bit_depth} is not supported (export 8-bit PNG)")
    if interlace:
        raise TextureError("interlaced PNG is not supported (save a non-interlaced PNG)")
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(color_type)
    if channels is None:
        raise TextureError(f"unsupported PNG color type {color_type}")
    try:
        raw = zlib.decompress(bytes(idat))
    except zlib.error as exc:
        raise TextureError(f"invalid PNG data: {exc}") from exc
    bpp = channels
    stride = width * channels
    if len(raw) < (stride + 1) * height:
        raise TextureError("truncated PNG image data")
    out = bytearray(height * stride)
    p = 0
    for y in range(height):
        f = raw[p]
        p += 1
        row = bytearray(raw[p:p + stride])
        p += stride
        prev_off = (y - 1) * stride
        if f == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif f == 2:
            for i in range(stride):
                row[i] = (row[i] + out[prev_off + i]) & 0xFF
        elif f == 3:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                up = out[prev_off + i] if y else 0
                row[i] = (row[i] + ((left + up) >> 1)) & 0xFF
        elif f == 4:
            for i in range(stride):
                left = row[i - bpp] if i >= bpp else 0
                up = out[prev_off + i] if y else 0
                ul = out[prev_off + i - bpp] if (y and i >= bpp) else 0
                row[i] = (row[i] + _paeth(left, up, ul)) & 0xFF
        elif f != 0:
            raise TextureError(f"unsupported PNG filter {f}")
        out[y * stride:(y + 1) * stride] = row
    rgba = bytearray(width * height * 4)
    if color_type == 6:
        rgba[:] = out
    elif color_type == 2:
        for i in range(width * height):
            rgba[i * 4:i * 4 + 3] = out[i * 3:i * 3 + 3]
            rgba[i * 4 + 3] = 255
    elif color_type == 4:
        for i in range(width * height):
            g = out[i * 2]
            rgba[i * 4:i * 4 + 4] = bytes((g, g, g, out[i * 2 + 1]))
    elif color_type == 0:
        for i in range(width * height):
            g = out[i]
            rgba[i * 4:i * 4 + 4] = bytes((g, g, g, 255))
    elif color_type == 3:
        for i in range(width * height):
            idx = out[i]
            o = idx * 3
            rgba[i * 4:i * 4 + 3] = palette[o:o + 3]
            rgba[i * 4 + 3] = trns[idx] if idx < len(trns) else 255
    return width, height, rgba


def load_image_rgba(path: str) -> tuple[int, int, bytearray, bool]:
    """Load a PNG or raw RGBA DDS image; returns (w, h, rgba, is_dds)."""
    data = open(path, "rb").read()
    if data[:8] == b"\x89PNG\r\n\x1a\n":
        w, h, rgba = decode_png_rgba(data)
        return w, h, rgba, False
    if data[:4] == b"DDS ":
        w, h, rgba = decode_dds_to_rgba(data)
        return w, h, rgba, True
    raise TextureError("image must be a PNG or a DDS (DXT1/DXT5) file")
