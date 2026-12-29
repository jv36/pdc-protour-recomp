#!/usr/bin/env python3
"""PDC Pro Tour mod toolkit CLI (see docs/MODS_TOOLKIT.md)."""

from __future__ import annotations

import argparse
import os
import sys
import zipfile
from pathlib import Path

# Allow running both as "python tools/pdcmod.py" and from an installed checkout.
sys.path.insert(0, str(Path(__file__).resolve().parent))

from pdc_toolkit import asura, project  # noqa: E402
from pdc_toolkit.project import GameContext, ToolkitError  # noqa: E402


def cmd_new(ctx: GameContext, args) -> int:
    mod_dir = ctx.ensure_mod(args.name)
    info = ctx.read_manifest(args.name)
    if args.description is not None:
        info["description"] = args.description
    if args.author is not None:
        info["author"] = args.author
    ctx.write_manifest(args.name, info)
    if args.activate:
        ctx.enable_mod(args.name)
    print(f"Created mod '{args.name}' at {mod_dir}")
    if args.activate:
        print("  enabled (highest priority)")
    return 0


def cmd_where(ctx: GameContext, args) -> int:
    print(f"game folder : {ctx.game_dir}")
    print(f"assets      : {ctx.assets_dir}")
    print(f"mods folder : {ctx.mods_dir}")
    print(f"active.txt  : {ctx.active_file()}")
    return 0


def cmd_mods(ctx: GameContext, args) -> int:
    mods = ctx.list_mods()
    active = ctx.read_active()
    if not mods:
        print(f"No mods in {ctx.mods_dir}. Create one with: pdcmod new <name>")
        return 0
    if active is None:
        print("All mod folders are active (no active.txt; alphabetical priority):")
        for m in mods:
            print(f"  * {m}")
    else:
        print(f"Active mods (first wins), from {ctx.active_file()}:")
        for i, m in enumerate(active, 1):
            print(f"  {i:2d}. {m}")
        inactive = [m for m in mods if m not in active]
        if inactive:
            print("Inactive mods:")
            for m in inactive:
                print(f"      {m}")
    return 0


def cmd_enable(ctx: GameContext, args) -> int:
    order = ctx.enable_mod(args.name)
    print("Active order:", " > ".join(order))
    return 0


def cmd_disable(ctx: GameContext, args) -> int:
    order = ctx.disable_mod(args.name)
    print("Active order:", " > ".join(order) if order else "(none)")
    return 0


def cmd_info(ctx: GameContext, args) -> int:
    mod_dir = ctx.mod_path(args.name)
    if not mod_dir.is_dir():
        raise ToolkitError(f"mod folder not found: {mod_dir}")
    info = ctx.read_manifest(args.name)
    print(f"Mod: {args.name} ({mod_dir})")
    for key, value in info.items():
        print(f"  {key}: {value}")
    files = [p for p in mod_dir.rglob("*") if p.is_file() and p.name != "mod.json"]
    total = sum(p.stat().st_size for p in files)
    print(f"  files: {len(files)} ({total / (1024 * 1024):.2f} MiB)")
    for p in files[:30]:
        print(f"    {p.relative_to(mod_dir).as_posix()}  ({p.stat().st_size} bytes)")
    if len(files) > 30:
        print(f"    ... and {len(files) - 30} more")
    return 0


def cmd_pack(ctx: GameContext, args) -> int:
    mod_dir = ctx.mod_path(args.name)
    if not mod_dir.is_dir():
        raise ToolkitError(f"mod folder not found: {mod_dir}")
    out = Path(args.output)
    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zf:
        for p in sorted(mod_dir.rglob("*")):
            if p.is_file():
                zf.write(p, p.relative_to(mod_dir).as_posix())
    print(f"Packed '{args.name}' -> {out}")
    return 0


def cmd_install(ctx: GameContext, args) -> int:
    src = Path(args.zip_path)
    if not src.is_file():
        raise ToolkitError(f"zip not found: {src}")
    name = args.name or src.stem
    ctx.ensure_mod(name)
    dest = ctx.mod_path(name)
    with zipfile.ZipFile(src) as zf:
        for member in zf.infolist():
            # Reject path traversal in shared mod archives.
            target = (dest / member.filename).resolve()
            if dest.resolve() not in target.parents and target != dest.resolve():
                raise ToolkitError(f"unsafe path in archive: {member.filename}")
        zf.extractall(dest)
    if args.activate:
        ctx.enable_mod(name)
    print(f"Installed '{name}' -> {dest}")
    return 0


def cmd_assets(ctx: GameContext, args) -> int:
    assets = ctx.list_assets(args.prefix or "")
    for rel in assets:
        path = ctx.asset_path(rel)
        size = path.stat().st_size
        is_x = rel.lower().endswith((".asrbe", ".guibe", ".xbox360"))
        print(f"{size:>10}  {'XCTD/raw' if is_x else 'file    '}  {rel}")
    print(f"{len(assets)} asset(s)")
    return 0


def cmd_unpack(ctx: GameContext, args) -> int:
    size, was_xctd = project.unpack_asset(ctx, args.asset, args.output)
    print(f"{args.asset} -> {args.output} ({size} bytes, "
          f"{'XCTD decompressed' if was_xctd else 'raw copy'})")
    return 0


