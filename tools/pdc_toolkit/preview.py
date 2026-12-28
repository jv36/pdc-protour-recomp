"""Software 3D preview renderer for new roster characters.

Renders the character's stock body parts (skin head/arms, shirt/legs/shoes), stock hair and
eyeballs with the selected diffuse textures into a transparent PNG. This is a lightweight
approximation for the Mod Creator live preview: it parses the Asura RSCF model payloads
directly (v3 compact vertex layout: half4 position, reversed u8x4 blend indices, snorm16x4
weights, 10-10-10-2 tangent/binormal/normal, half2 UV), poses the arms down with linear blend
skinning, attaches hair/eyeballs using the skeleton + HMPT helper transforms, and rasterizes
with a z-buffer and simple directional shading. Hair is rendered opaque (the game's hair
textures are mostly low-alpha strand masks, which look nearly invisible with a plain cutout
test). XPR2 normal/specular maps are ignored.

Requires numpy; the rest of the toolkit stays pure Python.
"""

from __future__ import annotations

import math
import struct
from pathlib import Path

from . import asura, texture
from .project import GameContext, ToolkitError

try:
    import numpy as np
except Exception:  # pragma: no cover - optional dependency
    np = None

_VERTEX_STRIDE = 44
_PACKED_VEC_OFFSET = 28  # normal is the third packed 10-10-10-2 vector
_SKIP_HAIR = {"", "Hair_Male_00"}


def _require_numpy() -> None:
    if np is None:
        raise ToolkitError(
            "character preview requires numpy (install it for the Python used by pdcmod)")


# ------------------------------------------------------------------ textures

def _iter_dds(archive: bytes, *substrs: str, exclude: tuple[str, ...] = ()):
    for ref in asura.iter_rscf_resources(archive):
        if ref.kind != 2:
            continue
        low = ref.name.replace("\\", "/").lower()
        if any(x in low for x in exclude):
            continue
        if not all(s in low for s in substrs):
            continue
        if ref.data_size < 128 or ref.data_offset + 4 > len(archive):
            continue
        if bytes(archive[ref.data_offset:ref.data_offset + 4]) != b"DDS ":
            continue
        yield ref.name, bytes(archive[ref.data_offset:ref.data_offset + ref.data_size])


def _find_dds(archive: bytes, *substrs: str, exclude: tuple[str, ...] = ()) -> bytes:
    for name, payload in _iter_dds(archive, *substrs, exclude=exclude):
        return payload
    raise ToolkitError(f"no DDS texture found matching {substrs or exclude!r}")


def _decode_dds_preview(payload: bytes, max_dim: int = 512):
    info = texture.parse_dds_header(payload)
    data = payload[info.header_size:]
    dims = list(texture._mip_dims(info.width, info.height))[:info.mips]
    off = 0
    chosen = None
    for w, h in dims:
        size = texture._level_size(w, h, info.fourcc)
        if max(w, h) <= max_dim:
            chosen = (off, w, h, size)
            break
        off += size
    if chosen is None:
        off = 0
        best = None
        for w, h in dims:
            size = texture._level_size(w, h, info.fourcc)
            best = (off, w, h, size)
            off += size
        chosen = best
    off, w, h, size = chosen
    rgba = texture._decode_dxt_level(data[off:off + size], w, h, info.fourcc)
    return np.frombuffer(bytes(rgba), dtype=np.uint8).reshape(h, w, 4).copy()


def _load_preview_image(path: str, max_dim: int = 512):
    src = Path(path)
    if not src.is_file():
        raise ToolkitError(f"texture image not found: {path}")
    raw = src.read_bytes()
    try:
        if raw[:4] == b"DDS ":
            return _decode_dds_preview(raw, max_dim)
        if raw[:8] == b"\x89PNG\r\n\x1a\n":
            w, h, rgba = texture.decode_png_rgba(raw)
            return np.frombuffer(bytes(rgba), dtype=np.uint8).reshape(h, w, 4).copy()
    except texture.TextureError as exc:
        raise ToolkitError(f"cannot load texture {path}: {exc}") from exc
    raise ToolkitError(f"texture image must be PNG or DDS (DXT1/DXT5): {path}")


# ------------------------------------------------------------------ model parsing

