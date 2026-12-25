# PDC World Championship Darts: Pro Tour — ReXGlue recompilation

A native Windows x64 recompilation of **PDC World Championship Darts: Pro Tour**
(Xbox 360, Europe, Title ID `4F4707D1`, Media ID `2A15DAC3`, v0.0.0.3, 2010-10-06 —
Rebellion Developments / Redoubt, published by O-Games, Asura engine), built with the
[ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) v0.15.0.

The game's PowerPC code is statically recompiled to C++ and linked against ReXGlue's
Xbox 360 runtime (Xenia-derived kernel + Xenos GPU emulation). No emulator is involved at
run time.

**This repository contains no game data.** `assets/` is extracted from your own disc image
and is ignored by git.

![Gameplay, Release build](docs/screenshots/09-release-gameplay.png)

## Status

Working end to end from a cold start with keyboard input (Release build):

- boot logos, legal notice, title screen (`Press A to Start`)
- main menu → Exhibition → match setup (1 Player / 301 / 3 Legs / 3 Sets / Bolton, UK)
- character select (P1 + P2, Auto Set works) → pre-match VS / control-assist dialog
- match loading, tutorial card, stage MC intro, player walk-ons, arena shots
- gameplay view (dartboard + player) renders and plays at ~50–60 fps (vsync)

Two code-level fixes were needed to get here (both are in the project, see below):
a `setjmp`/`longjmp` pair for codegen, and the ROV render-target path for the lighting.

## The lighting issue (and why it is fixed here)