def cmd_characters(ctx: GameContext, args) -> int:
    print("Playable roster slots (target name for character-swap):")
    print("  " + " ".join(project.ROSTER_SLOTS))
    names = set()
    skip = ("_shirt_", "_skin_", "glasses", "hair", "eyeball", "trophy")
    for rel in ctx.list_assets("Chars"):
        if rel.lower().endswith(".asrbe") and not rel.lower().endswith("_walkin.asrbe"):
            stem = Path(rel).stem
            if any(word in stem.lower() for word in skip):
                continue
            names.add(stem)
    extras = sorted(n for n in names if n not in project.ROSTER_SLOTS)
    print("Extra character model assets (usable as source):")
    print("  " + " ".join(extras))
    return 0


def cmd_arenas(ctx: GameContext, args) -> int:
    for env in project.ARENA_ENVS:
        try:
            rel = ctx.asset_rel(f"Envs/{env}")
            size = ctx.asset_path(rel).stat().st_size
            print(f"  {env:20s} {size:>10} bytes  -> Envs/{env}")
        except ToolkitError:
            print(f"  {env:20s} (missing)")
    return 0


def cmd_songs(ctx: GameContext, args) -> int:
    for name, size, kind in project.list_songs(ctx):
        print(f"{size:>10}  {kind:12s}  {name}")
    return 0


def cmd_text_list(ctx: GameContext, args) -> int:
    rel = ctx.asset_rel(args.file)
    htext = asura.HText.from_bytes(ctx.read_asset_raw(rel))
    filt = (args.filter or "").lower()
    shown = 0
    for (eid, text), key in zip(htext.entries, htext.keys):
        if filt and filt not in key.lower() and filt not in text.lower():
            continue
        print(f"{key}\t{text}")
        shown += 1
    print(f"{shown} text key(s) in {rel}")
    return 0


def cmd_text_get(ctx: GameContext, args) -> int:
    rel = ctx.asset_rel(args.file)
    htext = asura.HText.from_bytes(ctx.read_asset_raw(rel))
    print(htext.get_text(args.key))
    return 0


def cmd_text_set(ctx: GameContext, args) -> int:
    old = project.edit_text(ctx, args.mod, args.key, args.value, args.file)
    print(f"{args.mod}: {args.key}: {old!r} -> {args.value!r} ({args.file})")
    return 0


def cmd_character_swap(ctx: GameContext, args) -> int:
    files = project.swap_character(ctx, args.mod, args.target, args.source,
                                   walkin=not args.no_walkin)
    for f in files:
        print(f"wrote {ctx.mod_path(args.mod) / f}")
    return 0


def cmd_dartboard_swap(ctx: GameContext, args) -> int:
    files = project.swap_dartboard(ctx, args.mod, args.env, args.source)
    for f in files:
        print(f"wrote {ctx.mod_path(args.mod) / f}")
    return 0


def cmd_dartboard_model(ctx: GameContext, args) -> int:
    files = project.swap_dartboard_model(ctx, args.mod, args.env, args.source)
    for f in files:
        print(f"wrote {ctx.mod_path(args.mod) / f}")
    print("dartboard model/material/textures swapped to the trainer board asset "
          "(Board_Pro resource name preserved)")
    return 0


def cmd_textures(ctx: GameContext, args) -> int:
    rows = project.list_asset_textures(ctx, args.asset, args.filter or "")
    for name, size, info in rows:
        print(f"{size:>9}  {info:44s}  {name}")
    print(f"{len(rows)} texture(s) in {args.asset}")
    return 0


def cmd_texture_get(ctx: GameContext, args) -> int:
    path = project.export_texture(ctx, args.asset, args.name, args.output, opaque=args.opaque)
    print(f"exported {args.name} -> {path}")
    return 0


def cmd_texture_export_all(ctx: GameContext, args) -> int:
    exported, skipped, errors, out_dir = project.export_all_textures(
        ctx, args.asset, args.output_dir, args.filter or "", as_dds=args.dds,
        opaque=args.opaque)
    kind = "DDS" if args.dds else "PNG"
    print(f"exported {exported} {kind} file(s), skipped {skipped} non-DDS texture(s), "
          f"failed {len(errors)} -> {out_dir}")
    for err in errors:
        print(f"  failed: {err}")
    return 0 if not errors or exported > 0 else 2


def cmd_texture_set(ctx: GameContext, args) -> int:
    print(f"importing {args.image} -> {args.name} ...", flush=True)
    rel = project.set_texture(ctx, args.mod, args.asset, args.name, args.image,
                              keep_alpha=args.keep_alpha)
    print(f"replaced texture {args.name} in {ctx.mod_path(args.mod) / rel} from {args.image}")
    return 0


def cmd_tv_logo(ctx: GameContext, args) -> int:
    rel, full = project.set_tv_logo(ctx, args.mod, args.image)
    print(f"TV logo set in mod '{args.mod}': {rel} ({full})")
    print("The game draws it top-right during matches (mod.json 'tv_logo'; PNG/JPG/BMP).")
    return 0


def cmd_arena_swap(ctx: GameContext, args) -> int:
    files = project.swap_arena(ctx, args.mod, args.target, args.source,
                               loading_screen=args.loading_screen)
    for f in files:
        print(f"wrote {ctx.mod_path(args.mod) / f}")
    return 0


def cmd_fmv_swap(ctx: GameContext, args) -> int:
    rel = project.swap_fmv(ctx, args.mod, args.name, args.bik)
    print(f"wrote {ctx.mod_path(args.mod) / rel}")
    return 0


