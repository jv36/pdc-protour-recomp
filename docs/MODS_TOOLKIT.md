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
# add a character using one of the 8 in-game custom body models
python tools\pdcmod.py character-add my-mod nova --first Nova --last Storm --nickname "The Comet" `
  --body Cust_Man_00 --shirt 05 --shirt-texture nova_shirt.png --walkout nova_walkout.wav --rank 7
python tools\pdcmod.py character-list my-mod
# edit just the shirt texture / walkout song later
python tools\pdcmod.py character-shirt my-mod nova new_shirt.png
python tools\pdcmod.py character-shirt-export my-mod nova nova_shirt_guide.png --opaque
python tools\pdcmod.py character-song my-mod nova new_walkout.wav
```

`--shirt-texture` accepts a PNG (same size as the base shirt diffuse, e.g. 1024x1024) or
a matching DXT1/DXT5 DDS; `--walkout` accepts any PCM (8/16-bit) or 32-bit float WAV (it
is resampled to 48 kHz stereo at runtime). The toolkit copies the base body, walk-in and
shirt archives from your own game files into `mods/<mod>/Chars/<prefix>*.asrBE` and stores
`characters.json` in the mod folder.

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
| `wizard [--name NAME]` | Interactive mod creator menu (text, character swap, dartboard, arena, FMV, song, between-sets song, new playable character). |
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
| `character-add MOD ID --first FIRST --last LAST [--nickname ...]` (alias `new-character`) | Add or update a genuinely new playable roster character in a mod (`characters.json`). Options: `--body Cust_Man_00..05/Cust_Fem_00..01`, `--shirt 01..17`, `--shirt-texture IMAGE` (PNG or matching DXT1/DXT5 DDS), `--walkout WAV`, `--rank`, `--average`, `--weight 14..29`, `--nationality`, `--base-pro`, `--no-activate`. Copies the base body/walk-in/shirt archives to `Chars/<prefix>*.asrBE` (the shirt with the custom texture applied) and enables the mod unless `--no-activate`. Existing custom shirt textures are preserved when updating other fields. |
| `character-list MOD` | List the new roster characters defined in a mod with body/shirt, shirt texture and walkout song. |
| `character-shirt MOD ID IMAGE` | Replace a new character's shirt diffuse texture from a PNG (same size as the base diffuse, e.g. 1024x1024) or matching DXT1/DXT5 DDS; rebuilds `Chars/<prefix>_Shirt_01.asrBE`. |
| `character-shirt-export MOD ID OUT [--opaque]` | Export the character's current shirt diffuse as an editing-guide PNG (RGBA by default, `--opaque` drops alpha) or raw `.dds`. |
| `character-song MOD ID WAV` | Copy a PCM/float WAV into the mod (`audio/char_<id>_walkout.wav`) as the character's walkout song; played on the host PCM mixer during their walk-in instead of the default walk-in track. |
| `tv-logo MOD IMAGE` | Copy a PNG/JPG/BMP watermark into the mod (`tv_logo.<ext>`) and set `"tv_logo"` in `mod.json`; shown at top-right during walk-ons/matches (hidden in menus). |
| `arena-swap MOD TARGET_ENV SOURCE_ENV [--loading-screen]` | Replace an arena env with another env's level; optionally copy matching `loadenvN.guiBE` too. |
| `fmv-swap MOD NAME FILE.bik` | Replace `FMV/NAME.bik` (e.g. `OG_logo`, `PDC_logo`, `Redoubt`). |
| `song-swap MOD TARGET_STREAM SOURCE_STREAM` | Rebuild `StreamingSounds.asrBE` with TARGET's payload replaced by another existing stream's audio (no XMA2 encoder needed). |
| `song-import MOD TARGET_STREAM FILE.wav` | Replace a streaming entry with an external XMA2 WAV (`fmt` tag 0x0166). |
| `song-setbreak MOD FILE.wav` | Copy a PCM/float WAV into the mod (`audio/setbreak.wav`) and set `"set_break_song"` in `mod.json`. This overrides the built-in "Chase the Sun" break track for that mod; the game loader passes it to the between-sets hook automatically. It plays on the break after each won set while another set remains, stopping when the next set begins. (`song-180` remains as a legacy CLI alias.) |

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
  rank/average/weight/nationality, and **Save character to mod** (`character-add`). The
  shirt section **export current shirt PNG** (editing guide), chooses a PNG/DDS and imports
  it as the character's custom shirt texture (`character-shirt`); the walkout section picks
  a PCM/float WAV and sets the character's walkout song (`character-song`). New characters
  are injected into the real `dplr` roster and appear in PlayerSelect and the online
  personal-settings character list after the pros (before saved custom slots).
- **Audio** - list all 38 streams in `StreamingSounds.asrBE`, swap a target stream's audio with
  another existing stream, import an XMA2 WAV into a stream, and set a custom PCM/float WAV as
  the between-sets song (writes `audio/setbreak.wav` + `mod.json`).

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
- Mod Creator **Characters** tab (built Release exe): side-by-side layout compiled clean;
  loads/saves characters through `character-add`/`character-shirt`/`character-song`
  (UI automation verified — see `.tools` test logs).

## Limits / next iterations

- Streaming walkout songs and SFX still need XMA2 audio for the engine's normal mixer;
  `song-swap` reuses existing XMA2 streams, `song-import` needs an XMA2 encoder. The
  between-sets song path is different: it mixes PCM in the host hook, so any PCM/float WAV
  works (it plays once per set break and is cut off when the next set starts).
- `character-swap` swaps the model + walk-in animation only. Names/trivia/portraits live
  in `Text/Menu` and `GUIMenu/Front_End.guiBE`; darts are separate `Darts/*.asrBE` files.
  All can be overlaid manually or extended with new toolkit commands later.
- New characters reuse one of the 8 in-game custom body models (`Cust_Man_00..05`,
  `Cust_Fem_00..01`) and one of the 17 stock shirt variants as the mesh base. The shirt
  diffuse is replaceable with a PNG of the same dimensions (typically 1024x1024; pure-Python
  DXT5 encoder takes ~6 s) or a matching DXT1/DXT5 DDS; custom body meshes/other XPR2 maps
  are not supported. Walkout songs accept PCM/float WAV (resampled to 48 kHz stereo in the
  host mixer; no XMA2 needed). Online matches require **both** players to install the same
  character mod (roster index/asset availability); the launcher's Mods tab can pack/install
  it as a normal mod zip. Names are injected as real roster entries so every mode (and the
  online character list) sees them just like the default pros; existing saves/characters
  are untouched.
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