def _parse_model(archive: bytes, label: str) -> dict:
    model = None
    for ref in asura.iter_rscf_resources(archive):
        if ref.kind == 0 and ref.data_type == 10:
            model = archive[ref.data_offset:ref.data_offset + ref.data_size]
            break
    if model is None or len(model) < 20:
        raise ToolkitError(f"no RSCF model in {label}")
    part_count, nv, ni, _unk = struct.unpack_from(">4I", model, 0)
    header_words = 4 + part_count * 5
    start = header_words * 4
    expected = start + nv * _VERTEX_STRIDE + ni * 2 + 4
    if (part_count < 1 or part_count > 16 or expected > len(model) or expected < 20):
        raise ToolkitError(
            f"unsupported model layout in {label} (parts={part_count}, verts={nv}, indices={ni})")
    header = struct.unpack_from(f">{header_words}I", model, 0)
    counts = [header[4 + 5 * i + 2] for i in range(part_count)]
    vbytes = np.frombuffer(model, dtype=np.uint8, count=nv * _VERTEX_STRIDE,
                           offset=start).reshape(nv, _VERTEX_STRIDE)
    pos = np.frombuffer(vbytes[:, :8].tobytes(), dtype=">f2").astype(np.float32)
    pos = pos.reshape(nv, 4)[:, :3].copy()
    # The blend-index bytes are stored in reverse influence order relative to the weights.
    blend_idx = vbytes[:, 8:12][:, ::-1].astype(np.int32).copy()
    weights = np.frombuffer(vbytes[:, 12:20].tobytes(), dtype=">i2").astype(np.float32)
    weights = weights.reshape(nv, 4) / 32767.0
    words = vbytes[:, _PACKED_VEC_OFFSET:_PACKED_VEC_OFFSET + 4].copy().view(">u4")
    words = words.reshape(nv).astype(np.uint32)

    def dec10(shift: int):
        v = ((words >> shift) & 0x3FF).astype(np.int32)
        v = np.where(v & 0x200, v - 1024, v)
        return v.astype(np.float32) / 511.0

    normal = np.stack([dec10(0), dec10(10), dec10(20)], axis=1)
    uv = np.frombuffer(vbytes[:, 32:36].tobytes(), dtype=">f2").astype(np.float32)
    uv = uv.reshape(nv, 2).copy()
    indices = np.frombuffer(model, dtype=">u2", count=ni, offset=start + nv * _VERTEX_STRIDE)
    parts = []
    off = 0
    for pi in range(part_count):
        cnt = counts[pi]
        parts.append(indices[off:off + cnt])
        off += cnt
    return {"pos": pos, "normal": normal, "uv": uv, "parts": parts, "nv": nv,
            "blend_idx": blend_idx, "weights": weights}


def _strip_triangles(seg) -> "np.ndarray":
    tris = []
    strip = []
    for raw in seg:
        v = int(raw)
        if v == 0xFFFF:
            strip = []
            continue
        strip.append(v)
        if len(strip) >= 3:
            a, b, c = strip[-3], strip[-2], strip[-1]
            if a != b and b != c and a != c:
                tris.append((a, b, c))
    if not tris:
        return np.zeros((0, 3), dtype=np.int32)
    return np.asarray(tris, dtype=np.int32)