def cmd_song_swap(ctx: GameContext, args) -> int:
    rel = project.swap_song(ctx, args.mod, args.target, args.source)
    print(f"replaced {args.target} with {args.source} in {ctx.mod_path(args.mod) / rel}")
    return 0


def cmd_song_import(ctx: GameContext, args) -> int:
    rel = project.import_song(ctx, args.mod, args.target, args.wav)
    print(f"imported {args.wav} -> {args.target} in {ctx.mod_path(args.mod) / rel}")
    return 0


def cmd_song_setbreak(ctx: GameContext, args) -> int:
    rel, full = project.set_set_break_song(ctx, args.mod, args.wav)
    print(f"between-sets song set in mod '{args.mod}': {rel} ({full})")
    print("The title plays it during the break after each won set (mod.json 'set_break_song').")
    return 0


def cmd_character_refresh(ctx: GameContext, args) -> int:
    entries, written = project.refresh_character_assets(ctx, args.mod, args.id or None)
    for e in entries:
        print(f"refreshed character assets for '{e['id']}' ({e['prefix']})")
    for rel in written:
        print(f"  wrote {ctx.mod_path(args.mod) / rel}")
    return 0


def cmd_character_list(ctx: GameContext, args) -> int:
    entries = project.list_characters(ctx, args.mod)
    if not entries:
        print(f"No new characters in mod '{args.mod}' ({project.CHAR_MANIFEST_FILE} is empty/missing).")
        return 0
    for e in entries:
        song = e.get("walkout_song") or "(none)"
        texture = e.get("shirt_texture") or "(base)"
        head_tex = e.get("skin_head_texture") or "(base)"
        arms_tex = e.get("skin_arms_texture") or "(base)"
        face = e.get("hair_asset") or "(default)"
        eyes = e.get("eyeball_asset") or "(default)"
        print(f"  {e.get('id')}: {e.get('first')} {e.get('last')} [{e.get('nickname','')}] "
              f"body={e.get('body')} skin={e.get('skin_asset','-')} hair={face} eyes={eyes} "
              f"shirt={e.get('shirt')} shirt_tex={texture} face_tex={head_tex} "
              f"arms_tex={arms_tex} walkout={song}")
    return 0


def cmd_character_add(ctx: GameContext, args) -> int:
    data = project.load_characters(ctx, args.mod)
    existing = project._find_character(data, args.id)
    ex = existing or {}
    first = args.first if args.first is not None else ex.get("first")
    last = args.last if args.last is not None else ex.get("last")
    nickname = args.nickname if args.nickname is not None else ex.get("nickname", "")
    if not first or not last:
        raise ToolkitError("--first and --last are required for a new character")
    body = args.body or ex.get("body", "Cust_Man_00")
    shirt = args.shirt or ex.get("shirt", "05")
    same_body = bool(existing) and ex.get("body") == body
    skin_arg = args.skin_asset or args.skin
    if skin_arg is None and same_body:
        skin_arg = ex.get("skin_asset")
    hair_arg = args.hair_asset or args.hair
    if hair_arg is None and same_body:
        hair_arg = ex.get("hair_asset")
    eyeball_arg = args.eyeball_asset or args.eyeball
    if eyeball_arg is None and same_body:
        eyeball_arg = ex.get("eyeball_asset")
    glasses_arg = args.glasses_asset
    if glasses_arg is None and same_body:
        glasses_arg = ex.get("glasses_asset", "")
    encoding = []
    if args.shirt_texture:
        encoding.append("shirt")
    if args.face_texture:
        encoding.append("face")
    if args.arms_texture:
        encoding.append("arms")
    if encoding:
        print("encoding " + ", ".join(encoding) + " texture(s) ...", flush=True)
    entry, written = project.add_character(
        ctx, args.mod, args.id,
        first=first, last=last, nickname=nickname,
        body=body, shirt=shirt,
        skin_asset=skin_arg, hair_asset=hair_arg,
        eyeball_asset=eyeball_arg, glasses_asset=glasses_arg,
        shirt_texture=args.shirt_texture or None,
        skin_head_texture=args.face_texture or None,
        skin_arms_texture=args.arms_texture or None,
        walkout_song=args.walkout or None,
        rank=args.rank if args.rank is not None else ex.get("rank", 50),
        average=args.average if args.average is not None else ex.get("average", 90.0),
        weight=args.weight if args.weight is not None else ex.get("weight", 24),
        nationality=args.nationality if args.nationality is not None else ex.get("nationality", 0),
        base_pro=args.base_pro or ex.get("base_pro", "Taylor"),
    )
    print(f"character '{entry['id']}' saved in mod '{args.mod}' "
          f"(prefix {entry['prefix']}, body {entry['body']}, skin {entry.get('skin_asset')}, "
          f"hair {entry.get('hair_asset')}, eyes {entry.get('eyeball_asset')}, shirt {entry['shirt']})")
    for rel in written:
        print(f"  wrote {ctx.mod_path(args.mod) / rel}")
    if entry.get("walkout_song"):
        print(f"  walkout song: {entry['walkout_song']}")
    if args.activate:
        ctx.enable_mod(args.mod)
        print(f"  enabled mod '{args.mod}'")
    return 0


def cmd_character_shirt(ctx: GameContext, args) -> int:
    print(f"encoding shirt texture {args.image} ...", flush=True)
    rel = project.set_character_shirt_texture(ctx, args.mod, args.id, args.image)
    print(f"shirt texture for '{args.id}' in mod '{args.mod}' updated -> {rel}")
    return 0


