# PDC Pro Tour mod toolkit (`tools/pdcmod.py`)

A dependency-free Python 3.10+ CLI (and interactive wizard) for creating the mods that
`main.cpp`'s mod loader serves. It works directly on a game folder's `mods/` tree, so
anything you create is immediately testable by launching the game.

- Entry point: `tools/pdcmod.py`
- Library: `tools/pdc_toolkit/` (`lzx.py`, `xctd.py`, `asura.py`, `texture.py`, `project.py`)
- No third-party packages. XCTD decompression is a pure-Python LZX decoder (verified
  byte-identical on the unpacked reference files; expect ~10-20 s for a 20 MB env asset
  the first time, then cached). DDS DXT1/DXT5 decode/encode and PNG read/write are also
  pure Python (`texture.py`).

## Quick start

With the launcher installed (`InstallDir` in `%APPDATA%\PDCProTour\launcher.json`, e.g.
`C:\PDC TEST`), the toolkit defaults to that game and its `mods/` folder - the same folder
the launcher's Mods tab manages:

```powershell
python tools\pdcmod.py new my-mod --description "My first mod"
python tools\pdcmod.py text-set my-mod S_EXHIBITION "Tournament Mode"
python tools\pdcmod.py character-swap my-mod Taylor A_Jenkins
python tools\pdcmod.py dartboard-swap my-mod 3 --source trainer
python tools\pdcmod.py song-setbreak my-mod C:\path\to\setbreak.wav
python tools\pdcmod.py mods
```

Textures, dartboard model, scoreboard and TV logo:

```powershell
# list / export / import textures (DDS DXT1/DXT5 or PNG)
python tools\pdcmod.py textures Envs/Env_03.xbox360 gr_env_03_stage
python tools\pdcmod.py texture-get Envs/Env_03.xbox360 \graphics\board\board_eclipse_prolg.tga board.png
python tools\pdcmod.py texture-set my-mod Envs/Env_03.xbox360 \graphics\board\board_eclipse_prolg.tga board.png
python tools\pdcmod.py texture-set my-mod Envs/Env_03.xbox360 \graphics\environments\env_02\gr_env_02_dartsurround_01.tga surround.png
python tools\pdcmod.py texture-set my-mod GUIMenu/Hud.guiBE \graphics\menus\hud\scorebar_texture.tga scorebar.png
# swap the board model/material/textures to the trainer board
python tools\pdcmod.py dartboard-model my-mod 3 --source trainer
# top-right TV-channel watermark during matches
python tools\pdcmod.py tv-logo my-mod logo.png
```

New playable roster characters (real roster entries, not save-file custom slots):

```powershell
# add a character using one of the 8 in-game custom body models and stock appearance options
python tools\pdcmod.py character-add my-mod littler --first Luke --last Littler --nickname "The Nuke" `
  --body Cust_Man_02 --skin 02 --hair 11 --eyeball 02 `
  --face-texture face_guide.png --arms-texture arms_guide.png `
  --shirt 05 --shirt-texture shirt.png --walkout walkout.wav --rank 7