def _parse_skeleton(archive: bytes):
    chunk = asura.find_chunk(archive, "HSKN")
    if chunk is None:
        return [], [], [], []
    p = archive[chunk.body_offset:chunk.body_end]
    _unk, nb = struct.unpack_from(">II", p, 0)
    if nb <= 0 or nb > 512:
        return [], [], [], []
    pos = 8
    end = p.find(b"\0", pos)
    pos += ((end - pos) + 1 + 3) & ~3
    parents = struct.unpack_from(f">{nb}I", p, pos)
    pos += 4 * nb
    pts = [struct.unpack_from(">7f", p, pos + 28 * i) for i in range(nb)]
    pos += 28 * nb
    tail = p[pos:]
    names = []
    if tail:
        q = 1
        for _ in range(nb):
            end = tail.find(b"\0", q)
            if end < 0:
                break
            names.append(tail[q:end].decode("latin1"))
            q += ((end - q) + 1 + 3) & ~3
            if q + 5 > len(tail):
                break
            q += 5

    def qmat(q) -> "np.ndarray":
        x, y, z, w = q
        n = math.sqrt(x * x + y * y + z * z + w * w) or 1.0
        x, y, z, w = x / n, y / n, z / n, w / n
        return np.array([
            [1 - 2 * y * y - 2 * z * z, 2 * x * y - 2 * z * w, 2 * x * z + 2 * y * w],
            [2 * x * y + 2 * z * w, 1 - 2 * x * x - 2 * z * z, 2 * y * z - 2 * x * w],
            [2 * x * z - 2 * y * w, 2 * y * z + 2 * x * w, 1 - 2 * x * x - 2 * y * y],
        ], dtype=np.float32)

    global_r = []
    global_t = []
    for i in range(nb):
        px, py, pz, qx, qy, qz, qw = pts[i]
        rl = qmat((qx, qy, qz, qw))
        tl = np.array([px, py, pz], dtype=np.float32)
        par = parents[i]
        if par == i or par < 0 or par >= len(global_r):
            r, t = rl, tl
        else:
            r = global_r[par] @ rl
            t = global_r[par] @ tl + global_t[par]
        global_r.append(r)
        global_t.append(t)
    return names, global_r, global_t, parents


def _parse_hmpt(archive: bytes) -> dict:
    chunk = asura.find_chunk(archive, "HMPT")
    if chunk is None:
        return {}
    p = archive[chunk.body_offset:chunk.body_end]
    if len(p) < 8:
        return {}
    count = struct.unpack_from(">I", p, 0)[0]
    pos = 4
    end = p.find(b"\0", pos)
    if end < 0:
        return {}
    pos += ((end - pos) + 1 + 3) & ~3
    out = {}
    for _ in range(count):
        if pos + 52 > len(p):
            break
        fl = struct.unpack_from(">13f", p, pos)
        pos += 52
        end = p.find(b"\0", pos)
        if end < 0:
            break
        name = p[pos:end].decode("latin1")
        pos += ((end - pos) + 1 + 3) & ~3
        out[name] = (
            np.array(fl[3:12], dtype=np.float32).reshape(3, 3),
            np.array(fl[:3], dtype=np.float32),
        )
    return out


# ------------------------------------------------------------------ pose + scene

def _pose_arm_matrices(names, translations, parents, arm_angle_deg: float):
    nb = len(names)
    rotations = np.tile(np.eye(3, dtype=np.float32), (nb, 1, 1))
    offsets = np.zeros((nb, 3), dtype=np.float32)
    try:
        left = names.index("Bip01 L UpperArm")
        right = names.index("Bip01 R UpperArm")
    except ValueError:
        return rotations, offsets

    def descendants(root: int) -> set[int]:
        out = {root}
        changed = True
        while changed:
            changed = False
            for i, par in enumerate(parents):
                if i not in out and par in out:
                    out.add(i)
                    changed = True
        return out

    angle = math.radians(arm_angle_deg)
    for root, theta in ((left, -angle), (right, angle)):
        c, s = math.cos(theta), math.sin(theta)
        r = np.array([[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]], dtype=np.float32)
        pivot = np.array(translations[root], dtype=np.float32)
        tvec = pivot - r @ pivot
        for bi in descendants(root):
            rotations[bi] = r
            offsets[bi] = tvec
    return rotations, offsets


def _skin_pose(model: dict, rotations, offsets) -> dict:
    pos = model["pos"]
    nrm = model["normal"]
    bidx = model["blend_idx"]
    weights = np.maximum(model["weights"], 0.0)
    weights = weights / np.maximum(weights.sum(axis=1, keepdims=True), 1e-6)
    nv = len(pos)
    new_pos = np.zeros((nv, 3), dtype=np.float32)
    new_nrm = np.zeros((nv, 3), dtype=np.float32)
    for k in range(4):
        bi = bidx[:, k]
        wk = weights[:, k:k + 1]
        rk = rotations[bi]
        tk = offsets[bi]
        new_pos += wk * (np.einsum("nij,nj->ni", rk, pos) + tk)
        new_nrm += wk * np.einsum("nij,nj->ni", rk, nrm)
    length = np.linalg.norm(new_nrm, axis=1, keepdims=True)
    new_nrm = new_nrm / np.maximum(length, 1e-6)
    out = dict(model)
    out["pos"] = new_pos
    out["normal"] = new_nrm
    return out


