# PDC World Championship Darts: Pro Tour

A native Windows x64 recompilation of **PDC World Championship Darts: Pro Tour** (Xbox 360,
EU, Title ID `4F4707D1`, Media ID `2A15DAC3`) built with the
[ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) v0.15.0.

The goal is, in the future, to have fully working online and mods, making the game updated to the current darts scene: the ultimate videogame darts experience!

The game's PowerPC code is statically recompiled to C++ and linked against ReXGlue's
Xbox 360 runtime (Xenia-derived kernel + Xenos GPU emulation). No emulator is involved at
run time.

**This repository contains no game data.** `assets/` is extracted from your own disc image.

![Gameplay, Release build](docs/screenshots/09-release-gameplay.png)

## Status

For now, fully working:

- boot logos, legal notice, title screen
- an Exhibition match
- character select (P1 + P2, Auto Set works) → pre-match VS / control-assist dialog
- match loading, tutorial card, stage MC intro, player walk-ons, arena shots
- gameplay view (dartboard + player) renders and plays at ~50–60 fps (vsync)
- also tested a career mode match and it saves and works
- online play: account sign-in, matchmaking/lobbies, full 1v1 matches (legs/sets/rematch),
  in-game leaderboards backed by real server stats (3-dart average, matches/legs won/played,
  LWAT), and an **in-game Online Hub** (Online Play → **Party Games and Tournaments**) for
  party game modes and single-elimination online tournaments (*Play It Your Way*: choose game
  type/sets/legs, up to 8 players, bracket advances automatically), via the self-hosted relay
  server (`server/`) and the launcher
- main menu **Quit Game** row (added at runtime to the game's own menu layout; no game data is
  shipped)
- launcher: account sign-in, install/update flow, display/resolution/quality/V-Sync settings,
  **Skip intro to main menu**, and a **Mods** tab (enable/disable/reorder/install/remove mods;
  see `docs/MODS.md` and `docs/MODS_TOOLKIT.md`); plus a launcher-styled **Mod Creator** WPF UI
  (`launcher/PDCModCreator`) wrapping the toolkit (text, character/dartboard/arena/FMV swaps,
  walkout song swaps, between-sets song)
- texture & overlay modding: Mod Creator **Textures** tab and `pdcmod` texture commands
  (browse/export existing textures as opaque PNG guides, bulk PNG export, import PNG/DDS with
  optional DXT5 alpha-mask preservation, dartboard model/material swap) plus a client-side
  top-right **TV channel logo** overlay (`"tv_logo"` in `mod.json`) shown during matches
- new playable roster characters: Mod Creator **Characters** tab / `pdcmod character-add`
  injects genuinely new roster entries (real `dplr` entries, not in-game-creator save slots)
  usable in every mode including online, reusing the in-game custom body assets with
  selectable body model/skin tone/hair/eyeballs, editable face/head, arms and shirt textures
  (PNG/DDS) and walkout WAV (`character-skin-texture`, `character-skin-export`,
  `character-shirt`, `character-song`), with a **live 3D preview** in the Mod Creator
  Characters tab (full body/head close-up, rotate slider, previews pending texture files),
  an embedded **shirt designer** (colors/tints, checker/stripes, shapes, text, logos, layers,
  drag/resize/rotate with live preview) and auto/custom **Player-select portraits** (face on
  the PlayerSelect big card and character squares; `character-portrait`). Each custom
  character gets its own shirt/skin texture namespace and material IDs, so several custom
  characters sharing one stock shirt/skin variant each show their own textures (older mods
  can rebuild their archives with `pdcmod character-refresh`). Body meshes are stock copies
  (no vertex sculpting yet)
- longer player walkouts: each arena's `Walkon_1` walk-in cutscene is patched at runtime with
  +12 seconds and 6 extra camera cuts per player (cycling through the cutscene's existing
  cameras); `PDC_WALKOUT_EXTEND` seconds overrides the extension (`0` disables; clamped
  0..30), and a mod's own env asset still takes precedence. Works for stock pros and for
  custom characters with their custom walkout songs
