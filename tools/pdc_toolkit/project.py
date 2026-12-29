"""High-level project/mod operations for the PDC Pro Tour mod toolkit."""

from __future__ import annotations

import hashlib
import json
import os
import re
import struct
from pathlib import Path

from . import asura, texture, xctd

# 26 character labels from the title's roster table (0x826a54d0 in default.xex).
# Order: 18 playable pros + 8 custom character slots, alphabetical.
ROSTER_SLOTS = [
    "A_Hamilton", "A_Lewis", "C_LLoyd", "C_Osborne",
    "Cust_Fem_00", "Cust_Fem_01", "Cust_Man_00", "Cust_Man_01",
    "Cust_Man_02", "Cust_Man_03", "Cust_Man_04", "Cust_Man_05",
    "D_Priestley", "G_Anderson", "J_Klaasen", "J_Wade",
    "K_Painter", "M_King", "P_Manley", "R_Baxter",
    "R_Thornton", "S_Whitlock", "Taylor", "Tjenkins",
    "vanderbarn", "W_Mardle",
]

EXTRA_CHARACTER_ASSETS = ["A_Jenkins", "A_Tabern"]

ARENA_ENVS = [f"env_{i:02d}.xbox360" for i in range(1, 9)] + ["Frontend.xbox360"]

BOARD_TARGETS = [
    (r"\graphics\board\board_eclipse_prolg.tga", "diffuse"),
    (r"\graphics\board\board_eclipse_prolg_nrm.tga", "normal"),
    (r"\graphics\board\board_eclipse_prolg_rel.tga", "reflection"),
]
BOARD_TRAINER = {
    "diffuse": r"\graphics\board\board_eclipse_trainer_pro.tga",
    "normal": r"\graphics\board\board_eclipse_trainer_pro_nrm.tga",
    "reflection": r"\graphics\board\board_eclipse_trainer_pro_rfl.tga",
}
BOARD_ARENA_NAMES = {
    "diffuse": r"\graphics\board\board_eclipse_prolg.tga",
    "normal": r"\graphics\board\board_eclipse_prolg_nrm.tga",
    "reflection": r"\graphics\board\board_eclipse_prolg_rel.tga",
}


class ToolkitError(Exception):
    pass


def _norm_rel(rel: str) -> str:
    rel = rel.replace("/", "\\").strip("\\")
    parts = [p for p in rel.split("\\") if p and p != "."]
    return "\\".join(parts)


def _find_case_insensitive(root: Path, rel: str) -> Path | None:
    current = root
    if not current.is_dir():
        return None
    for part in _norm_rel(rel).split("\\"):
        if not part:
            continue
        exact = current / part
        if exact.exists():
            current = exact
            continue
        try:
            match = None
            low = part.lower()
            for entry in current.iterdir():
                if entry.name.lower() == low:
                    match = entry
                    break
            if match is None:
                return None
            current = match
        except OSError:
            return None
    return current if current.is_file() else None