def cmd_character_shirt_export(ctx: GameContext, args) -> int:
    out, tex_name = project.export_character_shirt(
        ctx, args.mod, args.id, args.output, opaque=args.opaque)
    print(f"exported shirt texture {tex_name} for '{args.id}' -> {out}")
    return 0


def cmd_character_skin_texture(ctx: GameContext, args) -> int:
    print(f"encoding {args.part} skin texture {args.image} ...", flush=True)
    rel = project.set_character_skin_texture(ctx, args.mod, args.id, args.part, args.image)
    print(f"{args.part} skin texture for '{args.id}' in mod '{args.mod}' updated -> {rel}")
    return 0


def cmd_character_skin_export(ctx: GameContext, args) -> int:
    out, tex_name = project.export_character_skin(
        ctx, args.mod, args.id, args.part, args.output, opaque=args.opaque)
    print(f"exported {args.part} skin texture {tex_name} for '{args.id}' -> {out}")
    return 0


def _parse_preview_size(text: str | None) -> tuple[int, int] | None:
    if not text:
        return None
    import re
    m = re.fullmatch(r"(\d+)[xX](\d+)", text.strip())
    if not m:
        raise ToolkitError("--size must be WIDTHxHEIGHT, e.g. 360x470")
    return int(m.group(1)), int(m.group(2))


def cmd_character_preview(ctx: GameContext, args) -> int:
    from pdc_toolkit import preview
    mod = (args.mod or "").strip()
    has_mod = bool(mod) and mod != "-"
    existing = None
    if has_mod and args.id:
        try:
            data = project.load_characters(ctx, mod)
            existing = project._find_character(data, args.id)
        except ToolkitError:
            existing = None
    existing = existing or {}
    ex_body = existing.get("body")
    body = args.body or ex_body or "Cust_Man_00"
    if body not in project.CUSTOM_BODIES:
        raise ToolkitError(f"unknown body model '{body}'")
    same_body = bool(existing) and ex_body == body
    if args.skin:
        skin_asset = project._normalize_skin_asset(body, args.skin)
    elif same_body:
        skin_asset = project._normalize_skin_asset(body, existing.get("skin_asset"))
    else:
        skin_asset = project._normalize_skin_asset(body, None)
    if args.hair:
        hair_asset = project._normalize_hair_asset(body, args.hair)
    elif same_body:
        hair_asset = project._normalize_hair_asset(body, existing.get("hair_asset"))
    else:
        hair_asset = project._normalize_hair_asset(body, None)
    if args.eyeball:
        eyeball_asset = project._normalize_eyeball_asset(body, args.eyeball)
    elif same_body:
        eyeball_asset = project._normalize_eyeball_asset(body, existing.get("eyeball_asset"))
    else:
        eyeball_asset = project._normalize_eyeball_asset(body, None)
    shirt = args.shirt or existing.get("shirt") or "05"
    shirt = str(shirt).zfill(2)
    if shirt not in project.SHIRT_VARIANTS:
        raise ToolkitError(f"shirt variant must be 01..17, got {shirt!r}")
    custom_skin = None
    custom_shirt = None
    if has_mod and existing and existing.get("prefix"):
        prefix = existing["prefix"]
        if same_body and project._normalize_skin_asset(
                body, existing.get("skin_asset")) == skin_asset:
            p = ctx.mod_path(mod) / "Chars" / f"{prefix}_Skin_01.asrBE"
            if p.is_file():
                custom_skin = str(p)
        ex_shirt = str(existing.get("shirt", "05")).zfill(2)
        if same_body and ex_shirt == shirt:
            p = ctx.mod_path(mod) / "Chars" / f"{prefix}_Shirt_01.asrBE"
            if p.is_file():
                custom_shirt = str(p)
    width, height, out = preview.render_character_preview(
        ctx, args.output,
        body=body, skin_asset=skin_asset, hair_asset=hair_asset,
        eyeball_asset=eyeball_asset, shirt_variant=shirt,
        face_image=args.face_texture or None,
        arms_image=args.arms_texture or None,
        shirt_image=args.shirt_texture or None,
        custom_skin_archive=custom_skin, custom_shirt_archive=custom_shirt,
        angle_deg=args.angle, view=args.view,
        size=_parse_preview_size(args.size))
    print(f"preview rendered for {body} / {skin_asset} / {hair_asset} / "
          f"{eyeball_asset} / shirt {shirt} -> {out} ({width}x{height})")
    return 0


def cmd_character_portrait(ctx: GameContext, args) -> int:
    info = project.generate_character_portrait(
        ctx, args.mod, args.id, args.image or None)
    entry = info["entry"]
    print(f"portrait updated for '{entry.get('id')}' in mod '{args.mod}' "
          f"(cell {info['col']},{info['row']} -> {info['portrait_image']}; "
          f"patched {len(info['assets'])} GUI asset(s))")
    return 0


def cmd_character_shirt_template(ctx: GameContext, args) -> int:
    out, tex_name = project.export_stock_shirt_template(
        ctx, args.output, body=args.body, shirt=args.shirt, opaque=args.opaque)
    print(f"exported shirt template {tex_name} ({args.body} shirt {args.shirt}) -> {out}")
    return 0