def _part_bbox(model: dict, pi: int):
    seg = model["parts"][pi]
    used = sorted({int(x) for x in seg if int(x) != 0xFFFF})
    if not used:
        return None
    pts = model["pos"][used]
    return pts.min(axis=0), pts.max(axis=0)


def _add_part(draw_items: list, model: dict, pi: int, tex, xform_r=None, xform_t=None,
              collect=None) -> None:
    tris = _strip_triangles(model["parts"][pi])
    if len(tris) == 0:
        return
    p = model["pos"][tris]
    n = model["normal"][tris]
    u = model["uv"][tris]
    if xform_r is not None:
        p = p @ xform_r.T + xform_t
        n = n @ xform_r.T
    if collect is not None:
        collect.append(p.reshape(-1, 3))
    draw_items.append((p, n, u, tex))


def _texture_array(archive: bytes, *substrs: str, exclude: tuple[str, ...] = (),
                   max_dim: int = 512):
    return _decode_dds_preview(_find_dds(archive, *substrs, exclude=exclude), max_dim)


def _build_scene(ctx: GameContext, *, body: str, skin_asset: str, hair_asset: str,
                 eyeball_asset: str, shirt_variant: str, face_image: str | None,
                 arms_image: str | None, shirt_image: str | None,
                 custom_skin_archive: str | None, custom_shirt_archive: str | None,
                 max_texture_dim: int):
    skin_data = ctx.read_asset_raw(ctx.asset_rel(f"Chars/{skin_asset}.asrBE"))
    shirt_asset = f"{body}_Shirt_{shirt_variant}"
    shirt_data = ctx.read_asset_raw(ctx.asset_rel(f"Chars/{shirt_asset}.asrBE"))
    skin_model = _parse_model(skin_data, skin_asset)
    shirt_model = _parse_model(shirt_data, shirt_asset)
    skin_names, skin_r, skin_t, skin_par = _parse_skeleton(skin_data)
    hmpt = _parse_hmpt(skin_data)

    # Skin head/arms textures (pending image > existing mod archive > stock archive).
    custom_skin_data = None
    if custom_skin_archive and Path(custom_skin_archive).is_file():
        custom_skin_data = Path(custom_skin_archive).read_bytes()
    if face_image:
        head_tex = _load_preview_image(face_image, max_texture_dim)
    elif custom_skin_data is not None:
        head_tex = _texture_array(custom_skin_data, "_head_", max_dim=max_texture_dim)
    else:
        head_tex = _texture_array(skin_data, "_head_", max_dim=max_texture_dim)
    if arms_image:
        arms_tex = _load_preview_image(arms_image, max_texture_dim)
    elif custom_skin_data is not None:
        arms_tex = _texture_array(custom_skin_data, "_arms_", max_dim=max_texture_dim)
    else:
        arms_tex = _texture_array(skin_data, "_arms_", max_dim=max_texture_dim)

    # Shirt/legs/shoes textures.
    custom_shirt_data = None
    if custom_shirt_archive and Path(custom_shirt_archive).is_file():
        custom_shirt_data = Path(custom_shirt_archive).read_bytes()
    if shirt_image:
        shirt_tex = _load_preview_image(shirt_image, max_texture_dim)
    elif custom_shirt_data is not None:
        shirt_tex = _texture_array(custom_shirt_data, "genericshirts", max_dim=max_texture_dim)
    else:
        shirt_tex = _texture_array(shirt_data, "genericshirts", max_dim=max_texture_dim)
    legs_tex = _texture_array(shirt_data, "_leg_", max_dim=max_texture_dim)
    shoes_tex = None
    try:
        shoes_tex = _texture_array(shirt_data, "shoes_col", max_dim=max_texture_dim)
    except ToolkitError:
        shoes_tex = None

    # Hair.
    hair_model = None
    hair_tex = None
    if hair_asset not in _SKIP_HAIR:
        hair_data = ctx.read_asset_raw(ctx.asset_rel(f"Chars/{hair_asset}.asrBE"))
        hair_model = _parse_model(hair_data, hair_asset)
        hair_tex = _texture_array(hair_data, exclude=("_n.tga", "_t.tga"),
                                   max_dim=max_texture_dim)

    # Eyeballs.
    eye_data = ctx.read_asset_raw(ctx.asset_rel(f"Chars/{eyeball_asset}.asrBE"))
    eye_model = _parse_model(eye_data, eyeball_asset)
    try:
        eye_tex = _texture_array(eye_data, "eyes_col", max_dim=256)
    except ToolkitError:
        eye_tex = _texture_array(eye_data, max_dim=256)

    # Pose the arms down for a natural standing preview.
    srs, sts = _pose_arm_matrices(skin_names, skin_t, skin_par, 68.0)
    posed_skin = _skin_pose(skin_model, srs, sts)
    shirt_names, shirt_r, shirt_t, shirt_par = _parse_skeleton(shirt_data)
    prs, pts = _pose_arm_matrices(shirt_names, shirt_t, shirt_par, 68.0)
    posed_shirt = _skin_pose(shirt_model, prs, pts)

    draw_items: list = []
    head_parts: list = []

    # Shirt mesh parts: torso/shirt, legs, optional separate shoes.
    for pi in range(len(shirt_model["parts"])):
        bb = _part_bbox(shirt_model, pi)
        if bb is None:
            continue
        mn, mx = bb
        height = float(mx[1] - mn[1])
        if mn[1] < -1.05:
            tex = shirt_tex
        elif height < 0.2 and mx[1] <= 0.05:
            tex = shoes_tex if shoes_tex is not None else legs_tex
        else:
            tex = legs_tex
        _add_part(draw_items, posed_shirt, pi, tex)

    # Skin mesh parts: head, arms, skip tiny eyelash meshes.
    for pi in range(len(skin_model["parts"])):
        bb = _part_bbox(skin_model, pi)
        if bb is None:
            continue
        mn, mx = bb
        cx = float((mn[0] + mx[0]) * 0.5)
        height = float(mx[1] - mn[1])
        if abs(cx) > 0.15:
            tex = arms_tex
            collect = None
        elif height < 0.08:
            continue
        else:
            tex = head_tex
            collect = head_parts
        _add_part(draw_items, posed_skin, pi, tex, collect=collect)

    # Hair attached at the head bone using the skin archive HMPT "Hair" helper transform.
    if hair_model is not None and hair_tex is not None:
        head_idx = 0
        if "Bip01 Head" in skin_names:
            head_idx = skin_names.index("Bip01 Head")
        hr = skin_r[head_idx] if skin_r else np.eye(3, dtype=np.float32)
        ht = skin_t[head_idx] if skin_t else np.zeros(3, dtype=np.float32)
        if "Hair" in hmpt:
            hr2, ht2 = hmpt["Hair"]
            hr = hr @ hr2
            ht = (skin_r[head_idx] @ ht2 + skin_t[head_idx]) if skin_r else ht + ht2
        else:
            ht = ht + np.array([0.0, -0.188, 0.088], dtype=np.float32)
        for pi in range(len(hair_model["parts"])):
            _add_part(draw_items, hair_model, pi, hair_tex, xform_r=hr, xform_t=ht,
                      collect=head_parts)

    # Eyeball meshes at the eye bones.
    for bone in ("Eye_Left", "Eye_Right"):
        if bone not in skin_names:
            continue
        bi = skin_names.index(bone)
        for pi in range(len(eye_model["parts"])):
            _add_part(draw_items, eye_model, pi, eye_tex, xform_r=skin_r[bi],
                      xform_t=skin_t[bi], collect=head_parts)

    if not draw_items:
        raise ToolkitError("nothing to preview for this character")
    return draw_items, head_parts


