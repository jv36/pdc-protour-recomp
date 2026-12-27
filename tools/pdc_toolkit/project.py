"""High-level project/mod operations for the PDC Pro Tour mod toolkit."""

from __future__ import annotations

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