def cmd_character_song(ctx: GameContext, args) -> int:
    rel = project.set_character_walkout_song(ctx, args.mod, args.id, args.wav)
    print(f"walkout song for '{args.id}' in mod '{args.mod}' set -> {rel}")
    return 0


def _ask(prompt: str, default: str = "") -> str:
    suffix = f" [{default}]" if default else ""
    try:
        value = input(f"{prompt}{suffix}: ").strip()
    except EOFError:
        return default
    return value or default


def cmd_wizard(ctx: GameContext, args) -> int:
    print("PDC Pro Tour mod creator wizard (Ctrl+C to stop)")
    name = _ask("Mod folder name", args.name or "my-mod")
    ctx.ensure_mod(name)
    info = ctx.read_manifest(name)
    info["description"] = _ask("Description", info.get("description", "")) or info.get("description", "")
    info["author"] = _ask("Author", info.get("author", "")) or info.get("author", "")
    ctx.write_manifest(name, info)
    ctx.enable_mod(name)
    print(f"Mod '{name}' ready in {ctx.mod_path(name)}\n")
    while True:
        print("What do you want to add?")
        print("  1) Change a menu / text string")
        print("  2) Swap a character model")
        print("  3) Swap an arena dartboard texture")
        print("  4) Replace an arena level")
        print("  5) Replace an FMV video")
        print("  6) Replace a walkout/streaming song with another existing XMA2 stream")
        print("  7) Set a custom between-sets song (PCM WAV)")
        print("  8) Add / edit a new playable character (shirt texture + walkout song)")
        print("  0) Finish")
        choice = _ask("Choice", "0")
        if choice == "0":
            break
        if choice == "1":
            file_rel = _ask("Text file", "Text/Menu/Menu_En.asrBE")
            key = _ask("Text key (e.g. S_EXHIBITION)")
            if not key:
                continue
            default = ""
            try:
                ht = asura.HText.from_bytes(ctx.read_asset_raw(file_rel))
                default = ht.get_text(key)
            except Exception:
                pass
            value = _ask(f"New value for {key} (current: {default!r})")
            if value:
                project.edit_text(ctx, name, key, value, file_rel)
                print("  saved")
        elif choice == "2":
            print("  roster:", " ".join(project.ROSTER_SLOTS))
            target = _ask("Playable slot to replace (e.g. Taylor)")
            source = _ask("Source model asset (e.g. A_Jenkins, C_LLoyd)")
            if target and source:
                for f in project.swap_character(ctx, name, target, source):
                    print("  wrote", f)
        elif choice == "3":
            env = _ask("Arena env (1-8 or env_03)", "env_03")
            source = _ask("Board source (trainer or env_01..env_08)", "trainer")
            for f in project.swap_dartboard(ctx, name, env, source):
                print("  wrote", f)
        elif choice == "4":
            target = _ask("Arena slot to replace (1-8 or env_03)", "env_03")
            source = _ask("Source arena env (1-8 or env_01)", "env_01")
            ls = _ask("Also copy loading screen? (y/n)", "y").lower().startswith("y")
            for f in project.swap_arena(ctx, name, target, source, loading_screen=ls):
                print("  wrote", f)
        elif choice == "5":
            fmv = _ask("FMV name (e.g. OG_logo, PDC_logo, Redoubt)", "OG_logo")
            path = _ask("Path to .bik file")
            if path and fmv:
                rel = project.swap_fmv(ctx, name, fmv, path)
                print("  wrote", rel)
        elif choice == "6":
            target = _ask("Target stream (e.g. Walkin_Custom01_140bpm.wav)")
            source = _ask("Source existing stream (e.g. Walkin_PhilTaylor_100bpm.wav)")
            if target and source:
                rel = project.swap_song(ctx, name, target, source)
                print("  wrote", rel)
        elif choice == "7":
            path = _ask("Path to PCM WAV file")
            if path:
                rel, _ = project.set_set_break_song(ctx, name, path)
                print("  saved", rel)
        elif choice == "8":
            cid = _ask("Character id (letters/digits, e.g. liter)")
            if not cid:
                continue
            first = _ask("First name")
            last = _ask("Last name")
            nick = _ask("Nickname", "")
            print("  body:", " ".join(project.CUSTOM_BODIES))
            body = _ask("Body model", "Cust_Man_00")
            default_skin = "01"
            default_hair = "01" if body.startswith("Cust_Fem_") else "00"
            skin = _ask("Skin tone 01..03", default_skin)
            hair = _ask("Hair style (00=none/bald, 01..16)", default_hair)
            eyeball = _ask("Eyeballs 01..04", "01")
            shirt = _ask("Shirt variant 01..17", "05")
            image = _ask("Custom shirt texture PNG/DDS (optional)")
            face_tex = _ask("Custom face/head texture PNG/DDS (optional)")
            arms_tex = _ask("Custom arms texture PNG/DDS (optional)")
            wav = _ask("Walkout song PCM WAV (optional)")
            try:
                if image or face_tex or arms_tex:
                    print("  encoding textures ...")
                entry, written = project.add_character(
                    ctx, name, cid, first=first, last=last, nickname=nick,
                    body=body, shirt=shirt,
                    skin_asset=skin, hair_asset=hair, eyeball_asset=eyeball,
                    shirt_texture=image or None,
                    skin_head_texture=face_tex or None,
                    skin_arms_texture=arms_tex or None,
                    walkout_song=wav or None)
                print(f"  saved character '{entry['id']}' ({entry['prefix']})")
                for f in written:
                    print("   wrote", f)
            except ToolkitError as exc:
                print("  error:", exc)
        else:
            print("  unknown choice")
    print(f"Done. Mod '{name}' is active; launch the game to test it.")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="pdcmod",
        description="PDC Pro Tour mod creator toolkit (works directly on a game folder's mods/ tree).")
    parser.add_argument("--game", metavar="DIR",
                        help="game folder containing assets/ (default: auto-detect from cwd or PDC_GAME_DIR)")
    parser.add_argument("--mods-dir", metavar="DIR",
                        help="mods folder (default: <game>/mods or PDC_MODS_DIR)")
    parser.add_argument("--no-cache", action="store_true",
                        help="do not cache decompressed assets in mods/.cache")
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("new", help="create a new mod folder")
    p.add_argument("name")
    p.add_argument("--description")
    p.add_argument("--author")
    p.add_argument("--no-activate", dest="activate", action="store_false", default=True)
    p.set_defaults(func=cmd_new)

    p = sub.add_parser("wizard", help="interactive mod creator wizard")
    p.add_argument("--name", default="my-mod")
    p.set_defaults(func=cmd_wizard)

    p = sub.add_parser("where", help="show the game/assets/mods folders this toolkit uses")
    p.set_defaults(func=cmd_where)
    p = sub.add_parser("mods", help="list mods and load order")
    p.set_defaults(func=cmd_mods)
    p = sub.add_parser("enable", help="make a mod active (highest priority)")
    p.add_argument("name")
    p.set_defaults(func=cmd_enable)
    p = sub.add_parser("disable", help="disable a mod")
    p.add_argument("name")
    p.set_defaults(func=cmd_disable)
    p = sub.add_parser("info", help="show a mod's manifest and files")
    p.add_argument("name")
    p.set_defaults(func=cmd_info)
    p = sub.add_parser("pack", help="zip a mod folder for sharing")
    p.add_argument("name")
    p.add_argument("output")
    p.set_defaults(func=cmd_pack)
    p = sub.add_parser("install", help="install a .zip mod into the mods folder")
    p.add_argument("zip_path")
    p.add_argument("--name", help="override mod folder name (default: zip filename)")
    p.add_argument("--no-activate", dest="activate", action="store_false", default=True)
    p.set_defaults(func=cmd_install)

    p = sub.add_parser("assets", help="list game assets")
    p.add_argument("prefix", nargs="?", default="")
    p.set_defaults(func=cmd_assets)
    p = sub.add_parser("unpack", help="decompress an XCTD asset (or copy a raw asset) to a file")
    p.add_argument("asset")
    p.add_argument("output")
    p.set_defaults(func=cmd_unpack)
    p = sub.add_parser("characters", help="list roster slots and available model assets")
    p.set_defaults(func=cmd_characters)
    p = sub.add_parser("arenas", help="list env arenas")
    p.set_defaults(func=cmd_arenas)
    p = sub.add_parser("songs", help="list StreamingSounds.asrBE streams")
    p.set_defaults(func=cmd_songs)

    p = sub.add_parser("text-list", help="list localized text keys/values")
    p.add_argument("file", nargs="?", default="Text/Menu/Menu_En.asrBE")
    p.add_argument("--filter", "-f", help="substring filter on key or value")
    p.set_defaults(func=cmd_text_list)
    p = sub.add_parser("text-get", help="print one localized text value")
    p.add_argument("key")
    p.add_argument("--file", default="Text/Menu/Menu_En.asrBE")
    p.set_defaults(func=cmd_text_get)
    p = sub.add_parser("text-set", help="set one localized text value in a mod")
    p.add_argument("mod")
    p.add_argument("key")
    p.add_argument("value")
    p.add_argument("--file", default="Text/Menu/Menu_En.asrBE")
    p.set_defaults(func=cmd_text_set)

    p = sub.add_parser("character-swap", help="make a character slot use another character's model")
    p.add_argument("mod")
    p.add_argument("target", help="roster slot to replace (e.g. Taylor)")
    p.add_argument("source", help="character asset to borrow (e.g. C_LLoyd, A_Jenkins)")
    p.add_argument("--no-walkin", action="store_true")
    p.set_defaults(func=cmd_character_swap)

    p = sub.add_parser("dartboard-swap", help="replace an arena's dartboard textures")
    p.add_argument("mod")
    p.add_argument("env", help="arena env (env_03, 3, Envs/env_03.xbox360)")
    p.add_argument("--source", default="trainer", help="'trainer' or another env (e.g. env_01)")
    p.set_defaults(func=cmd_dartboard_swap)

    p = sub.add_parser("dartboard-model",
                       help="swap an arena dartboard's model + material + textures to the trainer board")
    p.add_argument("mod")
    p.add_argument("env", help="arena env (env_03, 3, Envs/env_03.xbox360)")
    p.add_argument("--source", default="trainer", help="model source (currently only 'trainer')")
    p.set_defaults(func=cmd_dartboard_model)

    p = sub.add_parser("textures", help="list texture resources inside an asset")
    p.add_argument("asset", help="asset path (e.g. Envs/env_03.xbox360, GUIMenu/Hud.guiBE)")
    p.add_argument("filter", nargs="?", default="", help="substring filter on texture name")
    p.set_defaults(func=cmd_textures)

    p = sub.add_parser("texture-get", help="export a texture resource as DDS or PNG")
    p.add_argument("asset")
    p.add_argument("name", help="RSCF texture name (e.g. \\\\graphics\\\\board\\\\board_eclipse_prolg.tga)")
    p.add_argument("output", help="output .dds or .png file")
    p.add_argument("--opaque", action="store_true",
                   help="PNG output: write visible RGB only (ignore alpha mask; good for editing guides)")
    p.set_defaults(func=cmd_texture_get)

    p = sub.add_parser("texture-export-all",
                       help="bulk-export every DDS texture in an asset as PNG files (or raw DDS)")
    p.add_argument("asset")
    p.add_argument("output_dir")
    p.add_argument("filter", nargs="?", default="", help="optional substring filter on texture name")
    p.add_argument("--dds", action="store_true", help="export raw DDS payloads instead of PNG")
    p.add_argument("--opaque", action="store_true",
                   help="PNG output: write visible RGB only (ignore alpha masks; good for editing guides)")
    p.set_defaults(func=cmd_texture_export_all)

    p = sub.add_parser("texture-set", help="replace a texture resource in a mod from PNG or DDS")
    p.add_argument("mod")
    p.add_argument("asset")
    p.add_argument("name", help="RSCF texture name")
    p.add_argument("image", help="PNG or DDS (DXT1/DXT5) file matching the target size/format")
    p.add_argument("--keep-alpha", action="store_true",
                   help="PNG input on DXT5 target: keep the target's original alpha mask "
                        "(for opaque RGB editing guides)")
    p.set_defaults(func=cmd_texture_set)

    p = sub.add_parser("tv-logo", help="set a top-right TV-channel watermark image for matches")
    p.add_argument("mod")
    p.add_argument("image", help="PNG (with alpha recommended), JPG or BMP image")
    p.set_defaults(func=cmd_tv_logo)

    p = sub.add_parser("arena-swap", help="replace an arena env with another env's level")
    p.add_argument("mod")
    p.add_argument("target", help="env slot to replace (env_03)")
    p.add_argument("source", help="source env (env_01)")
    p.add_argument("--loading-screen", action="store_true", help="copy matching loadenvN.guiBE too")
    p.set_defaults(func=cmd_arena_swap)

    p = sub.add_parser("fmv-swap", help="replace a Bink FMV")
    p.add_argument("mod")
    p.add_argument("name", help="FMV name without .bik (e.g. OG_logo, PDC_logo, Redoubt)")
    p.add_argument("bik")
    p.set_defaults(func=cmd_fmv_swap)

    p = sub.add_parser("song-swap", help="copy payload of an existing stream into another stream")
    p.add_argument("mod")
    p.add_argument("target", help="stream to replace (name or .wav filename)")
    p.add_argument("source", help="existing stream to copy audio from")
    p.set_defaults(func=cmd_song_swap)
    p = sub.add_parser("song-import", help="replace a stream with an external XMA2 WAV")
    p.add_argument("mod")
    p.add_argument("target")
    p.add_argument("wav")
    p.set_defaults(func=cmd_song_import)
    p = sub.add_parser("song-setbreak", aliases=["song-180"],
                       help="set a custom PCM WAV to play between sets")
    p.add_argument("mod")
    p.add_argument("wav")
    p.set_defaults(func=cmd_song_setbreak)

    p = sub.add_parser("character-list", help="list new roster characters defined in a mod")
    p.add_argument("mod")
    p.set_defaults(func=cmd_character_list)

    p = sub.add_parser("character-refresh",
                       help="rebuild a character's Chars archives in place (migrates older mods)")
    p.add_argument("mod")
    p.add_argument("id", nargs="?", help="optional character id (default: all characters)")
    p.set_defaults(func=cmd_character_refresh)

    p = sub.add_parser("character-add", aliases=["new-character"],
                       help="add or update a genuinely new playable roster character in a mod")
    p.add_argument("mod")
    p.add_argument("id", help="short character id (letters/digits/_-)")
    p.add_argument("--first", help="first name (max 15 chars)")
    p.add_argument("--last", help="last name (max 15 chars)")
    p.add_argument("--nickname", default=None, help="nickname (max 23 chars)")
    p.add_argument("--body", choices=project.CUSTOM_BODIES,
                   help="base custom body model (default: Cust_Man_00)")
    p.add_argument("--shirt", choices=project.SHIRT_VARIANTS,
                   help="built-in custom shirt variant 01..17 (default: 05)")
    p.add_argument("--skin", help="skin tone 01..03 (default: 01)")
    p.add_argument("--hair", help="hair style: 00=none/bald, 01..16 male; 01..15 female (or Fem_Hair_XX)")
    p.add_argument("--eyeball", help="eyeball 01..04 (default: 01)")
    p.add_argument("--skin-asset", help="skin archive name (e.g. Cust_Man_00_Skin_02)")
    p.add_argument("--hair-asset", help="hair asset name (e.g. Hair_Male_11, Fem_Hair_03)")
    p.add_argument("--eyeball-asset", help="eyeball asset name (e.g. Cust_Man_eyeball_01)")
    p.add_argument("--glasses-asset", default=None, help="glasses asset name (empty = none)")
    p.add_argument("--shirt-texture", metavar="IMAGE",
                   help="PNG or matching DDS to replace the shirt diffuse texture")
    p.add_argument("--face-texture", metavar="IMAGE",
                   help="PNG or matching DDS to replace the head/face diffuse texture")
    p.add_argument("--arms-texture", metavar="IMAGE",
                   help="PNG or matching DDS to replace the arms diffuse texture")
    p.add_argument("--walkout", metavar="WAV", help="walkout song PCM/float WAV")
    p.add_argument("--rank", type=int, help="displayed rank (default 50)")
    p.add_argument("--average", type=float, help="displayed 3-dart average (default 90.0)")
    p.add_argument("--weight", type=int, help="displayed dart weight in grams (14..29, default 24)")
    p.add_argument("--nationality", type=int, default=None,
                   help="nationality index (0=England, 1=Holland...)")
    p.add_argument("--base-pro", default=None, help="base pro stats template (default Taylor)")
    p.add_argument("--no-activate", dest="activate", action="store_false", default=True)
    p.set_defaults(func=cmd_character_add)

    p = sub.add_parser("character-shirt", help="replace a new character's shirt texture")
    p.add_argument("mod")
    p.add_argument("id")
    p.add_argument("image", help="PNG or matching DXT1/DXT5 DDS image")
    p.set_defaults(func=cmd_character_shirt)

    p = sub.add_parser("character-shirt-export",
                       help="export a new character's shirt diffuse texture as PNG/DDS")
    p.add_argument("mod")
    p.add_argument("id")
    p.add_argument("output", help="output .png (or .dds for the raw payload)")
    p.add_argument("--opaque", action="store_true", help="drop alpha when exporting PNG")
    p.set_defaults(func=cmd_character_shirt_export)

    p = sub.add_parser("character-skin-texture",
                       help="replace a new character's head/face or arms diffuse texture")
    p.add_argument("mod")
    p.add_argument("id")
    p.add_argument("part", choices=["head", "arms"], help="head (face texture) or arms")
    p.add_argument("image", help="PNG or matching DXT1/DXT5 DDS image")
    p.set_defaults(func=cmd_character_skin_texture)

    p = sub.add_parser("character-skin-export",
                       help="export a new character's head/face or arms diffuse texture as PNG/DDS")
    p.add_argument("mod")
    p.add_argument("id")
    p.add_argument("part", choices=["head", "arms"], help="head (face texture) or arms")
    p.add_argument("output", help="output .png (or .dds for the raw payload)")
    p.add_argument("--opaque", action="store_true", help="drop alpha when exporting PNG")
    p.set_defaults(func=cmd_character_skin_export)

    p = sub.add_parser("character-preview",
                       help="render a PNG preview of a character appearance (3D software preview)")
    p.add_argument("mod", help="mod name, or '-' to use stock assets only")
    p.add_argument("output", help="output PNG path")
    p.add_argument("--id", help="existing character id in MOD (defaults + custom archives)")
    p.add_argument("--body", choices=project.CUSTOM_BODIES)
    p.add_argument("--skin", help="skin tone 01..03 (or skin asset name)")
    p.add_argument("--hair", help="hair style 00..16 male / 01..15 female (or hair asset name)")
    p.add_argument("--eyeball", help="eyeball 01..04 (or eyeball asset name)")
    p.add_argument("--shirt", choices=project.SHIRT_VARIANTS)
    p.add_argument("--face-texture", metavar="IMAGE",
                   help="pending PNG/DDS head/face texture to preview")
    p.add_argument("--arms-texture", metavar="IMAGE",
                   help="pending PNG/DDS arms texture to preview")
    p.add_argument("--shirt-texture", metavar="IMAGE",
                   help="pending PNG/DDS shirt texture to preview")
    p.add_argument("--angle", type=float, default=-22.0,
                   help="horizontal view angle in degrees (default -22)")
    p.add_argument("--view", choices=["full", "head", "portrait"], default="full",
                   help="full-body, head close-up or 256x256 PlayerSelect portrait framing")
    p.add_argument("--size", help="output size WIDTHxHEIGHT (default full 360x470, head 320x320, portrait 256x256)")
    p.set_defaults(func=cmd_character_preview)

    p = sub.add_parser("character-portrait",
                       help="set a new character's PlayerSelect portrait (auto headshot or PNG/DDS)")
    p.add_argument("mod")
    p.add_argument("id")
    p.add_argument("image", nargs="?",
                   help="optional 256x256-ish PNG/DDS portrait; omit to render from appearance")
    p.set_defaults(func=cmd_character_portrait)

    p = sub.add_parser("character-shirt-template",
                       help="export a stock shirt diffuse texture as a PNG/DDS shirt-designer base")
    p.add_argument("output", help="output .png (or .dds for the raw payload)")
    p.add_argument("--body", choices=project.CUSTOM_BODIES, default="Cust_Man_00")
    p.add_argument("--shirt", choices=project.SHIRT_VARIANTS, default="05")
    p.add_argument("--opaque", action="store_true", help="drop alpha when exporting PNG")
    p.set_defaults(func=cmd_character_shirt_template)

    p = sub.add_parser("character-song", help="set a new character's walkout song (PCM/float WAV)")
    p.add_argument("mod")
    p.add_argument("id")
    p.add_argument("wav")
    p.set_defaults(func=cmd_character_song)
    return parser


def main(argv=None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        ctx = GameContext(args.game, args.mods_dir, cache=not args.no_cache)
        return args.func(ctx, args)
    except (ToolkitError, asura.AsuraError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    except BrokenPipeError:
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