# ------------------------------------------------------------------ rasterizer

def _rasterize(draw_items: list, yaw_deg: float, width: int, height: int,
               view: str, head_parts: list):
    angle = math.radians(yaw_deg)
    ca, sa = math.cos(angle), math.sin(angle)
    ry = np.array([[ca, 0.0, sa], [0.0, 1.0, 0.0], [-sa, 0.0, ca]], dtype=np.float32)

    all_pts = np.concatenate([p.reshape(-1, 3) for p, _n, _u, _t in draw_items], axis=0)
    all_pts = all_pts @ ry.T
    if view in ("head", "portrait") and head_parts:
        pts = np.concatenate(head_parts, axis=0) @ ry.T
    else:
        pts = all_pts
    mn = pts.min(axis=0)
    mx = pts.max(axis=0)
    bw = max(float(mx[0] - mn[0]), 1e-3)
    bh = max(float(mx[1] - mn[1]), 1e-3)
    cx = float((mn[0] + mx[0]) * 0.5)
    cy = float((mn[1] + mx[1]) * 0.5)
    if view == "portrait":
        # Head-and-shoulders mugshot like the stock PlayerSelect portrait cells: front view,
        # neutral slate background, slight margin above the hair and shoulders included.
        frame = max(0.56, bh * 1.55)
        cx = float((mn[0] + mx[0]) * 0.5)
        cy = float(mn[1] - 0.035) + frame * 0.5
        scale = min(width / frame, height / frame)
        img = np.zeros((height, width, 4), dtype=np.float32)
        top = np.array([96.0, 100.0, 108.0], dtype=np.float32) / 255.0
        bot = np.array([58.0, 62.0, 68.0], dtype=np.float32) / 255.0
        t = np.linspace(0.0, 1.0, height, dtype=np.float32)[:, None, None]
        img[..., :3] = top * (1.0 - t) + bot * t
        img[..., 3] = 1.0
    elif view == "head":
        # Keep a little neck/collar in frame and ensure a useful head size.
        target_h = max(bh * 1.45, 0.40)
        scale = min(width * 0.90 / bw, height * 0.92 / target_h)
        img = np.zeros((height, width, 4), dtype=np.float32)
    else:
        scale = min(width * 0.94 / bw, height * 0.94 / bh)
        img = np.zeros((height, width, 4), dtype=np.float32)
    zbuf = np.full((height, width), -1e9, dtype=np.float32)
    light = np.array([-0.35, -0.45, 0.82], dtype=np.float32)
    light /= np.linalg.norm(light)

    for p, n, u, tex in draw_items:
        p = p @ ry.T
        n = n @ ry.T
        th, tw = tex.shape[:2]
        px = (p[:, :, 0] - cx) * scale + width * 0.5
        py = (p[:, :, 1] - cy) * scale + height * 0.5
        pz = p[:, :, 2]
        minx = np.floor(px.min(axis=1)).astype(np.int32)
        maxx = np.ceil(px.max(axis=1)).astype(np.int32)
        miny = np.floor(py.min(axis=1)).astype(np.int32)
        maxy = np.ceil(py.max(axis=1)).astype(np.int32)
        nt = len(p)
        for ti in range(nt):
            x0 = int(minx[ti]); x1 = int(maxx[ti])
            y0 = int(miny[ti]); y1 = int(maxy[ti])
            if x1 < 0 or y1 < 0 or x0 >= width or y0 >= height:
                continue
            x0 = max(x0, 0); y0 = max(y0, 0)
            x1 = min(x1, width - 1); y1 = min(y1, height - 1)
            if x1 < x0 or y1 < y0:
                continue
            ax = float(px[ti, 0]); ay = float(py[ti, 0])
            bx = float(px[ti, 1]); by = float(py[ti, 1])
            cx2 = float(px[ti, 2]); cy2 = float(py[ti, 2])
            den = (by - cy2) * (ax - cx2) + (cx2 - bx) * (ay - cy2)
            if abs(den) < 1e-8:
                continue
            xs = np.arange(x0, x1 + 1, dtype=np.float32) + 0.5
            ys = np.arange(y0, y1 + 1, dtype=np.float32) + 0.5
            gx, gy = np.meshgrid(xs, ys)
            w0 = ((by - cy2) * (gx - cx2) + (cx2 - bx) * (gy - cy2)) / den
            w1 = ((cy2 - ay) * (gx - cx2) + (ax - cx2) * (gy - cy2)) / den
            w2 = 1.0 - w0 - w1
            inside = (w0 >= -1e-4) & (w1 >= -1e-4) & (w2 >= -1e-4)
            if not inside.any():
                continue
            z = (w0 * pz[ti, 0] + w1 * pz[ti, 1] + w2 * pz[ti, 2]).astype(np.float32)
            sub = zbuf[y0:y1 + 1, x0:x1 + 1]
            mask = inside & (z > sub)
            if not mask.any():
                continue
            uu = w0 * u[ti, 0, 0] + w1 * u[ti, 1, 0] + w2 * u[ti, 2, 0]
            vv = w0 * u[ti, 0, 1] + w1 * u[ti, 1, 1] + w2 * u[ti, 2, 1]
            tx = np.floor((uu % 1.0) * tw).astype(np.int32) % tw
            ty = np.floor((vv % 1.0) * th).astype(np.int32) % th
            col = tex[ty, tx].astype(np.float32) / 255.0
            nn = (w0[..., None] * n[ti, 0] + w1[..., None] * n[ti, 1] +
                  w2[..., None] * n[ti, 2]).astype(np.float32)
            nn /= np.maximum(np.linalg.norm(nn, axis=-1, keepdims=True), 1e-6)
            nn[nn[..., 2] < 0] *= -1.0
            diff = np.clip((nn * light).sum(axis=-1), 0.0, 1.0)
            shade = 0.58 + 0.50 * diff
            rgb = np.clip(col[..., :3] * shade[..., None], 0.0, 1.0)
            sub[mask] = z[mask]
            dst = img[y0:y1 + 1, x0:x1 + 1]
            dst[..., :3][mask] = rgb[mask]
            dst[..., 3][mask] = 1.0

    return np.clip(img * 255.0, 0.0, 255.0).astype(np.uint8)