class GameContext:
    def __init__(self, game_dir: str | None = None, mods_dir: str | None = None,
                 cache: bool = True):
        self.game_dir = self._resolve_game_dir(game_dir)
        self.assets_dir = self.game_dir / "assets"
        if not self.assets_dir.is_dir() or not (self.assets_dir / "default.xex").is_file():
            raise ToolkitError(
                f"'{self.game_dir}' does not contain assets/default.xex; pass --game <game folder>")
        self.mods_dir = Path(mods_dir).resolve() if mods_dir else (
            Path(os.environ["PDC_MODS_DIR"]).resolve()
            if os.environ.get("PDC_MODS_DIR") else self.game_dir / "mods")
        self.cache_dir = self.mods_dir / ".cache" / "raw"
        self.use_cache = cache
        self._listing_cache: dict[Path, list[Path]] = {}

    @staticmethod
    def _looks_like_game_dir(path: Path) -> bool:
        if (path / "assets" / "default.xex").is_file():
            return True
        if path.name.lower() == "assets" and (path / "default.xex").is_file():
            return True
        return False

    @classmethod
    def _resolve_game_dir(cls, game_dir: str | None) -> Path:
        candidates: list[Path] = []
        if game_dir:
            candidates.append(Path(game_dir))
        if os.environ.get("PDC_GAME_DIR"):
            candidates.append(Path(os.environ["PDC_GAME_DIR"]))
        # Match the launcher's active install when one is configured (e.g. C:\PDC TEST).
        try:
            appdata = Path(os.environ.get("APPDATA", Path.home() / "AppData" / "Roaming"))
            launcher_json = appdata / "PDCProTour" / "launcher.json"
            if launcher_json.is_file():
                cfg = json.loads(launcher_json.read_text(encoding="utf-8"))
                install_dir = cfg.get("InstallDir") or ""
                if install_dir:
                    candidates.append(Path(install_dir))
        except (OSError, ValueError, TypeError):
            pass
        candidates.append(Path.cwd())
        # Repository root when this script lives in <repo>/tools/pdc_toolkit/project.py
        candidates.append(Path(__file__).resolve().parents[2])
        for cand in candidates:
            try:
                cand = cand.resolve()
            except OSError:
                continue
            if cls._looks_like_game_dir(cand):
                if cand.name.lower() == "assets":
                    return cand.parent
                return cand
        raise ToolkitError(
            "cannot find the game folder (expected <folder>/assets/default.xex). "
            "Pass --game <folder containing assets/> or set PDC_GAME_DIR.")

    # ------------------------------------------------------------------ assets
    def asset_path(self, rel: str) -> Path:
        rel = _norm_rel(rel)
        path = _find_case_insensitive(self.assets_dir, rel)
        if path is None:
            raise ToolkitError(f"asset not found in '{self.assets_dir}': {rel}")
        return path

    def asset_rel(self, rel: str) -> str:
        path = self.asset_path(rel)
        return path.relative_to(self.assets_dir).as_posix()

    def list_assets(self, prefix: str = "") -> list[str]:
        prefix = _norm_rel(prefix).lower()
        result: list[str] = []
        for root, _dirs, files in os.walk(self.assets_dir):
            for name in files:
                rel = os.path.relpath(os.path.join(root, name), self.assets_dir).replace("\\", "/")
                if not prefix or rel.lower().startswith(prefix):
                    result.append(rel)
        return sorted(result)

    def cache_path(self, rel: str) -> Path:
        rel = _norm_rel(rel)
        return self.cache_dir.joinpath(*rel.split("\\"))

    def read_asset_raw(self, rel: str) -> bytes:
        """Return the uncompressed Asura bytes for a game asset (XCTD decoded if needed)."""
        src = self.asset_path(rel)
        cache_path = self.cache_path(rel)
        if self.use_cache and cache_path.is_file():
            try:
                if cache_path.stat().st_mtime >= src.stat().st_mtime:
                    return cache_path.read_bytes()
            except OSError:
                pass
        data = src.read_bytes()
        if xctd.is_xctd(data):
            raw = xctd.decompress_bytes(data)
        else:
            raw = data
        if self.use_cache:
            cache_path.parent.mkdir(parents=True, exist_ok=True)
            tmp = cache_path.with_suffix(cache_path.suffix + f".tmp{os.getpid()}")
            tmp.write_bytes(raw)
            os.replace(tmp, cache_path)
        return raw

    def read_mod_or_asset_raw(self, mod_name: str, rel: str) -> bytes:
        mod_path = self.mod_path(mod_name) / _norm_rel(rel)
        if mod_path.is_file():
            return mod_path.read_bytes()
        return self.read_asset_raw(rel)

    # -------------------------------------------------------------------- mods
    def mod_path(self, mod_name: str) -> Path:
        return self.mods_dir / mod_name

    def ensure_mod(self, mod_name: str) -> Path:
        if not re.fullmatch(r"[A-Za-z0-9._-]+", mod_name):
            raise ToolkitError("mod name may contain only letters, digits, '.', '_' and '-'")
        mod_dir = self.mod_path(mod_name)
        mod_dir.mkdir(parents=True, exist_ok=True)
        manifest = mod_dir / "mod.json"
        if not manifest.is_file():
            info = {
                "name": mod_name,
                "version": "1.0.0",
                "author": "",
                "description": "",
            }
            manifest.write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
        return mod_dir

    def write_mod_asset(self, mod_name: str, rel: str, data: bytes) -> Path:
        mod_dir = self.ensure_mod(mod_name)
        path = mod_dir.joinpath(*_norm_rel(rel).split("\\"))
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def read_manifest(self, mod_name: str) -> dict:
        path = self.mod_path(mod_name) / "mod.json"
        if not path.is_file():
            return {}
        try:
            return json.loads(path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            raise ToolkitError(f"cannot read {path}: {exc}") from exc

    def write_manifest(self, mod_name: str, info: dict) -> None:
        path = self.ensure_mod(mod_name) / "mod.json"
        path.write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")

    def active_file(self) -> Path:
        return self.mods_dir / "active.txt"

    def list_mods(self) -> list[str]:
        if not self.mods_dir.is_dir():
            return []
        names = []
        for entry in sorted(self.mods_dir.iterdir(), key=lambda p: p.name.lower()):
            if entry.is_dir() and not entry.name.startswith(".") and not entry.name.startswith("_"):
                if (entry / "mod.json").is_file() or any(entry.iterdir()):
                    names.append(entry.name)
        return names

    def read_active(self) -> list[str] | None:
        active = self.active_file()
        if not active.is_file():
            return None
        order = []
        for line in active.read_text(encoding="utf-8").splitlines():
            line = line.split("#", 1)[0].strip()
            if line and (self.mod_path(line)).is_dir() and line not in order:
                order.append(line)
        return order

    def resolved_mod_order(self) -> list[str]:
        active = self.read_active()
        if active is not None:
            return active
        return self.list_mods()

    def write_active(self, order: list[str]) -> None:
        self.mods_dir.mkdir(parents=True, exist_ok=True)
        lines = ["# PDC Pro Tour mod load order (first line wins)", *order]
        self.active_file().write_text("\n".join(lines) + "\n", encoding="utf-8")

    def enable_mod(self, mod_name: str) -> list[str]:
        if not self.mod_path(mod_name).is_dir():
            raise ToolkitError(f"mod folder not found: {self.mod_path(mod_name)}")
        existing = self.read_active()
        if existing is None:
            others = [m for m in self.list_mods() if m != mod_name]
            order = [mod_name] + others
        else:
            order = [mod_name] + [m for m in existing if m != mod_name]
        self.write_active(order)
        return order

    def disable_mod(self, mod_name: str) -> list[str]:
        existing = self.read_active()
        if existing is None:
            order = [m for m in self.list_mods() if m != mod_name]
        else:
            order = [m for m in existing if m != mod_name]
        self.write_active(order)
        return order


# ---------------------------------------------------------------------- operations

def unpack_asset(ctx: GameContext, rel: str, output: str) -> tuple[int, bool]:
    raw = ctx.read_asset_raw(rel)
    out = Path(output)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(raw)
    return len(raw), xctd.is_xctd(ctx.asset_path(rel).read_bytes())


def edit_text(ctx: GameContext, mod: str, key: str, value: str,
              text_file: str = "Text/Menu/Menu_En.asrBE") -> str:
    rel = ctx.asset_rel(text_file)
    data = ctx.read_mod_or_asset_raw(mod, rel)
    htext = asura.HText.from_bytes(data)
    old = htext.get_text(key)
    htext.set_text(key, value)
    ctx.write_mod_asset(mod, rel, htext.serialize())
    return old


def swap_character(ctx: GameContext, mod: str, target: str, source: str,
                   walkin: bool = True) -> list[str]:
    written = []
    src_model = ctx.asset_rel(f"Chars/{source}.asrBE")
    raw = ctx.read_asset_raw(src_model)
    ctx.write_mod_asset(mod, f"Chars/{target}.asrBE", raw)
    written.append(f"Chars/{target}.asrBE")
    if walkin:
        try:
            src_walk = ctx.asset_rel(f"Chars/{source}_Walkin.asrBE")
        except ToolkitError:
            src_walk = None
        if src_walk:
            wraw = ctx.read_asset_raw(src_walk)
            ctx.write_mod_asset(mod, f"Chars/{target}_Walkin.asrBE", wraw)
            written.append(f"Chars/{target}_Walkin.asrBE")
    return written


def normalize_env(name: str) -> str:
    n = name.strip().replace("\\", "/").split("/")[-1].lower()
    if n.endswith(".xbox360"):
        n = n[:-8]
    if n == "frontend":
        return "Frontend.xbox360"
    if n.isdigit():
        idx = int(n)
        if 1 <= idx <= 8:
            return f"env_{idx:02d}.xbox360"
    m = re.fullmatch(r"env[_-]?0*([1-8])", n)
    if m:
        return f"env_{int(m.group(1)):02d}.xbox360"
    raise ToolkitError(f"unknown env '{name}'; expected 1..8, env_01..env_08 or Frontend")


def swap_dartboard(ctx: GameContext, mod: str, env: str, source: str = "trainer") -> list[str]:
    target_env = normalize_env(env)
    if target_env == "Frontend.xbox360":
        raise ToolkitError("Frontend dartboard swap is not supported yet; use env_01..env_08")
    env_rel = f"Envs/{target_env}"
    env_data = bytearray(ctx.read_mod_or_asset_raw(mod, env_rel))
    if source.lower() == "trainer":
        src_raw = ctx.read_asset_raw("Darts/Board_Trainer.asrBE")
        source_names = BOARD_TRAINER
    else:
        source_env = normalize_env(source)
        src_raw = ctx.read_asset_raw(f"Envs/{source_env}")
        source_names = BOARD_ARENA_NAMES
    for target_name, role in BOARD_TARGETS:
        asura.replace_rscf_payload(env_data, target_name, src_raw, source_names[role])
    ctx.write_mod_asset(mod, env_rel, bytes(env_data))
    return [env_rel]


def _rscf_index_by_name(chunks, name: str, kind: int | None = None) -> int:
    low = name.lower()
    for idx, (_pos, _size, raw) in enumerate(chunks):
        if raw[:4] != b"FCSR":
            continue
        k, _t, _ds, rname, _off = asura.rscf_raw_info(raw)
        if rname.lower() == low and (kind is None or k == kind):
            return idx
    raise ToolkitError(f"RSCF resource not found: {name!r}")


def _chunk_index_by_name(chunks, name: str) -> int:
    for idx, (_pos, _size, raw) in enumerate(chunks):
        if raw[:4][::-1].decode("latin1") == name:
            return idx
    raise ToolkitError(f"chunk not found: {name!r}")


def swap_dartboard_model(ctx: GameContext, mod: str, env: str,
                         source: str = "trainer") -> list[str]:
    """Swap the arena dartboard's model + material + textures to the trainer board asset."""
    target_env = normalize_env(env)
    if target_env == "Frontend.xbox360":
        raise ToolkitError("Frontend dartboard model swap is not supported; use env_01..env_08")
    if source.lower() != "trainer":
        raise ToolkitError(
            "dartboard-model currently supports --source trainer only (the only other board "
            "model asset shipped in the game); custom models need the Asura model format")
    env_rel = ctx.asset_rel(f"Envs/{target_env}")
    env_data = ctx.read_mod_or_asset_raw(mod, env_rel)
    src_rel = ctx.asset_rel("Darts/Board_Trainer.asrBE")
    src_data = ctx.read_asset_raw(src_rel)
    ech, _ = asura.parse_raw_chunks(env_data)
    sch, _ = asura.parse_raw_chunks(src_data)
    replacements: dict[int, list[bytes]] = {}

    # 1) model RSCF payload: keep the resource name "Board_Pro" (the arena level references it).
    model_idx = _rscf_index_by_name(ech, "Board_Pro", 0)
    src_model_idx = _rscf_index_by_name(sch, "Board_Trainer", 0)
    _k, _t, env_ds, env_name, env_off = asura.rscf_raw_info(ech[model_idx][2])
    _sk, _st, src_ds, _sname, src_off = asura.rscf_raw_info(sch[src_model_idx][2])
    env_payload = ech[model_idx][2][env_off:env_off + env_ds]
    src_payload = sch[src_model_idx][2][src_off:src_off + src_ds]
    if env_ds < 20 or src_ds < 20:
        raise ToolkitError("unexpected Board_Pro/Board_Trainer model payload")
    env_mat = struct.unpack_from(">I", env_payload, 16)[0]
    src_mat = struct.unpack_from(">I", src_payload, 16)[0]
    replacements[model_idx] = [
        asura.build_rscf_chunk(ech[model_idx][2], env_name, 0, 10, src_payload)]

    # 2) material entry (MARE): replace the Board_Pro entry with Board_Trainer's 288-byte entry.
    env_mare_idx = _chunk_index_by_name(ech, "MARE")
    src_mare_idx = _chunk_index_by_name(sch, "MARE")
    env_mraw = ech[env_mare_idx][2]
    src_mraw = sch[src_mare_idx][2]
    ebody = bytearray(env_mraw[16:])
    sbody = src_mraw[16:]
    ecount = struct.unpack_from(">I", ebody, 0)[0]
    scount = struct.unpack_from(">I", sbody, 0)[0]
    if ecount == 0 or scount == 0:
        raise ToolkitError("empty MARE material table")
    esize = (len(ebody) - 4) // ecount
    ssize = (len(sbody) - 4) // scount
    src_entry = None
    for i in range(scount):
        off = 4 + i * ssize
        if struct.unpack_from(">I", sbody, off)[0] == src_mat:
            src_entry = sbody[off:off + ssize]
            break
    if src_entry is None:
        raise ToolkitError("Board_Trainer material entry not found in MARE")
    found = False
    for i in range(ecount):
        off = 4 + i * esize
        if struct.unpack_from(">I", ebody, off)[0] == env_mat:
            if ssize != esize:
                raise ToolkitError("MARE entry size mismatch")
            ebody[off:off + esize] = src_entry
            found = True
            break
    if not found:
        raise ToolkitError("Board_Pro material entry not found in arena MARE")
    replacements[env_mare_idx] = [env_mraw[:16] + bytes(ebody)]

    # 3) board textures: swap the arena board RSCF resources to the trainer ones (the trainer
    # material references the trainer texture keys/names, so their RSCFs must exist by name).
    tex_map = [
        (r"\graphics\board\board_eclipse_prolg.tga", r"\graphics\board\board_eclipse_trainer_pro.tga"),
        (r"\graphics\board\board_eclipse_prolg_nrm.tga", r"\graphics\board\board_eclipse_trainer_pro_nrm.tga"),
        (r"\graphics\board\board_eclipse_prolg_rel.tga", r"\graphics\board\board_eclipse_trainer_pro_rfl.tga"),
    ]
    for old_name, new_name in tex_map:
        tidx = _rscf_index_by_name(ech, old_name, 2)
        sidx = _rscf_index_by_name(sch, new_name, 2)
        replacements[tidx] = [sch[sidx][2]]

    out = asura.replace_chunk_indices(env_data, replacements)
    ctx.write_mod_asset(mod, env_rel, out)
    return [env_rel]


def list_asset_textures(ctx: GameContext, asset: str,
                        filter_text: str = "") -> list[tuple[str, int, str]]:
    rel = ctx.asset_rel(asset)
    data = ctx.read_asset_raw(rel)
    out = []
    needle = filter_text.lower()
    for ref in asura.iter_rscf_resources(data):
        if ref.kind != 2:
            continue
        if needle and needle not in ref.name.lower():
            continue
        payload = data[ref.data_offset:ref.data_offset + ref.data_size]
        out.append((ref.name, ref.data_size, texture.describe_payload(payload)))
    return out


def export_texture(ctx: GameContext, asset: str, name: str, output: str,
                   opaque: bool = False) -> str:
    rel = ctx.asset_rel(asset)
    data = ctx.read_asset_raw(rel)
    ref = asura.find_rscf(data, name)
    if ref is None:
        raise ToolkitError(f"texture resource not found in {rel}: {name!r}")
    payload = data[ref.data_offset:ref.data_offset + ref.data_size]
    out = Path(output)
    out.parent.mkdir(parents=True, exist_ok=True)
    if out.suffix.lower() == ".png":
        if payload[:4] != b"DDS ":
            raise ToolkitError(
                f"{ref.name} is {texture.describe_payload(payload)}; PNG export supports DDS "
                "DXT1/DXT5 textures only (export .dds to copy the raw payload)")
        w, h, rgba = texture.decode_dds_to_rgba(payload)
        out.write_bytes(texture.encode_png_rgba(w, h, rgba, include_alpha=not opaque))
    else:
        out.write_bytes(payload)
    return str(out)


def _texture_output_rel(name: str, ext: str) -> str:
    rel = _norm_rel(name)
    parts = [p for p in rel.split("\\") if p and p not in (".", "..")]
    if not parts:
        parts = ["texture"]
    last = parts[-1]
    dot = last.rfind(".")
    if dot > 0:
        last = last[:dot] + ext
    else:
        last += ext
    parts[-1] = last
    return "/".join(parts)


def export_all_textures(ctx: GameContext, asset: str, output_dir: str,
                        filter_text: str = "", as_dds: bool = False,
                        opaque: bool = False) -> tuple[int, int, list[str], str]:
    """Bulk-export every DDS texture resource in an asset (PNG by default).

    Returns (exported, skipped_non_dds, errors, output_dir).
    """
    rel = ctx.asset_rel(asset)
    data = ctx.read_asset_raw(rel)
    out_dir = Path(output_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    needle = filter_text.lower()
    ext = ".dds" if as_dds else ".png"
    exported = 0
    skipped = 0
    errors: list[str] = []
    used: set[str] = set()
    for ref in asura.iter_rscf_resources(data):
        if ref.kind != 2:
            continue
        if needle and needle not in ref.name.lower():
            continue
        payload = data[ref.data_offset:ref.data_offset + ref.data_size]
        if payload[:4] != b"DDS ":
            skipped += 1
            continue
        try:
            if as_dds:
                blob = payload
            else:
                w, h, rgba = texture.decode_dds_to_rgba(payload)
                blob = texture.encode_png_rgba(w, h, rgba, include_alpha=not opaque)
            out_rel = _texture_output_rel(ref.name, ext)
            base_rel = out_rel
            n = 2
            while out_rel.lower() in used:
                dot = base_rel.rfind(".")
                out_rel = (base_rel[:dot] + f"_{n}" + base_rel[dot:]) if dot > 0 else f"{base_rel}_{n}"
                n += 1
            used.add(out_rel.lower())
            dest = out_dir.joinpath(*out_rel.split("/"))
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(blob)
            exported += 1
        except Exception as exc:  # keep going; report per-texture failures
            errors.append(f"{ref.name}: {exc}")
    return exported, skipped, errors, str(out_dir)


def set_texture(ctx: GameContext, mod: str, asset: str, name: str, image_path: str,
                keep_alpha: bool = False) -> str:
    rel = ctx.asset_rel(asset)
    data = bytearray(ctx.read_mod_or_asset_raw(mod, rel))
    ref = asura.find_rscf(data, name)
    if ref is None:
        raise ToolkitError(f"texture resource not found in {rel}: {name!r}")
    if ref.kind != 2:
        raise ToolkitError(f"{name!r} is not a texture resource")
    target = bytes(data[ref.data_offset:ref.data_offset + ref.data_size])
    if target[:4] != b"DDS ":
        raise ToolkitError(
            f"{ref.name} is {texture.describe_payload(target)}; custom import supports DDS "
            "DXT1/DXT5 textures only (the XPR2 normal/reflection maps are read-only)")
    tinfo = texture.parse_dds_header(target)
    src = Path(image_path)
    if not src.is_file():
        raise ToolkitError(f"image file not found: {image_path}")
    raw_in = src.read_bytes()
    if raw_in[:4] == b"DDS ":
        iinfo = texture.parse_dds_header(raw_in)
        if (iinfo.width, iinfo.height, iinfo.fourcc) != (tinfo.width, tinfo.height, tinfo.fourcc):
            raise ToolkitError(
                f"DDS must be {tinfo.width}x{tinfo.height} {tinfo.fourcc}, got "
                f"{iinfo.width}x{iinfo.height} {iinfo.fourcc}")
        if len(raw_in) != len(target):
            raise ToolkitError(
                f"DDS is {len(raw_in)} bytes but the target texture is {len(target)} bytes "
                f"(keep the same {tinfo.mips} mip levels and format)")
        new_payload = raw_in
    elif raw_in[:8] == b"\x89PNG\r\n\x1a\n":
        w, h, rgba = texture.decode_png_rgba(raw_in)
        new_payload = texture.encode_dds_like(target, w, h, rgba)
    else:
        raise ToolkitError("image must be a PNG or DDS (DXT1/DXT5) file")
    if keep_alpha and tinfo.fourcc == "DXT5":
        # Keep the target's original DXT5 alpha blocks bit-for-bit (wire/rim/gloss masks).
        new_payload = texture.preserve_dxt5_alpha(new_payload, target)
    data[ref.data_offset:ref.data_offset + len(new_payload)] = new_payload
    ctx.write_mod_asset(mod, rel, bytes(data))
    return rel


def set_tv_logo(ctx: GameContext, mod: str, image_path: str) -> tuple[str, str]:
    src = Path(image_path)
    if not src.is_file():
        raise ToolkitError(f"image file not found: {image_path}")
    ext = src.suffix.lower()
    if ext == ".jpeg":
        ext = ".jpg"
    if ext not in (".png", ".jpg", ".bmp"):
        raise ToolkitError("TV logo must be a PNG, JPG or BMP image")
    rel = f"tv_logo{ext}"
    ctx.write_mod_asset(mod, rel, src.read_bytes())
    info = ctx.read_manifest(mod)
    info["tv_logo"] = rel
    ctx.write_manifest(mod, info)
    return rel, str((ctx.mod_path(mod) / rel).resolve())


def swap_arena(ctx: GameContext, mod: str, target_env: str, source_env: str,
               loading_screen: bool = False) -> list[str]:
    target = normalize_env(target_env)
    source = normalize_env(source_env)
    raw = ctx.read_asset_raw(f"Envs/{source}")
    written = []
    env_rel = f"Envs/{target}"
    ctx.write_mod_asset(mod, env_rel, raw)
    written.append(env_rel)
    if loading_screen and target != "Frontend.xbox360" and source != "Frontend.xbox360":
        t_idx = int(target.split("_")[1].split(".")[0])
        s_idx = int(source.split("_")[1].split(".")[0])
        try:
            load_raw = ctx.read_asset_raw(f"GUIMenu/loadenv{s_idx}.guiBE")
            load_rel = f"GUIMenu/loadenv{t_idx}.guiBE"
            ctx.write_mod_asset(mod, load_rel, load_raw)
            written.append(load_rel)
        except ToolkitError:
            pass
    return written


def swap_fmv(ctx: GameContext, mod: str, name: str, bik_path: str) -> str:
    src = Path(bik_path)
    if not src.is_file():
        raise ToolkitError(f"Bink file not found: {bik_path}")
    clean = name.strip()
    if clean.lower().endswith(".bik"):
        clean = clean[:-4]
    if not clean:
        raise ToolkitError("FMV name is empty")
    # Preserve the game's filename casing when the FMV already exists.
    rel = f"FMV/{clean}.bik"
    try:
        rel = ctx.asset_rel(rel)
    except ToolkitError:
        pass
    ctx.write_mod_asset(mod, rel, src.read_bytes())
    return rel


def load_streaming_bank(ctx: GameContext, mod: str) -> asura.AstsBank:
    rel = "Sounds/StreamingSounds.asrBE"
    data = ctx.read_mod_or_asset_raw(mod, rel)
    return asura.AstsBank(data)


def list_songs(ctx: GameContext) -> list[tuple[str, int, str]]:
    bank = asura.AstsBank(ctx.read_asset_raw("Sounds/StreamingSounds.asrBE"))
    result = []
    for entry in bank.entries:
        kind = "XMA2" if entry.data[:4] == b"RIFF" else "?"
        if entry.data[:4] == b"RIFF" and len(entry.data) >= 22:
            tag = struct.unpack_from("<H", entry.data, 20)[0]
            kind = f"XMA2(0x{tag:04x})" if tag == 0x0166 else f"tag 0x{tag:04x}"
        result.append((entry.name, len(entry.data), kind))
    return result


def swap_song(ctx: GameContext, mod: str, target: str, source: str) -> str:
    rel = "Sounds/StreamingSounds.asrBE"
    bank = asura.AstsBank(ctx.read_mod_or_asset_raw(mod, rel))
    if bank.find(source) is None:
        raise ToolkitError(f"source stream not found: {source}")
    if bank.find(target) is None:
        raise ToolkitError(f"target stream not found: {target}")
    bank.copy_payload(target, source)
    ctx.write_mod_asset(mod, rel, bank.serialize())
    return rel


def import_song(ctx: GameContext, mod: str, target: str, wav_path: str) -> str:
    src = Path(wav_path)
    if not src.is_file():
        raise ToolkitError(f"WAV file not found: {wav_path}")
    payload = src.read_bytes()
    if len(payload) < 20 or payload[:4] != b"RIFF" or payload[8:12] != b"WAVE":
        raise ToolkitError("not a RIFF/WAVE file")
    tag = struct.unpack_from("<H", payload, 20)[0]
    if tag != 0x0166:
        raise ToolkitError(
            f"stream WAV format tag is 0x{tag:04x}; the title expects XMA2 (0x0166) here. "
            "Use a PCM WAV with the between-sets song feature or an XMA2-encoded WAV.")
    rel = "Sounds/StreamingSounds.asrBE"
    bank = asura.AstsBank(ctx.read_mod_or_asset_raw(mod, rel))
    if bank.find(target) is None:
        raise ToolkitError(f"target stream not found: {target}")
    bank.replace_payload(target, payload)
    ctx.write_mod_asset(mod, rel, bank.serialize())
    return rel


def set_set_break_song(ctx: GameContext, mod: str, wav_path: str) -> tuple[str, str]:
    src = Path(wav_path)
    if not src.is_file():
        raise ToolkitError(f"WAV file not found: {wav_path}")
    payload = src.read_bytes()
    if len(payload) < 44 or payload[:4] != b"RIFF" or payload[8:12] != b"WAVE":
        raise ToolkitError("not a RIFF/WAVE file")
    tag = struct.unpack_from("<H", payload, 20)[0]
    if tag not in (1, 3):
        raise ToolkitError(
            f"between-sets song must be PCM (tag 1) or float WAV (tag 3), got 0x{tag:04x}")
    rel = "audio/setbreak.wav"
    ctx.write_mod_asset(mod, rel, payload)
    info = ctx.read_manifest(mod)
    info.pop("180_song", None)  # migrate old manifests to the new key
    info["set_break_song"] = rel
    ctx.write_manifest(mod, info)
    return rel, str((ctx.mod_path(mod) / rel).resolve())



# ---------------------------------------------------------------------------
# New roster characters (actual dplr roster entries injected by the loader hook)
# ---------------------------------------------------------------------------

CUSTOM_BODIES = [
    "Cust_Man_00", "Cust_Man_01", "Cust_Man_02",
    "Cust_Man_03", "Cust_Man_04", "Cust_Man_05",
    "Cust_Fem_00", "Cust_Fem_01",
]
CHAR_MANIFEST_FILE = "characters.json"
SHIRT_VARIANTS = [f"{i:02d}" for i in range(1, 18)]

_DEFAULT_COSMETICS = {
    "man": {
        "skin": "01",
        "hair": "Hair_Male_00",
        "eyeball": "Cust_Man_eyeball_01",
        "glasses": "",
    },
    "fem": {
        "skin": "01",
        "hair": "Fem_Hair_01",
        "eyeball": "Cust_Fem_eyeball_01",
        "glasses": "",
    },
}


def _character_gender(body: str) -> str:
    return "fem" if body.startswith("Cust_Fem_") else "man"


def load_characters(ctx: GameContext, mod: str) -> dict:
    path = ctx.mod_path(mod) / CHAR_MANIFEST_FILE
    if not path.is_file():
        return {"characters": []}
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ToolkitError(f"cannot read {path}: {exc}") from exc
    if not isinstance(data, dict) or not isinstance(data.get("characters"), list):
        return {"characters": []}
    return data


def save_characters(ctx: GameContext, mod: str, data: dict) -> None:
    ctx.ensure_mod(mod)
    path = ctx.mod_path(mod) / CHAR_MANIFEST_FILE
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def list_characters(ctx: GameContext, mod: str) -> list[dict]:
    return list(load_characters(ctx, mod)["characters"])


def _find_character(data: dict, char_id: str) -> dict | None:
    wanted = char_id.strip().lower()
    for entry in data["characters"]:
        if str(entry.get("id", "")).strip().lower() == wanted:
            return entry
    return None


def _make_prefix(char_id: str, others: list[str]) -> str:
    import hashlib
    clean = re.sub(r"[^A-Za-z0-9]", "", char_id).upper()
    base = ("Mod" + clean)[:11]
    digest = hashlib.sha1(char_id.encode("utf-8")).hexdigest().upper()
    candidates = []
    candidates.append((base + "0000000000")[:11])
    for i in range(len(digest)):
        for j in range(i + 1, len(digest) + 1):
            token = digest[i:j]
            candidates.append((base + token)[:11])
            if len(candidates) > 200:
                break
    used = {str(x).upper() for x in others}
    for cand in candidates:
        cand = cand[:11]
        if len(cand) == 11 and cand.upper() not in used:
            return cand
    n = 0
    while True:
        cand = ("Mod" + clean + f"{n:08d}")[:11]
        if cand.upper() not in used:
            return cand
        n += 1


def _character_body_assets(body: str) -> dict:
    c = _DEFAULT_COSMETICS[_character_gender(body)]
    return {
        "body": body,
        "skin_asset": f"{body}_Skin_{c['skin']}",
        "hair_asset": c["hair"],
        "eyeball_asset": c["eyeball"],
        "glasses_asset": c["glasses"],
    }


def _normalize_skin_asset(body: str, value: str | None) -> str:
    if value is None or not str(value).strip():
        return f"{body}_Skin_01"
    text = str(value).strip()
    if text.isdigit():
        n = int(text)
        if 1 <= n <= 3:
            return f"{body}_Skin_{n:02d}"
    prefix = f"{body}_Skin_"
    if text.startswith(prefix):
        suffix = text[len(prefix):]
        if suffix.isdigit() and 1 <= int(suffix) <= 3:
            return f"{body}_Skin_{int(suffix):02d}"
    raise ToolkitError(f"skin_asset must be {body}_Skin_01..03 for body {body}, got {value!r}")


def _normalize_hair_asset(body: str, value: str | None) -> str:
    female = _character_gender(body) == "fem"
    default = "Fem_Hair_01" if female else "Hair_Male_00"
    if value is None or not str(value).strip():
        return default
    text = str(value).strip()
    if text.isdigit():
        n = int(text)
        if female:
            if 1 <= n <= 15:
                return f"Fem_Hair_{n:02d}"
        elif 0 <= n <= 16:
            return f"Hair_Male_{n:02d}"
    if female and text.startswith("Fem_Hair_"):
        suffix = text[len("Fem_Hair_"):]
        if suffix.isdigit() and 1 <= int(suffix) <= 15:
            return f"Fem_Hair_{int(suffix):02d}"
    if not female and text.startswith("Hair_Male_"):
        suffix = text[len("Hair_Male_"):]
        if suffix.isdigit() and 0 <= int(suffix) <= 16:
            return f"Hair_Male_{int(suffix):02d}"
    if not female and text.lower() in ("none", "bald", "00"):
        return "Hair_Male_00"
    raise ToolkitError(
        f"hair_asset {value!r} is not valid for body {body}: use "
        + ("Fem_Hair_01..15" if female else "Hair_Male_00..16"))


def _normalize_eyeball_asset(body: str, value: str | None) -> str:
    female = _character_gender(body) == "fem"
    prefix = "Cust_Fem_eyeball_" if female else "Cust_Man_eyeball_"
    default = prefix + "01"
    if value is None or not str(value).strip():
        return default
    text = str(value).strip()
    if text.isdigit():
        n = int(text)
        if 1 <= n <= 4:
            return f"{prefix}{n:02d}"
    if text.startswith(prefix):
        suffix = text[len(prefix):]
        if suffix.isdigit() and 1 <= int(suffix) <= 4:
            return f"{prefix}{int(suffix):02d}"
    raise ToolkitError(f"eyeball_asset must be {prefix}01..04, got {value!r}")


def _find_shirt_diffuse(data: bytes | bytearray) -> asura.RscfRef:
    """Locate the shirt diffuse texture RSCF resource in a custom shirt archive."""
    candidates = []
    for chunk in asura.iter_chunks(data):
        if chunk.name != "RSCF":
            continue
        kind, dtype, dsize = struct.unpack_from(">III", data, chunk.body_offset)
        if kind != 2:
            continue
        name_start = chunk.body_offset + 12
        end = bytes(data).find(b"\0", name_start, min(chunk.body_end, name_start + 512))
        if end < 0:
            continue
        name = bytes(data[name_start:end]).decode("latin1")
        low = name.replace("/", "\\").lower()
        basename = low.rsplit("\\", 1)[-1]
        if "\\genericshirts\\" in low or basename.startswith("ae_shirt_"):
            if low.endswith(("_n.tga", "_nd.tga", "_mask.tga", "_t.tga")):
                continue
            name_len = (end - name_start + 1 + 3) & ~3
            candidates.append(asura.RscfRef(chunk, name, kind, dtype, dsize,
                                            name_start + name_len))
    if not candidates:
        raise ToolkitError("no shirt diffuse texture found in shirt asset")
    diffuse = [c for c in candidates if c.data_size > 100_000]
    ref = max(diffuse or candidates, key=lambda c: c.data_size)
    if data[ref.data_offset:ref.data_offset + 4] != b"DDS ":
        raise ToolkitError(f"shirt texture {ref.name!r} is not a DDS payload")
    return ref


def _find_skin_diffuse(data: bytes | bytearray, part: str) -> asura.RscfRef:
    """Locate the head or arms diffuse texture RSCF resource in a skin archive."""
    part = part.strip().lower()
    if part not in ("head", "arms"):
        raise ToolkitError(f"skin texture part must be 'head' or 'arms', got {part!r}")
    candidates = []
    for chunk in asura.iter_chunks(data):
        if chunk.name != "RSCF":
            continue
        kind, dtype, dsize = struct.unpack_from(">III", data, chunk.body_offset)
        if kind != 2:
            continue
        name_start = chunk.body_offset + 12
        end = bytes(data).find(b"\0", name_start, min(chunk.body_end, name_start + 512))
        if end < 0:
            continue
        name = bytes(data[name_start:end]).decode("latin1")
        basename = name.replace("/", "\\").split("\\")[-1].lower()
        if f"_{part}_" not in basename:
            continue
        if basename.endswith(("_n.tga", "_nd.tga", "_mask.tga")):
            continue
        name_len = (end - name_start + 1 + 3) & ~3
        offset = name_start + name_len
        if offset + 4 > len(data) or bytes(data[offset:offset + 4]) != b"DDS ":
            continue
        candidates.append(asura.RscfRef(chunk, name, kind, dtype, dsize, offset))
    if not candidates:
        raise ToolkitError(f"no {part} diffuse texture found in skin archive")
    return max(candidates, key=lambda c: c.data_size)


def _replace_dds_rscf(data: bytearray, ref: asura.RscfRef, image_path: str) -> None:
    """Replace one DDS RSCF payload from a PNG or matching DDS file."""
    original = bytes(data[ref.data_offset:ref.data_offset + ref.data_size])
    try:
        tinfo = texture.parse_dds_header(original)
    except texture.TextureError as exc:
        raise ToolkitError(f"texture {ref.name!r}: {exc}") from exc
    src = Path(image_path)
    if not src.is_file():
        raise ToolkitError(f"texture image not found: {image_path}")
    raw = src.read_bytes()
    try:
        if raw[:4] == b"DDS ":
            iinfo = texture.parse_dds_header(raw)
            if (iinfo.width, iinfo.height, iinfo.fourcc) != (
                    tinfo.width, tinfo.height, tinfo.fourcc):
                raise ToolkitError(
                    f"DDS must be {tinfo.width}x{tinfo.height} {tinfo.fourcc}, got "
                    f"{iinfo.width}x{iinfo.height} {iinfo.fourcc}")
            if len(raw) != len(original):
                raise ToolkitError(
                    f"DDS is {len(raw)} bytes but the target texture is {len(original)} "
                    f"bytes (keep the same {tinfo.mips} mip levels and format)")
            new_payload = raw
        elif raw[:8] == b"\x89PNG\r\n\x1a\n":
            w, h, rgba = texture.decode_png_rgba(raw)
            if (w, h) != (tinfo.width, tinfo.height):
                raise ToolkitError(
                    f"PNG is {w}x{h}, expected {tinfo.width}x{tinfo.height} "
                    f"(same size as the base texture)")
            new_payload = texture.encode_dds_like(original, w, h, rgba)
        else:
            raise ToolkitError("texture image must be a PNG or DDS (DXT1/DXT5) file")
    except texture.TextureError as exc:
        raise ToolkitError(f"cannot encode texture: {exc}") from exc
    data[ref.data_offset:ref.data_offset + ref.data_size] = new_payload


def _apply_shirt_texture(shirt_raw: bytearray, image_path: str) -> None:
    _replace_dds_rscf(shirt_raw, _find_shirt_diffuse(shirt_raw), image_path)


def _apply_skin_texture(skin_raw: bytearray, part: str, image_path: str) -> None:
    _replace_dds_rscf(skin_raw, _find_skin_diffuse(skin_raw, part), image_path)


def _rename_archive_asset(raw: bytearray, old_name: str, new_name: str) -> bool:
    """Rewrite the embedded model name inside a copied body-part archive.

    The model plus the HSKN/HMPT/HSBB side chunks carry the stock asset name (for example
    Cust_Man_02_Skin_02). The runtime registers the resource under that embedded name, while
    the character's appearance lookup asks for the stock slot key. Rewriting the embedded name
    to the character's unique ``<prefix>_Skin_01`` / ``<prefix>_Shirt_01`` name (same fixed
    length as the stock name, so the archive layout is unchanged) lets the runtime redirect
    find the modded model regardless of which skin/shirt lookup slot was allocated.
    """
    if old_name == new_name:
        return False
    if len(old_name) != len(new_name):
        raise ToolkitError(
            f"cannot rename embedded asset {old_name!r} to {new_name!r}: length differs")
    old = old_name.encode("ascii")
    new = new_name.encode("ascii")
    if bytes(raw).find(old) < 0:
        return False
    raw[:] = bytes(raw).replace(old, new)
    return True


_CHARACTER_PATH_RE = re.compile(rb"(\\characters\\)([^\\\x00]{1,64})(\\)")


def _is_texture_namespace_token(name: str) -> bool:
    return len(name) >= 5 and name[0] == "z" and all(
        c in "0123456789abcdef" for c in name[1:])


def _texture_namespace_token(prefix: str, directory: str) -> str:
    """Return a same-length, per-character directory token for an archive texture path.

    The engine indexes embedded character textures by their RSCF resource path and the
    material table (``MARE``) stores the matching 32-bit name key. Every copied shirt/skin
    archive originally points at stock directories such as
    ``\\graphics\\characters\\genericshirts\\...`` or ``\\graphics\\characters\\cust_man_05\\...``.
    Two custom characters using the same stock shirt/skin variant therefore load textures
    under the same names and the renderer reuses one of them for both models. Replacing the
    directory component after ``\\characters\\`` with a deterministic token derived from the
    character prefix gives each character its own texture namespace. Tokens keep the exact
    original length so all archive offsets and any embedded path copies stay valid.
    """
    if _is_texture_namespace_token(directory):
        return directory
    digest = hashlib.sha1(f"{prefix}|{directory.lower()}".encode("ascii")).hexdigest()
    return "z" + digest[:max(0, len(directory) - 1)]


def _texture_lookup_key(resource_name: str) -> int:
    """Mirror the engine's texture name key: ``\\graphics`` prefix and extension stripped."""
    rel = resource_name.replace("/", "\\")
    if rel.lower().startswith("\\graphics\\"):
        rel = rel[len("\\graphics"):]
    dot = rel.rfind(".")
    if dot > rel.rfind("\\"):
        rel = rel[:dot]
    return asura.hash31(rel)


def _replace_outside_texture_payloads(raw: bytearray, old: bytes, new: bytes) -> None:
    """Replace a fixed-size value everywhere except inside embedded texture bitmaps."""
    protected = []
    for ref in asura.iter_rscf_resources(raw):
        if ref.kind == 2:
            protected.append((ref.data_offset, ref.data_offset + ref.data_size))
    protected.sort()
    out = bytearray()
    last = 0
    for start, end in protected:
        if start > last:
            out += bytes(raw[last:start]).replace(old, new)
        out += raw[start:end]
        last = end
    if last < len(raw):
        out += bytes(raw[last:]).replace(old, new)
    raw[:] = out


def _unique_material_id(prefix: str, old_id: int) -> int:
    """Derive a stable per-character material ID from a stock material ID."""
    value = asura.hash31(f"{prefix}|material|{old_id:08x}")
    if value in (0, 0xFFFFFFFF) or value == old_id:
        value = (old_id ^ 0x9E3779B9) & 0xFFFFFFFF
    return value


def _archive_material_ids(raw: bytearray) -> list[int]:
    """Return the material IDs in the archive's MARE table (if any)."""
    for chunk in asura.iter_chunks(raw):
        if chunk.name != "MARE":
            continue
        body = bytes(raw[chunk.body_offset:chunk.body_end])
        if len(body) < 4:
            return []
        count = struct.unpack_from(">I", body, 0)[0]
        if count <= 0 or 4 + count * 4 > len(body):
            return []
        entry_size = (len(body) - 4) // count
        if entry_size < 4:
            return []
        ids = []
        for i in range(count):
            mid = struct.unpack_from(">I", body, 4 + i * entry_size)[0]
            if mid not in (0, 0xFFFFFFFF):
                ids.append(mid)
        return ids
    return []


def _uniquify_archive_textures(raw: bytearray, prefix: str) -> bool:
    """Namespace embedded ``\\characters\\<dir>\\`` texture paths, MARE keys and material IDs.

    Texture names alone are not enough: every archive copied from the same stock shirt/skin
    variant also carries the same MARE material ID (stored in the model resource and MARE),
    so the renderer's material cache would otherwise reuse the first character's material
    and its diffuse texture for every character using that variant.
    """
    old_names = [ref.name for ref in asura.iter_rscf_resources(raw) if ref.kind == 2]
    old_keys: list[tuple[int, int]] = []
    for old_name in old_names:
        def rename_name(match: re.Match[bytes]) -> bytes:
            old = match.group(2).decode("latin1")
            token = _texture_namespace_token(prefix, old)
            if token == old:
                return match.group(0)
            return match.group(1) + token.encode("ascii") + match.group(3)

        new_name = _CHARACTER_PATH_RE.sub(rename_name, old_name.encode("latin1")).decode("latin1")
        if new_name != old_name:
            old_keys.append((_texture_lookup_key(old_name), _texture_lookup_key(new_name)))

    changed = False

    def repl(match: re.Match[bytes]) -> bytes:
        nonlocal changed
        old = match.group(2).decode("latin1")
        token = _texture_namespace_token(prefix, old)
        if token == old:
            return match.group(0)
        changed = True
        return match.group(1) + token.encode("ascii") + match.group(3)

    patched = _CHARACTER_PATH_RE.sub(repl, bytes(raw))
    if changed:
        raw[:] = patched
    for old_key, new_key in old_keys:
        if old_key != new_key:
            _replace_outside_texture_payloads(
                raw, struct.pack(">I", old_key), struct.pack(">I", new_key))
            changed = True
    if changed:
        # Remap material IDs only together with the texture namespace so repeated
        # refreshes / texture imports on an already-migrated archive stay idempotent.
        for old_mid in _archive_material_ids(raw):
            new_mid = _unique_material_id(prefix, old_mid)
            if new_mid != old_mid:
                _replace_outside_texture_payloads(
                    raw, struct.pack(">I", old_mid), struct.pack(">I", new_mid))
    return changed


def _copy_character_assets(ctx: GameContext, mod: str, entry: dict,
                           shirt_texture: str | None = None,
                           skin_head_texture: str | None = None,
                           skin_arms_texture: str | None = None,
                           reuse_existing_shirt: bool = False,
                           reuse_existing_skin: bool = False) -> list[str]:
    body = entry["body"]
    prefix = entry["prefix"]
    if body not in CUSTOM_BODIES:
        raise ToolkitError(
            f"unknown body model '{body}'; expected one of: {', '.join(CUSTOM_BODIES)}")
    written = []
    # Base body animation archive + walk-in animation under the new 11-char prefix.
    for suffix, target_suffix in (("", ""), ("_Walkin", "_Walkin")):
        src_rel = ctx.asset_rel(f"Chars/{body}{suffix}.asrBE")
        raw = ctx.read_asset_raw(src_rel)
        rel = f"Chars/{prefix}{target_suffix}.asrBE"
        ctx.write_mod_asset(mod, rel, raw)
        written.append(rel)
    # Shirt/outfit archive (contains the torso mesh and outfit/leg textures).
    shirt_no = str(entry.get("shirt", "05")).zfill(2)
    shirt_name = entry.get("shirt_asset") or f"{body}_Shirt_{shirt_no}"
    rel = f"Chars/{prefix}_Shirt_01.asrBE"
    existing = ctx.mod_path(mod) / rel
    if reuse_existing_shirt and not shirt_texture and existing.is_file():
        shirt_raw = bytearray(existing.read_bytes())
        changed = _rename_archive_asset(shirt_raw, shirt_name, f"{prefix}_Shirt_01")
        changed = _uniquify_archive_textures(shirt_raw, prefix) or changed
        if changed:
            ctx.write_mod_asset(mod, rel, bytes(shirt_raw))
        written.append(rel)
    else:
        src_rel = ctx.asset_rel(f"Chars/{shirt_name}.asrBE")
        shirt_raw = bytearray(ctx.read_asset_raw(src_rel))
        _rename_archive_asset(shirt_raw, shirt_name, f"{prefix}_Shirt_01")
        if shirt_texture:
            _apply_shirt_texture(shirt_raw, shirt_texture)
        _uniquify_archive_textures(shirt_raw, prefix)
        ctx.write_mod_asset(mod, rel, bytes(shirt_raw))
        written.append(rel)
    # Skin archive (head/arms mesh, face and skin textures). It is only written when
    # custom face/arms textures are in effect; untouched characters use the stock skin
    # tone directly and do not consume the limited stock skin lookup slots at runtime.
    skin_rel = f"Chars/{prefix}_Skin_01.asrBE"
    skin_existing = ctx.mod_path(mod) / skin_rel
    has_new_skin_texture = bool(skin_head_texture or skin_arms_texture)
    custom_skin = has_new_skin_texture or bool(
        entry.get("skin_head_texture") or entry.get("skin_arms_texture"))
    skin_asset = _normalize_skin_asset(body, entry.get("skin_asset"))
    custom_skin_name = f"{prefix}_Skin_01"
    if not custom_skin:
        if skin_existing.is_file():
            skin_existing.unlink()
    elif reuse_existing_skin and not has_new_skin_texture and skin_existing.is_file():
        skin_raw = bytearray(skin_existing.read_bytes())
        changed = _rename_archive_asset(skin_raw, skin_asset, custom_skin_name)
        changed = _uniquify_archive_textures(skin_raw, prefix) or changed
        if changed:
            ctx.write_mod_asset(mod, skin_rel, bytes(skin_raw))
        written.append(skin_rel)
    else:
        if reuse_existing_skin and skin_existing.is_file():
            # Keep any custom texture on the other skin part (head vs arms).
            skin_raw = bytearray(skin_existing.read_bytes())
            changed = _rename_archive_asset(skin_raw, skin_asset, custom_skin_name)
        else:
            src_rel = ctx.asset_rel(f"Chars/{skin_asset}.asrBE")
            skin_raw = bytearray(ctx.read_asset_raw(src_rel))
            _rename_archive_asset(skin_raw, skin_asset, custom_skin_name)
            changed = True
        if skin_head_texture:
            _apply_skin_texture(skin_raw, "head", skin_head_texture)
            changed = True
        if skin_arms_texture:
            _apply_skin_texture(skin_raw, "arms", skin_arms_texture)
            changed = True
        changed = _uniquify_archive_textures(skin_raw, prefix) or changed
        if changed:
            ctx.write_mod_asset(mod, skin_rel, bytes(skin_raw))
        written.append(skin_rel)
    return written


def add_character(ctx: GameContext, mod: str, char_id: str, *,
                  first: str, last: str, nickname: str = "",
                  body: str = "Cust_Man_00", shirt: str = "05",
                  skin_asset: str | None = None, hair_asset: str | None = None,
                  eyeball_asset: str | None = None, glasses_asset: str | None = None,
                  shirt_texture: str | None = None,
                  skin_head_texture: str | None = None,
                  skin_arms_texture: str | None = None,
                  walkout_song: str | None = None,
                  rank: int = 50, average: float = 90.0, weight: int = 24,
                  nationality: int = 0, base_pro: str = "Taylor") -> tuple[dict, list[str]]:
    if not re.fullmatch(r"[A-Za-z0-9_-]+", char_id):
        raise ToolkitError("character id may contain only letters, digits, '_' and '-'")
    if body not in CUSTOM_BODIES:
        raise ToolkitError(f"unknown body model '{body}'; expected one of: {', '.join(CUSTOM_BODIES)}")
    shirt_no = str(shirt).zfill(2)
    if shirt_no not in SHIRT_VARIANTS:
        raise ToolkitError(f"shirt variant must be 01..17, got {shirt!r}")
    for label, value, limit in (("first name", first, 15), ("last name", last, 15),
                                ("nickname", nickname, 23)):
        if len(value) > limit:
            raise ToolkitError(f"{label} is too long ({len(value)} > {limit} characters)")
    if not first.strip() or not last.strip():
        raise ToolkitError("first and last name are required")
    if not (0 <= int(rank) <= 255):
        raise ToolkitError("rank must be 0..255")
    if not (14 <= int(weight) <= 29):
        raise ToolkitError("weight must be 14..29 grams")
    data = load_characters(ctx, mod)
    entry = _find_character(data, char_id)
    existing = dict(entry) if entry is not None else None
    if entry is None:
        other_prefixes = [e.get("prefix", "") for e in data["characters"]]
        entry = {"id": char_id, "prefix": _make_prefix(char_id, other_prefixes)}
        data["characters"].append(entry)
    skin_value = _normalize_skin_asset(
        body, skin_asset if skin_asset is not None else (existing or {}).get("skin_asset"))
    hair_value = _normalize_hair_asset(
        body, hair_asset if hair_asset is not None else (existing or {}).get("hair_asset"))
    eyeball_value = _normalize_eyeball_asset(
        body, eyeball_asset if eyeball_asset is not None else (existing or {}).get("eyeball_asset"))
    glasses_value = glasses_asset if glasses_asset is not None else (
        existing or {}).get("glasses_asset", "")
    if glasses_value:
        raise ToolkitError("glasses are not available for new roster characters (leave empty)")
    entry.update({
        "id": char_id,
        "first": first.strip(),
        "last": last.strip(),
        "nickname": nickname.strip(),
        "body": body,
        "shirt": shirt_no,
        "shirt_asset": f"{body}_Shirt_{shirt_no}",
        "skin_asset": skin_value,
        "hair_asset": hair_value,
        "eyeball_asset": eyeball_value,
        "glasses_asset": glasses_value,
        "rank": int(rank),
        "average": float(average),
        "weight": int(weight),
        "nationality": int(nationality),
        "base_pro": base_pro,
    })
    if walkout_song:
        entry["walkout_song"], _ = _store_walkout_song(ctx, mod, entry, walkout_song)
    if shirt_texture:
        entry["shirt_texture"] = Path(shirt_texture).name
    unchanged_shirt = (
        existing is not None
        and existing.get("body") == body
        and str(existing.get("shirt", "")).zfill(2) == shirt_no
        and existing.get("prefix") == entry.get("prefix")
    )
    unchanged_skin = (
        existing is not None
        and existing.get("body") == body
        and _normalize_skin_asset(body, existing.get("skin_asset")) == skin_value
        and existing.get("prefix") == entry.get("prefix")
    )
    if not unchanged_skin:
        # Changing body or skin tone drops custom face/arms textures; the stock skin tone
        # of the new body/skin_asset is used until textures are applied again.
        entry.pop("skin_head_texture", None)
        entry.pop("skin_arms_texture", None)
    if skin_head_texture:
        entry["skin_head_texture"] = Path(skin_head_texture).name
    if skin_arms_texture:
        entry["skin_arms_texture"] = Path(skin_arms_texture).name
    written = _copy_character_assets(
        ctx, mod, entry, shirt_texture=shirt_texture,
        skin_head_texture=skin_head_texture, skin_arms_texture=skin_arms_texture,
        reuse_existing_shirt=unchanged_shirt, reuse_existing_skin=unchanged_skin)
    save_characters(ctx, mod, data)
    return entry, written


def _store_walkout_song(ctx: GameContext, mod: str, entry: dict, wav_path: str) -> tuple[str, Path]:
    src = Path(wav_path)
    if not src.is_file():
        raise ToolkitError(f"WAV file not found: {wav_path}")
    payload = src.read_bytes()
    if len(payload) < 44 or payload[:4] != b"RIFF" or payload[8:12] != b"WAVE":
        raise ToolkitError("not a RIFF/WAVE file")
    tag = struct.unpack_from("<H", payload, 20)[0]
    if tag not in (1, 3):
        raise ToolkitError(
            f"walkout song must be PCM (tag 1) or float WAV (tag 3), got 0x{tag:04x}")
    rel = f"audio/char_{entry['id']}_walkout.wav"
    ctx.write_mod_asset(mod, rel, payload)
    return rel, (ctx.mod_path(mod) / rel)


def set_character_shirt_texture(ctx: GameContext, mod: str, char_id: str,
                                image_path: str) -> str:
    data = load_characters(ctx, mod)
    entry = _find_character(data, char_id)
    if entry is None:
        raise ToolkitError(f"character '{char_id}' not found in {CHAR_MANIFEST_FILE}")
    if entry.get("body") not in CUSTOM_BODIES:
        body = "Cust_Man_00"
        entry["body"] = body
        entry.setdefault("shirt", "05")
        entry.setdefault("shirt_asset", f"{body}_Shirt_05")
        entry["prefix"] = entry.get("prefix") or _make_prefix(entry["id"], [])
    written = _copy_character_assets(ctx, mod, entry, shirt_texture=image_path,
                                     reuse_existing_skin=True)
    entry["shirt_texture"] = Path(image_path).name
    save_characters(ctx, mod, data)
    return written[2]


def set_character_skin_texture(ctx: GameContext, mod: str, char_id: str, part: str,
                               image_path: str) -> str:
    part = part.strip().lower()
    if part not in ("head", "arms"):
        raise ToolkitError(f"skin texture part must be 'head' or 'arms', got {part!r}")
    data = load_characters(ctx, mod)
    entry = _find_character(data, char_id)
    if entry is None:
        raise ToolkitError(f"character '{char_id}' not found in {CHAR_MANIFEST_FILE}")
    body = entry.get("body")
    if body not in CUSTOM_BODIES:
        raise ToolkitError(f"character '{char_id}' has an invalid body model {body!r}")
    if not entry.get("prefix"):
        entry["prefix"] = _make_prefix(entry["id"], [])
    entry["skin_asset"] = _normalize_skin_asset(body, entry.get("skin_asset"))
    prefix = entry["prefix"]
    rel = f"Chars/{prefix}_Skin_01.asrBE"
    mod_file = ctx.mod_path(mod) / rel
    if mod_file.is_file():
        skin_raw = bytearray(mod_file.read_bytes())
        _rename_archive_asset(skin_raw, entry["skin_asset"], f"{prefix}_Skin_01")
    else:
        src_rel = ctx.asset_rel(f"Chars/{entry['skin_asset']}.asrBE")
        skin_raw = bytearray(ctx.read_asset_raw(src_rel))
        _rename_archive_asset(skin_raw, entry["skin_asset"], f"{prefix}_Skin_01")
    _apply_skin_texture(skin_raw, part, image_path)
    _uniquify_archive_textures(skin_raw, prefix)
    ctx.write_mod_asset(mod, rel, bytes(skin_raw))
    entry[f"skin_{part}_texture"] = Path(image_path).name
    save_characters(ctx, mod, data)
    return rel


def refresh_character_assets(ctx: GameContext, mod: str,
                             char_id: str | None = None) -> tuple[list[dict], list[str]]:
    """Rebuild a character's copied Chars archives in place (migrates older mods).

    Preserves existing shirt/skin textures while regenerating the per-character texture
    namespace, MARE texture keys and material IDs. Useful for mods created before those
    fixes: the game can then show two characters sharing a stock shirt/skin variant.
    """
    data = load_characters(ctx, mod)
    if not data["characters"]:
        raise ToolkitError(f"no new characters in mod '{mod}' ({CHAR_MANIFEST_FILE})")
    if char_id is not None:
        entry = _find_character(data, char_id)
        if entry is None:
            raise ToolkitError(f"character '{char_id}' not found in {CHAR_MANIFEST_FILE}")
        targets = [entry]
    else:
        targets = list(data["characters"])
    written: list[str] = []
    for entry in targets:
        if not entry.get("prefix"):
            raise ToolkitError(f"character '{entry.get('id')}' has no prefix")
        written += _copy_character_assets(
            ctx, mod, entry, reuse_existing_shirt=True, reuse_existing_skin=True)
    return targets, written


def set_character_walkout_song(ctx: GameContext, mod: str, char_id: str,
                               wav_path: str) -> str:
    data = load_characters(ctx, mod)
    entry = _find_character(data, char_id)
    if entry is None:
        raise ToolkitError(f"character '{char_id}' not found in {CHAR_MANIFEST_FILE}")
    rel, _ = _store_walkout_song(ctx, mod, entry, wav_path)
    entry["walkout_song"] = rel
    save_characters(ctx, mod, data)
    return rel


def _export_dds_rscf(data: bytes | bytearray, ref: asura.RscfRef, output: str,
                     opaque: bool) -> str:
    payload = bytes(data[ref.data_offset:ref.data_offset + ref.data_size])
    out = Path(output)
    out.parent.mkdir(parents=True, exist_ok=True)
    try:
        if out.suffix.lower() == ".png":
            w, h, rgba = texture.decode_dds_to_rgba(payload)
            out.write_bytes(texture.encode_png_rgba(w, h, rgba, include_alpha=not opaque))
        else:
            out.write_bytes(payload)
    except texture.TextureError as exc:
        raise ToolkitError(f"cannot export texture: {exc}") from exc
    return str(out)


def export_character_shirt(ctx: GameContext, mod: str, char_id: str, output: str,
                           opaque: bool = False) -> tuple[str, str]:
    """Export a character's current shirt diffuse texture as PNG (or raw DDS)."""
    data = load_characters(ctx, mod)
    entry = _find_character(data, char_id)
    if entry is None:
        raise ToolkitError(f"character '{char_id}' not found in {CHAR_MANIFEST_FILE}")
    prefix = entry.get("prefix") or _make_prefix(entry["id"], [])
    rel = f"Chars/{prefix}_Shirt_01.asrBE"
    mod_file = ctx.mod_path(mod) / rel
    if mod_file.is_file():
        raw = mod_file.read_bytes()
    else:
        body = entry.get("body", "Cust_Man_00")
        shirt_no = str(entry.get("shirt", "05")).zfill(2)
        shirt_name = entry.get("shirt_asset") or f"{body}_Shirt_{shirt_no}"
        raw = ctx.read_asset_raw(ctx.asset_rel(f"Chars/{shirt_name}.asrBE"))
    ref = _find_shirt_diffuse(raw)
    out = _export_dds_rscf(raw, ref, output, opaque)
    return out, ref.name


def export_character_skin(ctx: GameContext, mod: str, char_id: str, part: str,
                          output: str, opaque: bool = False) -> tuple[str, str]:
    """Export a character's current head or arms diffuse texture (PNG or raw DDS)."""
    part = part.strip().lower()
    if part not in ("head", "arms"):
        raise ToolkitError(f"skin texture part must be 'head' or 'arms', got {part!r}")
    data = load_characters(ctx, mod)
    entry = _find_character(data, char_id)
    if entry is None:
        raise ToolkitError(f"character '{char_id}' not found in {CHAR_MANIFEST_FILE}")
    prefix = entry.get("prefix") or _make_prefix(entry["id"], [])
    rel = f"Chars/{prefix}_Skin_01.asrBE"
    mod_file = ctx.mod_path(mod) / rel
    if mod_file.is_file():
        raw = mod_file.read_bytes()
    else:
        body = entry.get("body", "Cust_Man_00")
        skin_asset = _normalize_skin_asset(body, entry.get("skin_asset"))
        raw = ctx.read_asset_raw(ctx.asset_rel(f"Chars/{skin_asset}.asrBE"))
    ref = _find_skin_diffuse(raw, part)
    out = _export_dds_rscf(raw, ref, output, opaque)
    return out, ref.name

# --------------------------------------------------------------------- portraits + shirt templates

# Blank, unused 256x256 cells in the PlayerSelect portrait atlas
# (\graphics\2010_menus\player_select\player_select_texture_nextgen.tga, 2048x1024 DXT1,
# 8 columns x 4 rows). The stock 18 pro cells and the 3 custom silhouettes are left intact;
# new characters get one of these cells and the runtime redirects their portrait UVs.
PORTRAIT_CELLS = [
    (0, 0), (6, 1), (0, 2), (3, 2), (6, 2), (7, 2), (1, 3), (2, 3), (3, 3),
]
PORTRAIT_ATLAS_SUBSTR = "player_select_texture_nextgen"
PORTRAIT_GUI_ASSETS = [
    "GUIMenu/Front_End.guiBE",
    "GUIMenu/InGame.guiBE",
    "GUIMenu/loader.guiBE",
]


def _portrait_canvas(rgba: bytes | bytearray, width: int, height: int) -> bytes:
    """Center-crop/resize an image to 256x256 and composite it over the portrait background."""
    out = bytearray(256 * 256 * 4)
    for y in range(256):
        t = y / 255.0
        br = int(round(96.0 * (1.0 - t) + 58.0 * t))
        bg = int(round(100.0 * (1.0 - t) + 62.0 * t))
        bb = int(round(108.0 * (1.0 - t) + 68.0 * t))
        row = y * 256 * 4
        for x in range(256):
            o = row + x * 4
            out[o] = br
            out[o + 1] = bg
            out[o + 2] = bb
            out[o + 3] = 255
    side = min(width, height)
    sx0 = (width - side) // 2
    sy0 = (height - side) // 2
    for y in range(256):
        sy = sy0 + min(side - 1, int((y + 0.5) * side / 256.0))
        row = y * 256 * 4
        srow = sy * width * 4
        for x in range(256):
            sx = sx0 + min(side - 1, int((x + 0.5) * side / 256.0))
            so = srow + sx * 4
            a = rgba[so + 3] / 255.0
            o = row + x * 4
            if a >= 0.999:
                out[o] = rgba[so]
                out[o + 1] = rgba[so + 1]
                out[o + 2] = rgba[so + 2]
            elif a > 0.0:
                out[o] = int(round(rgba[so] * a + out[o] * (1.0 - a)))
                out[o + 1] = int(round(rgba[so + 1] * a + out[o + 1] * (1.0 - a)))
                out[o + 2] = int(round(rgba[so + 2] * a + out[o + 2] * (1.0 - a)))
    return bytes(out)


def _portrait_from_image(path: str) -> bytes:
    src = Path(path)
    if not src.is_file():
        raise ToolkitError(f"portrait image not found: {path}")
    try:
        width, height, rgba, _is_dds = texture.load_image_rgba(str(src))
    except texture.TextureError as exc:
        raise ToolkitError(f"cannot read portrait image {path}: {exc}") from exc
    return _portrait_canvas(bytes(rgba), width, height)


def _portrait_from_appearance(ctx: GameContext, mod: str, entry: dict) -> bytes:
    from . import preview
    body = entry.get("body", "Cust_Man_00")
    if body not in CUSTOM_BODIES:
        raise ToolkitError(f"character has invalid body model {body!r}")
    skin_asset = _normalize_skin_asset(body, entry.get("skin_asset"))
    hair_asset = _normalize_hair_asset(body, entry.get("hair_asset"))
    eyeball_asset = _normalize_eyeball_asset(body, entry.get("eyeball_asset"))
    shirt = str(entry.get("shirt", "05")).zfill(2)
    if shirt not in SHIRT_VARIANTS:
        raise ToolkitError(f"character has invalid shirt variant {shirt!r}")
    prefix = entry.get("prefix") or ""
    custom_skin = None
    custom_shirt = None
    if prefix:
        p = ctx.mod_path(mod) / "Chars" / f"{prefix}_Skin_01.asrBE"
        if p.is_file():
            custom_skin = str(p)
        p = ctx.mod_path(mod) / "Chars" / f"{prefix}_Shirt_01.asrBE"
        if p.is_file():
            custom_shirt = str(p)
    _w, _h, rgba = preview.render_character_image(
        ctx, body=body, skin_asset=skin_asset, hair_asset=hair_asset,
        eyeball_asset=eyeball_asset, shirt_variant=shirt,
        custom_skin_archive=custom_skin, custom_shirt_archive=custom_shirt,
        angle_deg=0.0, view="portrait", size=(256, 256), max_texture_dim=512)
    return bytes(rgba)


def _patch_portrait_atlas(ctx: GameContext, mod: str, col: int, row: int,
                          blocks: bytes) -> list[str]:
    written = []
    for rel in PORTRAIT_GUI_ASSETS:
        try:
            data = bytearray(ctx.read_mod_or_asset_raw(mod, rel))
        except ToolkitError:
            continue
        ref = None
        for r in asura.iter_rscf_resources(data):
            if r.kind == 2 and PORTRAIT_ATLAS_SUBSTR in r.name.lower():
                ref = r
                break
        if ref is None:
            raise ToolkitError(f"portrait atlas texture not found in {rel}")
        payload = bytes(data[ref.data_offset:ref.data_offset + ref.data_size])
        try:
            info = texture.parse_dds_header(payload)
        except texture.TextureError as exc:
            raise ToolkitError(f"portrait atlas in {rel}: {exc}") from exc
        if (info.width, info.height, info.fourcc) != (2048, 1024, "DXT1"):
            raise ToolkitError(
                f"unexpected portrait atlas format in {rel}: {info.width}x{info.height} {info.fourcc}")
        bx = info.width // 4
        cell_bw = 256 // 4
        if len(blocks) != cell_bw * cell_bw * 8:
            raise ToolkitError("portrait DXT1 block data has an unexpected size")
        row_bytes = cell_bw * 8
        for by in range(cell_bw):
            cell_blocks = (col * cell_bw) + (row * cell_bw + by) * bx
            off = ref.data_offset + info.header_size + cell_blocks * 8
            if off + row_bytes > ref.data_offset + ref.data_size:
                raise ToolkitError(f"portrait atlas offset out of range in {rel}")
            data[off:off + row_bytes] = blocks[by * row_bytes:(by + 1) * row_bytes]
        ctx.write_mod_asset(mod, rel, bytes(data))
        written.append(ctx.asset_rel(rel))
    if not written:
        raise ToolkitError("no GUI asset with the PlayerSelect portrait atlas was found")
    return written


def generate_character_portrait(ctx: GameContext, mod: str, char_id: str,
                                image_path: str | None = None) -> dict:
    """Set a new character's PlayerSelect portrait (auto headshot or supplied image)."""
    data = load_characters(ctx, mod)
    entry = _find_character(data, char_id)
    if entry is None:
        raise ToolkitError(f"character '{char_id}' not found in {CHAR_MANIFEST_FILE}")
    if image_path:
        rgba = _portrait_from_image(image_path)
    else:
        rgba = _portrait_from_appearance(ctx, mod, entry)
    if len(rgba) != 256 * 256 * 4:
        raise ToolkitError("portrait source must be 256x256 RGBA")
    flats = [row * 8 + col for col, row in PORTRAIT_CELLS]
    used = {int(e["portrait_cell"]) for e in data["characters"]
            if e is not entry and isinstance(e.get("portrait_cell"), int)}
    cell = entry.get("portrait_cell")
    if not isinstance(cell, int) or cell not in flats or cell in used:
        cell = next((v for v in flats if v not in used), None)
    if cell is None:
        raise ToolkitError(
            "all 9 portrait slots in the PlayerSelect atlas are already used in this mod; "
            "remove a character's portrait before adding another (characters without a "
            "portrait keep the default silhouette)")
    col, row = cell % 8, cell // 8
    blocks = texture.encode_dxt_level(bytearray(rgba), 256, 256, "DXT1")
    written = _patch_portrait_atlas(ctx, mod, col, row, blocks)
    rel = f"portraits/{char_id}.png"
    png = texture.encode_png_rgba(256, 256, rgba, include_alpha=False)
    ctx.write_mod_asset(mod, rel, png)
    entry["portrait_cell"] = cell
    entry["portrait_image"] = rel
    save_characters(ctx, mod, data)
    return {"entry": entry, "cell": cell, "col": col, "row": row,
            "portrait_image": rel, "assets": written}


def export_stock_shirt_template(ctx: GameContext, output: str, body: str = "Cust_Man_00",
                                shirt: str = "05", opaque: bool = False) -> tuple[str, str]:
    """Export a stock shirt diffuse as PNG/DDS (base template for the shirt designer)."""
    if body not in CUSTOM_BODIES:
        raise ToolkitError(f"unknown body model '{body}'")
    shirt_no = str(shirt).zfill(2)
    if shirt_no not in SHIRT_VARIANTS:
        raise ToolkitError(f"shirt variant must be 01..17, got {shirt!r}")
    raw = ctx.read_asset_raw(ctx.asset_rel(f"Chars/{body}_Shirt_{shirt_no}.asrBE"))
    ref = _find_shirt_diffuse(raw)
    out = _export_dds_rscf(raw, ref, output, opaque)
    return out, ref.name