Your Xenia Canary observation — game runs, but lighting during gameplay is wrong — is the
same bug that Xenia's tracker records for this title
([xenia-project/game-compatibility#1980](https://github.com/xenia-project/game-compatibility/issues/1980):
`gpu-drawing-corrupt`, `tech-engine-asura`): characters' faces and the arena crowd are
rendered almost black while unlit surfaces (dartboard, backdrop, UI) look fine.

**It is not a bug in the game code, and the recomp does not "fix the game" — it runs the
same guest code against a more faithful GPU path.**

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

### Prior art for this exact fix

- Xenia Canary's compatibility tracker labels the whole Asura-engine family with
  **`requires_render_target_rov_fsi`** ("Title is improved by using render target path ROV
  (when using D3D12) or FSI (when using Vulkan)"):
  - PDC World Championship Darts (2009), canary #1237 — *"`render_target_path_d3d12 = "rov"`
    or `render_target_path_vulkan = "fsi"` to render the left side of the screen correctly
    during gameplay."* — same engine, previous game in the series.
  - Aliens vs Predator (2010), Sniper Elite V2, Sniper Elite 3, NeverDead (canary #484,
    #861, #486) — all Asura titles.
- Xenia Canary PR
  [#1072](https://github.com/xenia-canary/xenia-canary/pull/1072) ("Fetch integer texture
  scaling; gamma MSAA resolves") fixed excessive darkness / black screens in a long list
  of titles (Crysis 2, Sleeping Dogs, Sniper Elite 3, Rogue Warrior, Enemy Front…). The
  integer-fetch half is already in ReXGlue 0.15.0 (`texture_integer_scale_bits`).
- ReXGlue-based ports hit the same class of bug: e.g. *IronBrigadeRecomp* documents that
  the game only renders correctly with `render_target_path = "rov"` because its scene uses
  the 7e3 HDR format; *Perfect Dark Zero Recomp*'s FAQ documents the same `rtv` vs `rov`
  trade-off (accuracy vs speed).

The screenshots above are raw `PrintWindow` captures of the running recomp
(`docs/screenshots/`); the walk-on and gameplay views match the lighting of the official
console screenshots of the game.

Note: the wide arena shot (`02/03-arena-*.png`) is dark in the crowd on both paths — that
particular shot is lit that way; the fix shows in the walk-on and gameplay cameras.

## The other fix: CRT setjmp / longjmp

With only the stock manifest the game crashed 0.7 s after the title thread started:

```
C system  unhandled title read of 0x000001A4, guest address 0x000001A4, guest thread MainThread
C system      [9] pdc_protour.exe+0x00ad6837 (__imp__sub_824977A8)
```

The XEX's statically linked MSVC CRT uses `setjmp`/`longjmp` for non-local jumps. Without
help, the recompiled `longjmp` restores `r13–r31`, `f14–f31`, `v64–v127`, CR, LR and SP
from the jump buffer and then `blr`s — which in recompiled code is a plain C++ `return` to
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

Prereqs on this machine: LLVM/Clang 23 (`C:\Program Files\LLVM\bin`), CMake 4.4, Ninja,
and the ReXGlue SDK **v0.15.0 win-amd64** package unpacked into
`.tools/rexglue-sdk-0.15.0/win-amd64`. `CMakePresets.json` already points
`CMAKE_PREFIX_PATH` at that folder, so a clean configure works without extra arguments.

```powershell
$env:PATH = "C:\Program Files\LLVM\bin;C:\Users\joaof\AppData\Local\Microsoft\WinGet\Packages\Ninja-build.Ninja_Microsoft.Winget.Source_8wekyb3d8bbwe;$env:PATH"
cd C:\pdc-protour
cmake --preset win-amd64
cmake --build --preset win-amd64-release
```

Recompiling the XEX (`rexglue codegen`) runs automatically as part of the build whenever
the manifest, the XEX or `src/` changes. To run codegen by hand, put the SDK `bin` folder
on `PATH` first.

The game files (`assets/`, including `default.xex`) come from your ISO:

```powershell
# one-time extraction with extract-xiso
extract-xiso.exe -x -d C:\pdc-protour\assets "<your iso>"
```

## Run

```powershell
cd C:\pdc-protour
.\out\build\win-amd64\Release\pdc_protour.exe --title.game_root=assets
```

or just double-click / run `run.cmd`, which adds `--hid.mnk_mode=true` so the keyboard
drives the pad.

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

### Default keyboard controls (`--hid.mnk_mode=true`)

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

## The `cache:` (utility) drive

The Asura engine keeps converted copies of its `.asrBE` assets on `cache:`
(`cache:\$cache$\fonts.asrBE_<hash>`, `buttons.asrBE_<hash>`, `dir`, `spc`,
`StreamingSounds.asrB_<hash>`, …). The title links `cache:` to `\Device\cache0` through
its own `XMountUtilityDrive` code, but the SDK has no filesystem behind that device, so
without help every probe fails and the engine falls back to reading the disc files
unchanged (with two warning lines per asset in the log).

`PdcProtourApp::OnTitleLaunch` puts a writable host folder behind the device the title
expects — `{app.user_root}\utility_drive` mounted at `\Device\cache0` — and pre-creates
`$cache$` (the engine treats an existing cache root as a formatted drive). On first boot
the engine converts assets into that folder as they are used — about 47 MB just to reach
the title/menu, ~175 MB including one loaded match (fonts, menus, sounds, both players'
models and the venue) — and later runs read them from there. It is still the title's own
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
CMakePresets.json           win-amd64 / etc. presets; CMAKE_PREFIX_PATH → .tools SDK
src/main.cpp                PdcProtourApp: ROV/FSI lighting defaults + cache: drive mount
src/pdc_protour_hooks.cpp   hook file (empty for now)
run.cmd                     launches the Release build with --hid.mnk_mode=true
assets/                     game files extracted from your ISO (gitignored)
generated/                  codegen output (gitignored, rebuilt by the build)
out/build/win-amd64/        build output; Release\pdc_protour.exe is the playable build
                            (runtime data: Release\user\utility_drive = cache: drive,
                             Release\user\cache = shader/pipeline cache)
docs/screenshots/           captures from this machine
.tools/                     ReXGlue SDK zip + unpacked package, extract-xiso, test scripts,
                            run logs, capture scripts (dev artifacts, gitignored)
.ref/rexglue-sdk/           read-only source checkout of SDK v0.15.0 for reference (gitignored)
```

## Reproducing the investigation

- `rexglue codegen` regenerates `generated/default/` (187 source files, 0 validation errors).
- LLDB plus the Debug PDBs (`out/build/win-amd64/Debug`) were used to map the crash stack
  to `sub_824977A8`/`sub_8249F990` — the Debug preset writes `.pdb`s, the prebuilt Release
  binaries are stripped.
- The capture scripts under `.tools/` (`gamecap.ps1`, `nav.ps1`, `montage.ps1`, `drive.ps1`)
  drive the game through menus with keyboard injection and grab frames with
  `PrintWindow(..., PW_RENDERFULLCONTENT)`.

## Legal

For personal use with the copy of the game you own. No game code or data is included in
this project; everything under `assets/` comes from your own ISO. ReXGlue and Xbox 360 are
trademarks of their respective owners; this is an independent educational project, not
affiliated with or endorsed by Microsoft, Rebellion, Redoubt or O-Games.