python tools\pdcmod.py character-list my-mod
# edit appearance textures later (head/face and arms are separate diffuse maps)
python tools\pdcmod.py character-skin-export my-mod littler head littler_face_guide.png --opaque
python tools\pdcmod.py character-skin-texture my-mod littler head littler_face.png
python tools\pdcmod.py character-skin-texture my-mod littler arms littler_arms.png
python tools\pdcmod.py character-shirt my-mod littler new_shirt.png
python tools\pdcmod.py character-shirt-export my-mod littler shirt_guide.png --opaque
python tools\pdcmod.py character-shirt-template shirt_base.png --body Cust_Man_02 --shirt 05
python tools\pdcmod.py character-portrait my-mod littler
python tools\pdcmod.py character-song my-mod littler new_walkout.wav
# migrate an older mod after updates (rebuilds Chars archives, keeps custom textures)
python tools\pdcmod.py character-refresh my-mod
python tools\pdcmod.py character-refresh my-mod littler
```

Appearance options and limits:

- **Body**: `--body Cust_Man_00..05` or `Cust_Fem_00..01` picks one of the game's stock
  custom body meshes (six male and two female body shapes). The toolkit copies the chosen
  body's animation/walk-in and shirt archives (plus the skin archive when custom face/arms
  textures are used); it does not sculpt or import new vertex geometry (see limits below).
- **Skin tone**: `--skin 01..03` selects the stock skin diffuse (default `01`).
- **Hair**: `--hair 00..16` for male bodies (`00` = bald, default) or `01..15` for female
  bodies (default `Fem_Hair_01`); full asset names (`Hair_Male_11`, `Fem_Hair_03`) are also
  accepted. Hair uses the stock hair meshes/textures.
- **Eyeballs**: `--eyeball 01..04` selects one of the stock eyeball assets (default `01`).
- **Face/head and arms textures**: `--face-texture IMAGE` and `--arms-texture IMAGE`
  replace the head/face diffuse and arms diffuse inside `<prefix>_Skin_01.asrBE`. PNGs must
  match the base diffuse dimensions (1024x1024 on stock bodies); matching DXT1/DXT5 DDS is
  also accepted. Export the current diffuse as an editing-guide PNG with
  `character-skin-export` (or raw `.dds`), paint it, then import with
  `character-skin-texture` (one part at a time; the other part is preserved).
- **Shirt**: `--shirt 01..17` picks the stock shirt/outfit variant; `--shirt-texture`
  accepts a PNG or matching DXT1/DXT5 DDS for its diffuse.
- **Walkout song**: `--walkout` accepts any PCM (8/16-bit) or 32-bit float WAV (resampled
  to 48 kHz stereo at runtime).
- **Glasses**: not supported for new characters (the in-game custom appearance table has no
  glasses entries); `--glasses-asset` must be left empty.
- **Player-select portrait**: `character-portrait MOD ID [IMAGE]` puts a 256x256 head-and-
  shoulders face on the PlayerSelect big card, the character selection squares and other
  portrait spots (Results/InGame widgets use the same lookup). Without `IMAGE` it renders a
  front-facing headshot from the character's current appearance via the software preview
  (needs `numpy`); with `IMAGE` any PNG/JPG/DDS is center-cropped to 256x256. The toolkit
  uses one of the 9 blank, unused cells in the stock `player_select_texture_nextgen.tga`
  atlas (2048x1024, 8x4 256px cells), stores `portraits/<id>.png` + `portrait_cell` in
  `characters.json`, and writes patched `GUIMenu/Front_End.guiBE`, `GUIMenu/InGame.guiBE`
  and `GUIMenu/loader.guiBE` overlays (raw Asura copies, ~29 MB per mod, reused/updated for
  more characters in the same mod). The runtime portrait hook (`sub_8232E6C0`) returns the
  character's cell UVs for its `dplr` record. Limit: 9 portrait characters per mod (further
  ones would need another cell), and if two different mods both patch the portrait atlas
  only the higher-priority mod's atlas file is seen (characters from the lower mod can get
  the wrong face cell), so keep multiple portrait characters in one mod.

The toolkit copies the base body, walk-in, shirt and (when custom face/arms textures are
used) skin archives from your own game files into `mods/<mod>/Chars/<prefix>*.asrBE` and
stores `characters.json` in the mod folder. The embedded model names inside the copied
shirt/skin archives are rewritten to `<prefix>_Shirt_01` / `<prefix>_Skin_01`, and each
archive gets a unique same-length texture directory token under
`\characters\<token>\...` with matching RSCF texture paths, `MARE` texture lookup keys and
per-character material IDs. This lets several new characters safely share the same body
and shirt/skin variants while each renders its own shirt/skin texture (including custom
textures on characters using the same stock variant). Mods created before this fix can be
rebuilt in place with `character-refresh MOD [ID]`, which regenerates the archives while
preserving existing custom shirt/head/arms textures (re-saving the character in Mod
Creator / running `character-add` also refreshes them). Updating unrelated fields preserves
existing custom shirt/face/arms textures; changing the body model or skin tone clears the
custom face/arms textures (the `_Skin_01` archive is removed so the new stock tone is used).
Characters without custom face/arms textures do not need a skin archive and directly use
their stock skin tone.

**Walkout length:** no per-mod setting is required. The runtime extends the arena's
`Walkon_1` walk-in cutscene by +12 seconds per player with 6 extra camera cuts by default
for every match (stock pros and custom characters, custom WAVs keep playing until the
extended walk-in ends). Set the `PDC_WALKOUT_EXTEND` environment variable to a number of
seconds (`0` disables; clamped to `0..30`) to change it. A mod that ships its own
`Envs/env_XX.xbox360` still overrides the runtime-patched environment for that arena.

To target the repository's own extracted assets (`C:\pdc-protour\assets` + `mods/`) for
dev runs (`run.cmd`), pass `--game .` (or set `PDC_GAME_DIR`):

```powershell
python tools\pdcmod.py --game . new my-mod
python tools\pdcmod.py --game . text-set my-mod S_EXHIBITION "Tournament Mode"
```

From an explicit game folder:

```powershell
python tools\pdcmod.py --game "C:\PDC TEST" new my-mod
python tools\pdcmod.py --game "C:\PDC TEST" character-swap my-mod Taylor C_LLoyd
```

Game detection order: `--game DIR` (folder containing `assets/default.xex`, or the assets
folder itself), `PDC_GAME_DIR`, the launcher's configured `InstallDir`
(`%APPDATA%\PDCProTour\launcher.json`, e.g. `C:\PDC TEST`), current directory, repository
root. This means with an installed launcher setup the toolkit and the launcher's Mods tab
both default to the same `<install>\mods` folder; pass `--game C:\pdc-protour` to target the
repo's `assets/` and `mods/` instead. The default mods root is `<game folder>/mods`;
override with `--mods-dir DIR` or `PDC_MODS_DIR`. A new/installed mod is activated at the
top of `mods/active.txt`. Run `python tools\pdcmod.py where` to see the resolved paths.

Prefer a guided session? Run:

```powershell
python tools\pdcmod.py wizard
```

## Commands

| Command | What it does |
|---|---|
| `wizard [--name NAME]` | Interactive mod creator menu (text, character swap, dartboard, arena, FMV, song, between-sets song, new playable character with body/skin/hair/eyeballs/shirt/face/arms textures). |
| `new NAME [--description ...] [--author ...] [--no-activate]` | Create `mods/NAME/mod.json`, enable at highest priority. |
| `where` | Print the resolved game folder, assets folder, mods folder and `active.txt`. |
| `mods` | Show active order (`active.txt`) and inactive mods. |
| `enable NAME` / `disable NAME` | Change `active.txt` (first line wins in-game). |
| `info NAME` | Show manifest and files of a mod. |
| `pack NAME OUT.zip` | Zip a mod folder for sharing. |
| `install IN.zip [--name NAME] [--no-activate]` | Install a shared mod zip into `mods/`. |
| `assets [PREFIX]` | List game assets with sizes (index under `assets/`). |
| `unpack ASSET OUT` | Decompress an XCTD asset (or copy a raw one) to a file, e.g. `unpack Envs/env_01.xbox360 env01.raw`. |
| `characters` | List the 26 roster slots and extra character model assets usable as a source. |
| `arenas` | List `Envs/env_01..08.xbox360` and `Frontend.xbox360`. |
| `songs` | List the 38 streams in `Sounds/StreamingSounds.asrBE` with sizes and codec tags. |
| `text-list [FILE] [--filter TEXT]` | List localized text keys/values (default `Text/Menu/Menu_En.asrBE`; also `Menu_Fr/Ge/It/Sp/Du`, `Text/Network/Network_*.asrBE`). |
| `text-get KEY [--file FILE]` | Print one text value from the original game. |
| `text-set MOD KEY VALUE [--file FILE]` | Put an edited raw HTXT file into the mod. Arbitrary new lengths are supported. |
| `character-swap MOD TARGET SOURCE [--no-walkin]` | Make roster slot `TARGET` use `SOURCE`'s model and walk-in animation files. |
| `dartboard-swap MOD ENV [--source trainer\|ENV]` | Patch the three board textures inside `Envs/env_XX.xbox360` (raw env saved in the mod). `ENV` accepts `env_03`, `3`, `03`. `--source trainer` uses `Darts/Board_Trainer.asrBE`; another env copies its board textures. |
| `dartboard-model MOD ENV [--source trainer]` | Swap the arena dartboard model/material/textures to the trainer board bundle, keeping the arena resource name `Board_Pro` (RSCF payload + `MARE` material entry + trainer texture resources). Currently supports `trainer` only; custom mesh import needs an Asura model converter. |
| `textures ASSET [FILTER]` | List RSCF kind-2 texture resources inside a game asset (env, GUI, character) with DDS size/format/mips or `XPR2` marker. |
| `texture-get ASSET NAME OUT [--opaque]` | Export a texture resource. `OUT.dds` writes the raw payload (any format); `OUT.png` decodes DDS DXT1/DXT5 to a PNG (RGBA by default; `--opaque` writes visible RGB only, ignoring the alpha mask — best for editing guides). |
| `texture-export-all ASSET OUT_DIR [FILTER] [--dds] [--opaque]` | Bulk-export every DDS DXT1/DXT5 texture in an asset as PNG files (mirroring the texture folder layout; `--dds` writes raw DDS). `--opaque` writes visible RGB guides; `FILTER` limits by name substring; XPR2/unsupported textures are skipped/reported. |
| `texture-set MOD ASSET NAME IMAGE [--keep-alpha]` | Replace a texture resource in a mod from a PNG (8-bit non-interlaced RGB/RGBA) or DDS (DXT1/DXT5). The target must be a DDS texture with the same dimensions/format/mip count; `XPR2` maps are read-only. `--keep-alpha` copies the target's original DXT5 alpha blocks into the new texture (so opaque RGB guide PNGs keep wire/rim/gloss masks intact). Works on env files and `GUIMenu/Hud.guiBE` (scorebar). |
| `character-add MOD ID --first FIRST --last LAST [--nickname ...]` (alias `new-character`) | Add or update a genuinely new playable roster character in a mod (`characters.json`). Options: `--body Cust_Man_00..05/Cust_Fem_00..01`, `--skin 01..03` / `--skin-asset NAME`, `--hair 00..16` / `--hair-asset NAME`, `--eyeball 01..04` / `--eyeball-asset NAME`, `--shirt 01..17`, `--shirt-texture IMAGE`, `--face-texture IMAGE`, `--arms-texture IMAGE` (PNG or matching DXT1/DXT5 DDS), `--walkout WAV`, `--rank`, `--average`, `--weight 14..29`, `--nationality`, `--base-pro`, `--no-activate`. Glasses are not available for new characters (leave `--glasses-asset` empty). Copies the base body/walk-in/shirt archives and, when custom face/arms textures are present, the skin archive to `Chars/<prefix>*.asrBE`, rewriting embedded shirt/skin model names to the character's prefix. Existing custom textures are preserved on unrelated edits; changing body or skin tone clears custom face/arms textures and removes the stale skin archive. Enables the mod unless `--no-activate`. |
| `character-list MOD` | List the new roster characters defined in a mod with body/skin/hair/eyeballs, shirt, shirt/face texture and walkout song. |
| `character-refresh MOD [ID]` | Rebuild one or all new characters' `Chars/<prefix>*.asrBE` archives in place while preserving existing custom shirt/face/arms textures. Migrates older mods to the per-character shirt/skin texture namespaces, `MARE` lookup keys and material IDs (fixes two custom characters sharing a stock shirt/skin variant showing the same textures). |
| `character-shirt MOD ID IMAGE` | Replace a new character's shirt diffuse texture from a PNG (same size as the base diffuse, e.g. 1024x1024) or matching DXT1/DXT5 DDS; rebuilds `Chars/<prefix>_Shirt_01.asrBE` while keeping any custom skin archive. |
| `character-shirt-export MOD ID OUT [--opaque]` | Export the character's current shirt diffuse as an editing-guide PNG (RGBA by default, `--opaque` drops alpha) or raw `.dds`. |
| `character-skin-texture MOD ID {head\|arms} IMAGE` | Replace a new character's head/face (`head`) or arms (`arms`) diffuse texture from a PNG (same size as the base diffuse, typically 1024x1024) or matching DXT1/DXT5 DDS. Creates or updates `Chars/<prefix>_Skin_01.asrBE` and preserves the other skin part and existing shirt texture. |
| `character-skin-export MOD ID {head\|arms} OUT [--opaque]` | Export the character's current head/face or arms diffuse as an editing-guide PNG (`--opaque` drops alpha) or raw `.dds`. Works whether or not a custom skin archive exists yet (uses the stock skin tone as the base). |
| `character-preview MOD OUT [--id ID] [--body ...] [--skin ...] [--hair ...] [--eyeball ...] [--shirt ...] [--face-texture IMAGE] [--arms-texture IMAGE] [--shirt-texture IMAGE] [--angle DEG] [--view full\|head\|portrait] [--size WxH]` | Render a software-rendered PNG preview of the character appearance (arms-down pose, directional shading). `MOD` may be `-` for stock assets only; `--id` loads an existing character's defaults and custom mod archives when body/skin/shirt still match; pending `--*-texture` images override before import. Default `--angle -22` (three-quarter view), `--view full` (360x470, transparent), `head` close-up (320x320, transparent) or `portrait` (256x256, opaque gray headshot like the stock player-select cells). Requires `numpy`; see limits below. |
| `character-portrait MOD ID [IMAGE]` | Assign a PlayerSelect/Results portrait cell to a new character: omit `IMAGE` to auto-render a 256x256 headshot from its saved appearance, or pass a PNG/JPG/DDS to use as the portrait (center-cropped/resized). Updates `portraits/<id>.png`, `characters.json` (`portrait_cell`, `portrait_image`) and the three portrait-atlas GUI overlays in the mod. Max 9 portrait characters per mod. |
| `character-shirt-template OUT [--body BODY] [--shirt NN] [--opaque]` | Export a stock shirt diffuse (`Cust_*_Shirt_*` texture) as a PNG editing guide or `.dds`; used by the embedded shirt designer as its base for new/unsaved characters. |
| `character-song MOD ID WAV` | Copy a PCM/float WAV into the mod (`audio/char_<id>_walkout.wav`) as the character's walkout song; played on the host PCM mixer during their walk-in instead of the default walk-in track. |
| `tv-logo MOD IMAGE` | Copy a PNG/JPG/BMP watermark into the mod (`tv_logo.<ext>`) and set `"tv_logo"` in `mod.json`; shown at top-right during walk-ons/matches (hidden in menus). |
| `arena-swap MOD TARGET_ENV SOURCE_ENV [--loading-screen]` | Replace an arena env with another env's level; optionally copy matching `loadenvN.guiBE` too. |
| `fmv-swap MOD NAME FILE.bik` | Replace `FMV/NAME.bik` (e.g. `OG_logo`, `PDC_logo`, `Redoubt`). |
| `song-swap MOD TARGET_STREAM SOURCE_STREAM` | Rebuild `StreamingSounds.asrBE` with TARGET's payload replaced by another existing stream's audio (no XMA2 encoder needed). |
| `song-import MOD TARGET_STREAM FILE.wav` | Replace a streaming entry with an external XMA2 WAV (`fmt` tag 0x0166). |
| `song-setbreak MOD FILE.wav` | Copy a PCM/float WAV into the mod (`audio/setbreak.wav`) and set `"set_break_song"` in `mod.json`. This overrides the built-in "Chase the Sun" track for that mod; the game loader passes it to the set-break / match-end hook automatically. It plays on the break after each won set while another set remains (stopping when the next set begins), and also at match end from the winning dart through the Final Score screen (looping until you leave results, replacing the game's stats music while active). (`song-180` remains as a legacy CLI alias.) |

Global options: `--game DIR`, `--mods-dir DIR`, `--no-cache`.

## How it works

- **Decompression**: `pdc_toolkit/xctd.py` parses the XCTD header/segment table and
  strips the 2-byte chunk framing (same format as `XMemDecompressSegmentTD` / QuickBMS
  `unxmemlzx`); `pdc_toolkit/lzx.py` is a Python port of libmspack's LZX decoder
  (MSB-first 16-bit words, 32 KiB frames, verbatim/aligned/uncompressed blocks, E8
  translation). Raw files are passed through unchanged.
- **Cache**: decompressed source assets are cached under `mods/.cache/raw/`. The game
  loader skips `.` folders, and `pack` only zips the mod folder itself, so the cache is
  never shipped or loaded.
- **Asura edits**: `asura.py` rebuilds only the affected file/chunk:
  - HTXT text tables get new UTF-16BE strings, updated byte count/size fields, preserved
    key hashes and trailer.
  - RSCF texture payloads are copied inside raw env files (same size required, checked).
  - ASTS streaming banks are rebuilt with recomputed table offsets/sizes.
- **Mod layout** matches the game tree exactly, e.g.:
  ```
  mods/my-mod/
    mod.json
    Text/Menu/Menu_En.asrBE
    Chars/Taylor.asrBE
    Chars/Taylor_Walkin.asrBE
    Envs/env_03.xbox360
    Sounds/StreamingSounds.asrBE
    audio/setbreak.wav
  ```
  `mod.json` only carries metadata (and `set_break_song` for the game loader); the VFS overlay
  serves every other file by path. (Files saved with the old `audio/180.wav` + `"180_song"`
  layout still load via the compatibility alias.)

## Launcher Mods tab

The launcher's **Mods** tab manages the same `<game folder>/mods/` directory and `active.txt`
format as this toolkit and the game loader:

- Lists installed mods with checkboxes (checked = enabled in `active.txt`) and `mod.json`
  metadata (version/author/description, `between-sets song` marker).
- **Move up / Move down** changes priority among enabled mods (first line wins, matching the
  overlay order).
- **Install mod (.zip)…** extracts a `pdcmod pack` archive (or a normal zip with a single
  top-level mod folder) into `mods/<zip name>/`, creates a minimal `mod.json` if missing, and
  enables it at highest priority. Unsafe archive paths and name clashes are rejected.
- **Open folder** opens the mods directory; **Remove** deletes the selected mod folder after
  confirmation and updates `active.txt`.
- When a game folder isn't configured yet, the tab explains that game files must be set up
  first; once installed, `C:\PDC TEST\mods` is used for the usual install layout.

## Desktop Mod Creator UI (`launcher/PDCModCreator`)

`PDCModCreator.exe` is a WPF app with the same visual style as the launcher. It wraps the
Python toolkit for the selected game folder (`<InstallDir>/mods`, with the same auto-detection
as `pdcmod`) and talks to `tools/pdcmod.py` under the hood, so no binaries are edited by the
UI itself.

Tabs:

- **Mod** — list installed mods (`mod.json` metadata), enable/disable checkboxes, create a new
  mod (name/description/author), pack the selected mod to `.zip`, open the mods/local folder.
- **Text** — pick any `Text/Menu/Menu_*.asrBE` or `Text/Network/Network_*.asrBE`, search keys
  or values, select a key, edit the value and save it into the selected mod.
- **Graphics** — character swap (roster slot <- source model), dartboard swap, arena level
  swap (optional loading screen), FMV replacement (`.bik` picker).
- **Textures** — browse textures in the selected arena env (`env_01..08`) or the match HUD
  (`GUIMenu/Hud.guiBE`) with search; select a texture and **Export PNG** (editing guide) or
  **Export raw DDS**; **Export all PNGs in this asset to folder** for a bulk editing guide
  (mirrors the texture subfolders, skips XPR2); choose a PNG/DDS and **Replace** it in the
  selected mod; **Swap dartboard model + material** (`dartboard-model`, trainer board); and
  **Set TV logo** (`tv-logo`, top-right watermark during matches).
  - **Opaque RGB guide PNGs** (checked by default) flattens alpha so DXT5 alpha-masked
    textures (e.g. the dartboard face, whose wire/rim mask lives in alpha) show fully in
    image editors.
  - **Keep original alpha mask when importing PNG (DXT5)** (checked by default) copies the
    target's original DXT5 alpha blocks back after import, so editing the opaque RGB guide
    keeps the original wire/rim/gloss mask. Uncheck it when you deliberately edited alpha.
- **Characters** - manage new playable roster characters in the selected mod: choose an
  existing character or start a **New** one, set ID/names/nickname/body model/shirt variant/
  skin tone/hair style/eyeballs/rank/average/weight/nationality, and **Save character to
  mod** (`character-add`). A **Live preview** pane on the right renders the current
  appearance (3D software preview, see below) and refreshes automatically when body, skin,
  hair, eyeballs, shirt, view or angle change, including pending PNG/DDS files
  chosen for face/arms/shirt before importing. It offers **Full body** and **Head close-up**
  views, an angle slider (-180°..180°) and Front/3/4/Side/Back buttons.
  - **Player-select portrait** section: shows the saved `portraits/<id>.png` thumbnail, has
    **Refresh from appearance** (`character-portrait` without image) and **Choose PNG/JPG…**
    (`character-portrait` with an image). **Auto-update portrait on save / texture import**
    is checked by default, so saving the character or importing face/arms/shirt textures
    automatically refreshes the portrait cell and GUI overlays (choosing a custom portrait
    image unchecks it so later auto-updates do not overwrite it).
  - **Embedded shirt designer**: **Open shirt designer** replaces the left form with an
    interactive 1024x1024 shirt-texture editor while the live character preview stays on the
    right and updates live. It loads the pending shirt PNG or the current mod/stock shirt
    texture (`character-shirt-export` / `character-shirt-template`). Tools: **Base color**
    (pick any color via the Windows color dialog, mode `Tint (multiply)` / `Colorize (keep
    shading)` / `Replace (solid)`, strength slider, Apply, Reset base image), layers:
    **Rectangle, Rounded, Ellipse, Triangle, Text** (content, font family, size, bold),
    **Logo…** (PNG/JPG/BMP image), **Checker** and **Stripes** (two colors + pattern size).
    Layers are edited by clicking/dragging on the canvas (move; drag the orange corner
    handle to resize; text resizes its font), changing X/Y/W/H, rotation (-180°..180°),
    opacity and colors; the layer list supports Up/Down/Copy/Delete/Clear. Edits update a
    pending designer PNG and the live preview; **Import to mod** runs `character-shirt`
    (and auto-updates the portrait if enabled), **Back to character** returns to the form
    with the design kept as the pending shirt image so **Save character to mod** / **Import
    shirt texture** can also persist it. Closing/reopening starts from the flattened
    pending/current shirt texture (layer objects are not saved as a project file).
  - The **Face / skin
  texture (head & arms)** section selects `Head (face)` or `Arms`, chooses a PNG/DDS,
  exports the current diffuse as a PNG editing guide (`character-skin-export`) and imports
  it (`character-skin-texture`); choosing a skin image before saving also passes it to
  `character-add` (`--face-texture` / `--arms-texture`). The **Shirt texture** section
  exports the current shirt PNG, chooses a PNG/DDS and imports it (`character-shirt`); the
  walkout section picks a PCM/float WAV and sets the character's walkout song
  (`character-song`). New characters are injected into the real `dplr` roster and appear in
  PlayerSelect and the online personal-settings character list after the pros (before saved
  custom slots).
  - The preview is a lightweight software renderer (`tools/pdc_toolkit/preview.py`,
    `character-preview` command) that parses the game's RSCF v3 character meshes/textures
    directly, poses the arms down, attaches hair/eyeballs with the stock skeleton/HMPT
    helpers and applies the selected face/arms/shirt textures. It needs `numpy` and the
    decompressed stock assets; the first preview using an asset may take a few seconds while
    `mods/.cache/raw` is populated, subsequent updates are typically ~1-2 s.
  - Preview approximations: hair is drawn opaque (game hair uses low-alpha strand masks),
    eyelashes are omitted, XPR2 normal/specular maps and glasses are not shown, and lighting
    differs from the final in-game walkout/stage lighting. It is meant for checking
    body/skin/hair/eyeball/texture choices before testing in-game, not as a mesh editor.
- **Audio** - list all 38 streams in `StreamingSounds.asrBE`, swap a target stream's audio with
  another existing stream, import an XMA2 WAV into a stream, and set a custom PCM/float WAV as
  the set-break / match-end song (writes `audio/setbreak.wav` + `mod.json`).

Run from the repo (Python + toolkit found automatically):

```powershell
dotnet build launcher\PDCModCreator\PDCModCreator.csproj -c Release
launcher\PDCModCreator\bin\Release\net9.0-windows\PDCModCreator.exe
# optional: --game "C:\PDC TEST" --mods-dir "C:\PDC TEST\mods"
```

Build/publish a self-contained single-file exe:

```powershell
dotnet publish launcher\PDCModCreator\PDCModCreator.csproj -c Release -r win-x64 `
  --self-contained true -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true `
  -p:EnableCompressionInSingleFile=true -p:DebugType=none -o dist