# ------------------------------------------------------------------ public API

def render_character_image(
    ctx: GameContext,
    *,
    body: str,
    skin_asset: str,
    hair_asset: str,
    eyeball_asset: str,
    shirt_variant: str,
    face_image: str | None = None,
    arms_image: str | None = None,
    shirt_image: str | None = None,
    custom_skin_archive: str | None = None,
    custom_shirt_archive: str | None = None,
    angle_deg: float = -22.0,
    view: str = "full",
    size: tuple[int, int] | None = None,
    max_texture_dim: int = 512,
) -> tuple[int, int, bytes]:
    """Render a preview image and return (width, height, rgba_bytes)."""
    _require_numpy()
    if view not in ("full", "head", "portrait"):
        raise ToolkitError(
            f"preview view must be 'full', 'head' or 'portrait', got {view!r}")
    if size is None:
        if view == "portrait":
            size = (256, 256)
        elif view == "head":
            size = (320, 320)
        else:
            size = (360, 470)
    width, height = int(size[0]), int(size[1])
    if width < 64 or height < 64 or width > 1200 or height > 1600:
        raise ToolkitError(f"preview size {width}x{height} is out of range")
    draw_items, head_parts = _build_scene(
        ctx, body=body, skin_asset=skin_asset, hair_asset=hair_asset,
        eyeball_asset=eyeball_asset, shirt_variant=shirt_variant,
        face_image=face_image, arms_image=arms_image, shirt_image=shirt_image,
        custom_skin_archive=custom_skin_archive,
        custom_shirt_archive=custom_shirt_archive,
        max_texture_dim=max_texture_dim)
    rgba = _rasterize(draw_items, float(angle_deg), width, height, view, head_parts)
    return width, height, rgba.tobytes()


def render_character_preview(
    ctx: GameContext,
    output: str,
    *,
    body: str,
    skin_asset: str,
    hair_asset: str,
    eyeball_asset: str,
    shirt_variant: str,
    face_image: str | None = None,
    arms_image: str | None = None,
    shirt_image: str | None = None,
    custom_skin_archive: str | None = None,
    custom_shirt_archive: str | None = None,
    angle_deg: float = -22.0,
    view: str = "full",
    size: tuple[int, int] | None = None,
    max_texture_dim: int = 512,
) -> tuple[int, int, str]:
    """Render a preview PNG and return (width, height, output_path)."""
    width, height, rgba = render_character_image(
        ctx, body=body, skin_asset=skin_asset, hair_asset=hair_asset,
        eyeball_asset=eyeball_asset, shirt_variant=shirt_variant,
        face_image=face_image, arms_image=arms_image, shirt_image=shirt_image,
        custom_skin_archive=custom_skin_archive,
        custom_shirt_archive=custom_shirt_archive,
        angle_deg=angle_deg, view=view, size=size, max_texture_dim=max_texture_dim)
    out = Path(output)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(texture.encode_png_rgba(width, height, rgba, include_alpha=True))
    return width, height, str(out)