- built-in **Chase the Sun** music track (shipped in the release payload; plays
  automatically on set breaks and at match end, looping on the Final Score screen until you
  leave, offline and online; replaces the results-screen music while it plays, and
  mod/env overrides are still supported)

Two code-level fixes were needed to get here (both are in the project, see below):
a `setjmp`/`longjmp` pair for codegen, and the ROV render-target path for the lighting.

Note that this is still on an experimental phase: if you find any bugs or have any idea - open up an issue!

## The lighting issue (and why it is fixed here)

On Xenia Canary, this game has a lighting issue: characters' faces and the arena crowd are rendered almost black while unlit surfaces (dartboard, backdrop, UI) look fine.

The Asura engine is a deferred renderer that relies on the Xbox 360's 10 MB EDRAM being
reinterpreted in different formats between passes. ReXGlue's Direct3D 12 driver has two
ways to emulate EDRAM:

| `gpu.d3d12.render_target_path` | What it does | Result in this game |
|---|---|---|
| `rtv` (default on non-Intel GPUs) | Host render targets + copies between EDRAM formats | Dynamic lighting lost: dark faces/crowd, visible in gameplay and walk-ons |
| `rov` | Rasterizer-ordered views: renders straight into an emulated EDRAM buffer, blending/depth/format encoding done in shaders | Lighting correct |

`src/main.cpp` sets the accurate path as the project default from `OnConfigure`:

```cpp
REX_TRY_VOID(settings.SetText(rex::SettingLayer::kTitle, "gpu.d3d12.render_target_path", "rov"));
REX_TRY_VOID(settings.SetText(rex::SettingLayer::kTitle, "gpu.vulkan.render_target_path", "fsi"));
```

Before (RTV) / after (ROV), same scene and same build otherwise:

| Before — RTV | After — ROV |
|---|---|
| ![](docs/screenshots/04-walkon-before-rtv.png) | ![](docs/screenshots/05-walkon-after-rov.png) |
| ![](docs/screenshots/06-gameplay-before-rtv.png) | ![](docs/screenshots/07-gameplay-after-rov.png) |


## The other fix: CRT setjmp / longjmp

With only the stock manifest the game crashed 0.7 s after the title thread started:

```
C system  unhandled title read of 0x000001A4, guest address 0x000001A4, guest thread MainThread
C system      [9] pdc_protour.exe+0x00ad6837 (__imp__sub_824977A8)
```

The XEX's statically linked MSVC CRT uses `setjmp`/`longjmp` for non-local jumps. Without
help, the recompiled `longjmp` restores `r13–r31`, `f14–f31`, `v64–v127`, CR, LR and SP
from the jump buffer and then `blr`s which in recompiled code is a plain C++ `return` to
its caller instead of a jump to the saved PC. The caller (`sub_82406308` →
`sub_824976C8` → `sub_824977A8`) then continues with registers taken from the jump buffer
(`r31 = 0`) and dereferences `r31 + 420` → the `0x1A4` fault.

The two functions were located in the generated code:

| Role | Guest address | How it was identified |
|---|---|---|
| `setjmp` | `0x82646310` | stores `f14–f31` at `[r3+0..136]`, `r13–r31` at `[r3+152..296]`, `v64+` after, with the MSVC hook-pointer check (the mirror of `longjmp`) |
| `longjmp` | `0x82645ED0` | restores `f14–f31`, `r13–r31`, `v64+`, `r1`, CR and LR from the buffer in `r7`, and calls `RtlUnwind` when a target PTE is set (found by its `RtlUnwind` call) |

They are wired up in `pdc_protour_manifest.toml`:

```toml
[entrypoint]
setjmp_address = 0x82646310
longjmp_address = 0x82645ED0
```

Codegen now emits `ppc_setjmp` / `ppc_longjmp` (host `setjmp` / `longjmp`) at the 7 and 21
call sites; the boot completes normally.

## Build

### Requirements