```

If `PDCModCreator.exe` is placed next to a `tools\pdcmod.py` folder it finds the toolkit
automatically (`PDC_TOOLKIT` env overrides the script path, `PDC_PYTHON` the interpreter).
Python 3 is required on the host; mod creation runs asynchronously with a busy status and
reports errors from the toolkit in the footer.

## Verified end to end

- `new` + `text-set ... S_EXHIBITION "Tournament Mode"` (longer than the original)
  rendered "Tournament Mode" on the main menu in the release build.
- `song-setbreak` + `mod.json` was picked up at launch (`mods: set-break song from ...`
  in the log, audio hook active); the `PDC_SET_BREAK_SONG` environment variable still
  overrides the manifest for tests. In a two-set automated match the log shows the WAV
  loaded and played when the first set was won and stopped when the next set's first dart
  was scored (`MOD SETBREAK: stopped after N frames (next set)`). Without a mod/env
  override the built-in `chasethesun.wav` next to the executable (shipped in the release
  payload) is used automatically, in offline and online matches.
- `character-swap` and `dartboard-swap` produce the same overlays that were verified
  in-game (see `docs/MODS.md`).
- `dartboard-model` (trainer) reproduces the verified model/material/texture swap
  byte-for-byte; `texture-set` with PNG/DDS changed the dartboard, arena backdrop, dartboard
  surround (`gr_env_02_dartsurround_01.tga`) and HUD scoreboard (`scorebar_texture.tga`) in
  match screenshots; `tv-logo` + `mod.json` showed the top-right watermark in walk-ons and
  gameplay and hid it in the main menu (`.tools/showcase_run/`).
- Mod Creator **Textures** tab (built Release exe): loads the env texture list, exports the
  selected texture as PNG (`.tools/ui_export_board.png`, 2,560,822 bytes for the 2048x2048
  board) and imports a PNG replacement into the selected mod (tested via UI automation;
  status `Replaced gr_env_03_stage_01.tga in 'ui_tex'.`). **Export all PNGs in this asset**
  wrote 111 nested PNGs from `Envs/Env_03.xbox360` in ~21 s (`texture-export-all`: 59 XPR2
  skipped, 3 cubemap/unsupported DDS reported); `GUIMenu/Hud.guiBE` exported 13 PNGs in ~2 s.
- `song-swap` / `ASTS` round-trip is byte-identical when unchanged.
- New roster characters (`character-add` / Mod Creator **Characters**):
  - Offline Exhibition: `Nova Storm` (Cust_Man_00, shirt 05) as player 2 renders in
    PlayerSelect, walkout (19 s) and in-match (opponent panel/gameplay); custom shirt PNG
    (red/yellow stripes, then a blue/white checker re-imported via `character-shirt`) shows
    in-game; a 4 s 22.05 kHz mono WAV was resampled to 192,000 stereo frames at 48 kHz,
    played on the walkout and finished naturally; a 120 s WAV was stopped at the end of the
    walkout (event 2/4, ~18.9 s, `walkout song stopped ... (walk-in ended)`).
  - Online (two Release clients, local discovery): host selects `Nova Storm` from the
    **Personal Settings** character dropdown in online Match Settings; the guest roster also
    contains Rex/Nova and both clients load `ModNOVA0000*`, play the custom walkout WAV for
    Nova (`MOD CHAR: playing walkout song for Nova Storm`) and render her (striped shirt) in
    the walkout and gameplay. Saved custom character `probe` and default pros still render.
  - Appearance follow-up (offline Exhibition, four new characters sharing `Cust_Man_02`):
    `Luke Littler` (`skin 02`, `Hair_Male_11`, eyeball `02`, custom green head/face and blue
    arms diffuse PNGs, blue/white checker shirt, 4 s walkout) renders in walkout and gameplay
    with the custom face/arms, hair and eyeballs, and the scorebar shows `Littler`; the log
    shows `skin_slot=v01 (custom skin)`, loaded `ModLITTLER0_Skin_01`, `Hair_Male_11` and
    `Cust_Man_eyeball_02`. `Plain Three` (`skin 03`, `Hair_Male_00` bald, no custom skin
    archive) renders the stock dark skin tone and bald head; the 4th character with a skin
    archive logs `no free skin slot ... custom skin texture skipped (stock tone ...)` and
    falls back to a stock tone without affecting the other characters. Older mods without a
    skin archive (`Rex`/`Nova` JSON) still load and render.
  - Shared-shirt fix: three custom characters on `Cust_Man_05` shirt `01` (`Luke Litller`,
    `Rafa Pego`, `Tiago Freitas`) were verified offline with the migrated mod selecting P1
    Luke and P2 Rafa: both render their own shirt textures in the same match (previously
    both showed the first character's shirt). Renaming only the texture paths still
    collided; updating the `MARE` texture keys and material IDs fixed it. Copied archives
    keep unique per-character tokens, keys and material IDs, and `character-refresh`
    migrates old mods without changing their custom textures.
- Longer walkouts (`src/walkout_patch.cpp`): the runtime VFS provider patches `Walkon_1` in
  `Envs/env_01..07.xbox360` lazily on first open (no overlay env files on disk; env_08 has
  no `Walkon_1` and is left alone), extending each walk-in by +12 s and inserting 6 extra
  camera cuts. Verified offline on `env_03` with `Luke Litller` (P1) vs `Rafa Pego` (P2):
  logs show `walkout cutscene extension enabled (+12s per player)` and `walkout cutscene
  extended in env_03.xbox360 (+12s, +6 camera cuts)`; both player walk-ins ran ~30.9 s
  instead of ~18.9 s (event 5 -> 4 and event 6 -> 2), extra camera shots rendered, the
  custom walkout WAV played until the extended end and stopped at event 2, and no black
  frames appeared. Patching mirrors the toolkit's `Walkon_1` layout: duration/CUTS event
  count updated, fade and end events moved to the new end, CTEV camera chunks inserted and
  RSFL offsets rebuilt; the provider reports the exact patched size to the engine cache.
  - Toolkit e2e: custom archives contain 4 embedded occurrences of the rewritten
    `<prefix>_Shirt_01`/`<prefix>_Skin_01` model name (RSCF model + HSKN/HMPT/HSBB); exported
    head texture matches the painted test image within DXT5 compression (MAD ~2 vs ~59 for
    the stock texture); unrelated edits preserve skin/shirt archive hashes, `character-shirt`
    preserves the custom skin archive, `character-skin-texture` on one part preserves the
    other, and changing skin tone removes the stale skin archive and clears face/arms
    texture metadata.
- Live character preview (`character-preview` + Mod Creator **Characters** tab): CLI
  rendered male and female stock/custom appearances (including a green-face/blue-arms/checker
  Littler test and female `Cust_Fem_00` + `Fem_Hair_15` + shirt 01) to transparent PNG in
  ~1-2 s once `mods/.cache/raw` is warm. UI automation verified the widened Characters tab
  (1000x900) renders the selected character (custom face/arms/shirt archive), re-renders
  when hair changes (`Hair_Male_11` -> `Hair_Male_03`), switches to **Head close-up**,
  previews a pending arms PNG before importing, switches to a female body (hair list becomes
  `Fem_Hair_01`) and re-renders for the **Back** angle button; the WPF image is loaded from
  the fresh PNG bytes so repeated renders at the same temp path update correctly.
- Player-select portraits: `character-portrait` rewrites blank portrait-atlas cells in
  `GUIMenu/Front_End.guiBE`, `InGame.guiBE` and `loader.guiBE` and the runtime detour on
  `sub_8232E6C0` returns the assigned cell's UV rectangle for each new character's `dplr`
  record. Verified with two characters (`Luke Littler` cell (0,0) and `Rafa Pego` cell
  (6,1)) in offline Exhibition: the PlayerSelect big card and the selected character square
  showed their generated faces (the stock silhouettes for unused custom slots stayed intact),
  while the original pro portrait cells were unchanged. A portrait generated for `Luke`
  after importing a custom shirt design then appeared automatically in PlayerSelect (checker
  shirt visible in the portrait). Custom image upload path (`character-portrait ... IMAGE`)
  was verified by CLI.
- Embedded shirt designer: UI automation created a checker layer, ellipse, text `LUKE` and a
  logo layer from `shirt_blue.png`, captured the embedded designer layout, verified the
  pending `pdc_shirt_design_*.png`, imported it via `character-shirt`, and checked the
  automatic portrait refresh. In-game the designed red/white checker shirt with the blue
  logo patch rendered in Luke's walkout, and PlayerSelect displayed the updated portrait with
  the designed shirt. Multi-layer resizing/rotation/color controls and selection handles
  share the same drawing pipeline; `character-shirt-template` exported the stock shirt base
  for new characters.
- Mod Creator **Characters** tab (built Release exe): side-by-side layout compiled clean;
  loads/saves characters through `character-add`/`character-shirt`/`character-song`
  (UI automation verified — see `.tools` test logs). Follow-up UI automation verified
  `Body Cust_Man_02`, `Skin tone 02`, `Hair_Male_11`, `Eyeballs 02`, choosing a head PNG
  before Save (`--face-texture` in `characters.json`), importing an arms PNG via **Import
  skin texture** (both face/arms metadata preserved), exporting a head guide PNG
  (543,071 bytes), importing/exporting the shirt texture (24,936-byte guide) and setting the
  walkout WAV (`Walkout song set for 'ace' in 'uichars'.`).

## Limits / next iterations

- Streaming walkout songs and SFX still need XMA2 audio for the engine's normal mixer;
  `song-swap` reuses existing XMA2 streams, `song-import` needs an XMA2 encoder. The
  set-break / match-end song path is different: it mixes PCM in the host hook, so any
  PCM/float WAV works (it plays once per set break and is cut off when the next set starts,
  and plays/loops at match end across the results screen until you leave).
- `character-swap` swaps the model + walk-in animation only. Names/trivia/portraits live
  in `Text/Menu` and `GUIMenu/Front_End.guiBE`; darts are separate `Darts/*.asrBE` files.
  All can be overlaid manually or extended with new toolkit commands later.
- The live preview is a software approximation: `numpy` is required; the character is shown
  in an arms-down pose with opaque hair, no eyelashes/glasses, no XPR2 normal/specular maps
  and simpler lighting than the game. Use it for choosing appearance/texture combinations;
  final walkout spacing/lighting can still differ slightly. The preview never writes to the
  mod (only a temp PNG), so pending texture choices can be previewed before importing.
- Auto-generated portraits use the same software preview (front view, gray background,
  head-and-shoulders framing) and need `numpy`; uploaded portrait images do not. Only 9
  blank cells exist in the stock PlayerSelect atlas (the 18 pro portraits and 3 custom
  silhouettes are preserved), so a mod can portrait at most 9 new characters; multiple
  mods that both patch the portrait atlas conflict (highest-priority mod's atlas wins), so
  keep portrait characters in one mod. Portrait/GUI overlays add ~29 MB of raw assets to a
  mod (compresses in mod zips).
- The embedded shirt designer is a flattened 1024x1024 texture editor: base-color
  operations modify pixels cumulatively (Reset base image restores the loaded base), layers
  live while the designer panel is open, and closing/reopening starts again from the pending
  or current shirt PNG (no project file / layer persistence). Stock shirt textures use a
  low-alpha mask that is treated as opaque in the designer (designs export opaque RGBA).
- New characters reuse one of the 8 in-game custom body models (`Cust_Man_00..05`,
  `Cust_Fem_00..01`), stock hair (`Hair_Male_00..16` / `Fem_Hair_01..15`), stock eyeballs
  (`01..04`) and one of the 17 stock shirt variants as mesh bases. The shirt diffuse and the
  head/face and arms skin diffuses are replaceable with PNGs of the same dimensions
  (typically 1024x1024; pure-Python DXT5 encoding takes ~5-6 s per map) or matching
  DXT1/DXT5 DDS; other XPR2 maps are not supported. **Body geometry is not editable**: the
  body/head/arms meshes are copied from the stock custom bodies, so faces and physiques can
  only be customized via the body model choice and face/arms textures — sculpting or
  importing new vertex geometry would need an Asura RSCF model v3 converter (not
  implemented). Glasses are not available for custom-style appearances. The stock skin
  lookup tables have 3 tone slots per body model, so at most 3 custom-skinned new characters
  per body can show custom head/arms textures at once (other characters using that body or
  saved custom slots may occupy some tones; extras log a warning and fall back to an
  available stock tone). Walkout songs accept PCM/float WAV (resampled to 48 kHz stereo in
  the host mixer; no XMA2 needed). Online matches require **both** players to install the
  same character mod (roster index/appearance/asset availability); the launcher's Mods tab
  can pack/install it as a normal mod zip. Names are injected as real roster entries so
  every mode (and the online character list) sees them just like the default pros; existing
  saves/characters are untouched.
- `dartboard-swap` targets `env_01..08` (not `Frontend.xbox360` yet); `arena-swap` does
  not rewrite tournament/venue text tables automatically.
- `texture-get`/`texture-set` support DDS DXT1/DXT5 and 8-bit non-interlaced PNG only;
  `XPR2` normal/reflection maps are listed but not editable. The pure-Python encoder is
  slow for 2048x2048 textures (about 1-2 minutes for the 12-mip board; pre-encoded DDS
  import is instant).
- `dartboard-model` currently supports only `--source trainer` (the game's second board
  asset); arbitrary custom meshes are not convertible yet.
- `tv-logo` is a client-side topmost layered window (borderless/windowed verified,
  exclusive fullscreen untested; PrintWindow of the game alone omits it, use a desktop/screen
  capture). It is not synced across online clients.
- No XCTD recompression (the game reads raw assets, so it is not needed; raw env files
  are large).