- Windows 10/11 x64.
- A C++ build environment with **Clang 22 or newer** (`clang++` on `PATH`), CMake 3.25+,
  Ninja, the MSVC linker and a Windows 10/11 SDK (`fxc.exe` compiles the Direct3D 12
  shaders). Tested here with Visual Studio 2022's MSVC toolchain + standalone LLVM 23.1.2,
  CMake 4.4.3 and Ninja; [ReXGlue's Getting Started](https://docs.rexglue.com/getting-started/)
  lists the same setup with Visual Studio 2026. From a plain PowerShell it can help to run
  the commands in a "Developer PowerShell for VS", so `link.exe` and the Windows SDK are
  found.
- **ReXGlue SDK v0.15.0 (win-amd64)**: either unzip
  `rexglue-sdk-0.15.0-win-amd64.zip` from the
  [v0.15.0 release](https://github.com/rexglue/rexglue-sdk/releases/tag/v0.15.0), or build
  and install the SDK from source (the install step registers it with CMake).
- A Direct3D 12 GPU with rasterizer-ordered views: NVIDIA Maxwell 2 (GTX 950) or newer,
  AMD Vega or newer, Intel Gen7.5+. ROV is what fixes the lighting; a GPU without it falls
  back to RTV and renders the dark picture.
- Your own copy of the **Xbox 360 EU release (Title ID `4F4707D1`, Media ID `2A15DAC3`,
  v0.0.0.3)**. The `setjmp`/`longjmp` addresses and the generated code target this exact
  XEX; other regions or title updates are untested.

### Game files

Put the extracted disc contents in `assets/` at the repository root, so that
`assets/default.xex` sits next to `assets/Chars/`, `assets/Envs/`, … :

```powershell
extract-xiso.exe -x -d assets "<path to your iso>"
```

(Any Xbox 360 ISO extractor works; [extract-xiso](https://github.com/XboxDev/extract-xiso)
is what was used here.)

### Compile

From the repository root, with `clang++`, `cmake` and `ninja` on `PATH`:

```powershell
cmake --preset win-amd64 -DCMAKE_PREFIX_PATH="C:/path/to/rexglue-sdk-0.15.0/win-amd64"
cmake --build --preset win-amd64-release
```

`-DCMAKE_PREFIX_PATH` points CMake at the unzipped SDK package; replace it with your path
(forward slashes work). If you built and installed the SDK from source, CMake's user
package registry already knows it and you can leave the argument out.

The build runs `rexglue codegen` automatically whenever the manifest, the XEX or `src/`
changes (187 generated source files, no validation errors) and links the program to
`out/build/win-amd64/Release/pdc_protour.exe`. To run codegen by hand, put the SDK's `bin`
folder on `PATH` first.

## Run

From the repository root:

```powershell
.\out\build\win-amd64\Release\pdc_protour.exe --title.game_root=assets
```

or just run/double-click `run.cmd`, which adds `--hid.mnk_mode=true` so the keyboard drives
the pad (it works from any working directory). `--title.game_root` is resolved from the
current directory when you start the exe by hand.

Useful command-line options:

| Option | Why |
|---|---|
| `--title.game_root=assets` | Required: folder with `default.xex` and the game files. |
| `--hid.mnk_mode=true` | Keyboard acts as an Xbox 360 pad (off by default). |
| `--gpu.d3d12.render_target_path=rtv` | Diagnostic only: reproduces the dark-lighting bug. |
| `--log.level=info` | More log output (`warn` and up by default). |

**Use the Release build to play.** In the Debug build the SDK's `REX_ASSERT_ALWAYS` is
active; during shutdown the GPU thread can hit `indirect buffer failed to execute a packet`
and the Debug CRT opens a modal assertion box, which hangs the process on exit. Release
compiles that assert out and the window closes cleanly (exit code 0 within a couple of
seconds).

### Keyboard controls (`--hid.mnk_mode=true`, as set by `run.cmd`)

| Pad | Key |
|---|---|
| A | `Space` or `;` |
| B | `'` or `Backspace` |
| X | `L` |
| Y | `P` |
| Start | `X` or `Enter` |
| Back | `Z` or `Tab` |
| Left stick | `W` `A` `S` `D` |
| D-pad | `Shift` + arrow keys (or pass `--hid.keybind_dpad_down=Down` etc. to use plain arrows) |
| Triggers / bumpers | `Q`/`I`, `E`/`O`, `1`, `3` |

Real Xbox controllers also work through the SDL3 and XInput HID drivers.

## Launcher, online play and release package

The **Releases** page provides a Windows release zip (`PDCProTourRecomp-v0.1.3-win64.zip`,
~138 MB). It contains **no game data**: `PDCLauncher.exe`, `PDCModCreator.exe`, the recompiled
game runtime (`payload\pdc_protour.exe` + ReXGlue/SDL3 DLLs + `extract-xiso`), the bundled
`payload\chasethesun.wav` set-break / match-end track and the mod toolkit under `tools\`. You still
need your own Xbox 360 EU disc image (`4F4707D1`) or extracted game folder.

1. Unzip the release anywhere and run `PDCLauncher.exe`.
2. Pick your `.iso` / `.xiso` or extracted game folder, then choose a writable install folder.
   The launcher copies the runtime there, extracts/copies the game files to `<install>\assets`
   once (using `extract-xiso` for images), and remembers the location in
   `%APPDATA%\PDCProTour\launcher.json`.
3. Create an account or sign in on the pre-filled public server
   (`darts.joaovicente.dev:27020`), then press **Play Online** (or **Play Offline** for the
   normal offline modes).
   In game, open **Online Play → Party Games and Tournaments** for the in-game online hub:
   - **Party Games**: pick any game type (Around The Clock, Cricket, Killer, Knockout,
     Shanghai, etc.), then **Host Party Game** or **Find Party Game**. The host's rules are
     sent to the opponent automatically.
   - **Tournaments**: choose game type/sets/legs, create or join an open tournament, and start
     it from the host's screen (2–8 players, single elimination). The hub shows your match
     (HOME vs opponent or AWAY at opponent) and launches the reserved tournament lobby; results
     advance the bracket automatically.
   - **Leaderboards** are fed by the server (3-dart average, matches/legs won/played, LWAT),
     and the runtime overlays corrected menu wording for the online screens (no invite flow).
   The main menu also has a **Quit Game** row to close the game cleanly.
4. The **Settings** tab selects display mode (borderless fullscreen / exclusive fullscreen /
   windowed), resolution, render quality (Performance / Balanced / High / Ultra), V-Sync, and
   **Skip intro to main menu** (skips the boot logo FMVs and auto-advances the title screen).
5. Updates: replace the launcher/release files and press Play. The launcher refreshes changed
   runtime binaries in the install folder automatically; `assets\` and `user\` (cache) are
   left untouched, so game data never needs re-extracting.

Online uses the title's own Xbox LIVE/XNK protocol (F000/T0/T1/T2/T3/T8/T9/TA) emulated by the
hooks in `src/pdc_protour_hooks.cpp`, relayed through `server/pdc_server.py` (Python 3 stdlib,
accounts/lobbies/TCP relay/W-L stats; deploy unit + README under `server/`). The server control
port is `27020` and relay ports are `27100-27199` (no client port forwarding needed). Technical
notes and the full protocol/reverse-engineering log are in [docs/ONLINE.md](docs/ONLINE.md).
Build with `--title.game_root=<iso-or-assets> --hid.mnk_mode=true`; online hooks only activate
when the launcher sets `PDC_ONLINE_EXPERIMENT=1` (plus `PDC_ONLINE_SERVER`, token/name/XUID).
The community server domain is `darts.joaovicente.dev`; see `server/README.md` to host your own.

## The `cache:` (utility) drive

The Asura engine keeps converted copies of its `.asrBE` assets on `cache:`
(`cache:\$cache$\fonts.asrBE_<hash>`, `buttons.asrBE_<hash>`, `dir`, `spc`,
`StreamingSounds.asrB_<hash>`, …). The title links `cache:` to `\Device\cache0` through
its own `XMountUtilityDrive` code, but the SDK has no filesystem behind that device, so
without help every probe fails and the engine falls back to reading the disc files
unchanged (with two warning lines per asset in the log).

`PdcProtourApp::OnTitleLaunch` puts a writable host folder behind the device the title
expects — `{app.user_root}\utility_drive` mounted at `\Device\cache0` - and pre-creates
`$cache$` (the engine treats an existing cache root as a formatted drive). On first boot
the engine converts assets into that folder as they are used - about 47 MB just to reach
the title/menu, ~175 MB including one loaded match (fonts, menus, sounds, both players'
models and the venue) - and later runs read them from there. It is still the title's own
cache format; the recomp only provides the volume. Delete
`out\build\win-amd64\Release\user\utility_drive` to start with a cold cache.

## Non-fatal log noise

Remaining messages on a clean boot; none prevent the game from running:

- `no mount covers 'cache:\...'` / `NtCreateFile failed ... 0xc0000034` on the very first
  probes, until the engine has written the cache files (and one `0xc0000035` because
  `$cache$` already exists, which it tolerates). After the first run these go away.
- `no mount covers '\Device'` / `NtCreateFile failed path='\Device\Image'`,
  `unimplemented: XexLoadImageHeaders()`, `unimplemented: XFileFsDeviceInformation`,
  `unimplemented: NtQueryInformationFile(XFileXctdCompressionInformation)` — harmless
  kernel stubs (Xenia logs the equivalent).

## Project layout

```
pdc_protour_manifest.toml   ReXGlue manifest (entrypoint, setjmp/longjmp addresses)
CMakeLists.txt              build script (rexglue_project + OBJECT hook library)
CMakePresets.json           stock ReXGlue presets (win-amd64, etc.)
src/main.cpp                PdcProtourApp: ROV/FSI defaults, cache: mount, mods/ + generated menu overlays
src/gui_patch.cpp           runtime Front_End.guiBE overlay (main-menu Quit Game row, XCTD/LZX decode)
src/walkout_patch.cpp       runtime Walkon_1 cutscene extension (longer walkout + extra camera cuts)
src/online_ui.h/.cpp        in-game ImGui online hub (party games + tournaments) and server worker
src/pdc_protour_hooks.cpp   online/Xbox LIVE hooks, in-game hub guest bridge, quit callback, intro/song hooks
launcher/                   PDCLauncher WPF app + PDCLauncher.Core (server client, installer, launcher)
launcher/PDCModCreator/     launcher-styled WPF Mod Creator UI wrapping tools/pdcmod.py
server/                     Python 3 online server (accounts, lobbies, TCP relay, W/L stats) + deploy files
tools/pdcmod.py             mod creator toolkit (CLI + wizard, pure-Python XCTD/LZX unpacker)
docs/ONLINE.md              online protocol, launcher/server notes and reverse-engineering log
docs/MODS.md                mod loader, Asura/XCTD formats and modding feasibility notes
docs/MODS_TOOLKIT.md        pdcmod CLI reference and mod-making examples
run.cmd                     launches the Release build with --hid.mnk_mode=true
assets/                     game files extracted from your own ISO (gitignored, not shipped)
generated/                  codegen output (gitignored, rebuilt by the build)
out/build/win-amd64/        build output; Release\pdc_protour.exe is the playable build
                            (runtime data: Release\user\utility_drive = cache: drive,
                             Release\user\cache = shader/pipeline cache)
docs/screenshots/           before/after captures from the recomp
```

## Reproducing the investigation

- `rexglue codegen` regenerates `generated/default/` (187 source files, 0 validation errors).
- LLDB plus the Debug PDBs (`out/build/win-amd64/Debug`) were used to map the crash stack
  to `sub_824977A8`/`sub_8249F990` - the Debug preset writes `.pdb`s, the prebuilt Release
  binaries are stripped.
- The menu-driving and screen-capture scripts used during development were local helpers
  and are not part of the repository; the frames they produced from the running recomp are
  in `docs/screenshots/`.

## Legal

For personal use with the copy of the game you own. No game code or data is included in
this project; everything under `assets/` comes from your own ISO. ReXGlue and Xbox 360 are
trademarks of their respective owners; this is an independent educational project, not
affiliated with or endorsed by Microsoft, Rebellion, Redoubt or O-Games.

## AI usage

AI is being used solely to help recompile the game. Future mods involving textures, UI and other features will be 100% human.
