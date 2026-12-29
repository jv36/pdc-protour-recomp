# Asset and gameplay mods - research notes

**Status: modding foundation + toolkit are in place.** The game loads raw, uncompressed
Asura assets from stacked VFS overlay folders (`mods/`), the whole asset tree has been
unpacked and catalogued, and `tools/pdcmod.py` creates and edits mods (CLI + wizard; see
`docs/MODS_TOOLKIT.md`). Verified on the running game: text edits in the main menu,
swapping a character model between slots, replacing the dartboard in an arena (textures and
model/material swap), custom dartboard/arena/surround/scoreboard texture imports, a custom
set-break / match-end song driven by `mod.json`, a top-right TV-channel watermark overlay
during matches, and genuinely new playable roster characters (`characters.json` +
`Chars/<prefix>*` overlays: real roster entries with custom shirt texture and walkout PCM
WAV, usable offline and online). The built-in track ("Chase the Sun") is now a default game
feature: it plays during set breaks and when a match ends without requiring any mod, offline
and online. Gameplay/table mods (extra arenas) are understood and scoped below.

Everything here was derived from our own copy of the game (`default.xex` + assets). No game
files are committed or redistributed: `/assets/`, `/mods/`, `/.tools/`, `/.ref/` are ignored.

## Mod loader (implemented)

`src/main.cpp` stacks each enabled mod as a VFS overlay on the game partition
(`\Device\Harddisk0\Partition1`) after `title.Load()` and before guest code launches.

- Default mods root: `<game root>/../mods` (i.e. `<install dir>/mods` when the game is
  launched with `--title.game_root=assets`, or `<repo>/mods` in development).
  `PDC_MODS_DIR` overrides it.
- Each subfolder is one mod and mirrors the game data tree, e.g.
  `mods/my-text/Text/Menu/Menu_En.asrBE`. Folders starting with `.` or `_` are skipped.
- Optional `mods/active.txt`: one mod folder per line (`#` comments allowed), **first line
  wins** when several mods replace the same file. Without it, every subfolder is enabled in
  alphabetical order (also first wins).
- Mod files can be unpacked raw Asura containers. The title checks the XCTD magic
  (`0x0FF512ED`) while reading an asset and skips decompression when it is absent
  (`sub_823D0378`); all overlays below were tested as raw files.
- The engine's asset cache (`cache:\$cache$`, mapped to `user/utility_drive/$cache$`) keys
  entries by a content/path hash, so a changed overlay automatically produces a new cache
  entry. No cache clearing was needed between the tests.
- `PDC_DUMP_IMAGE=<file>` dumps the loaded 0x82000000-0x828E0000 XEX image (9,306,112 bytes)
  for offline table/string analysis. It is a diagnostic-only hook.
- A mod's `mod.json` can set `"set_break_song": "audio/setbreak.wav"` (written by
  `pdcmod song-setbreak`) to override the built-in set-break / match-end song. The loader
  resolves it relative to the first active mod that declares it and exports
  `PDC_SET_BREAK_SONG` before guest launch. An existing `PDC_SET_BREAK_SONG` environment
  variable wins (the old `PDC_180_SONG` env var and `"180_song"` manifest key are still
  accepted as aliases).
- Built-in set-break / match-end song: when no env or mod override is present, the game looks
  for `chasethesun.wav` next to the executable (bundled in the release's `payload\` and
  copied to the install root by the launcher), in `audio\`, or under the game/assets
  tree/current working directory. If found, it is used automatically with no `mods/` folder
  required. It plays once at each set break (stopped by the next set's first dart) and at
  match end through the final score screen (looping until leaving the results/menu
  transition). Log line on startup: `MOD SETBREAK: using built-in between-sets song -> ...`.
- New roster characters: the loader exports the active mod folders in priority order as
  `PDC_MOD_DIRS`; the runtime new-character hook reads `characters.json` from each active
  mod (and the mod's `Chars/`, `audio/` overlays are mounted by the normal VFS overlay).
  `characters.json` is written by `pdcmod character-add` / Mod Creator's **Characters** tab.
  Besides names/stats it stores appearance fields: `skin_asset` (stock tone `Skin_01..03`),
  `hair_asset` (`Hair_Male_00..16` / `Fem_Hair_01..15`), `eyeball_asset`
  (`Cust_Man_eyeball_01..04` / `Cust_Fem_eyeball_01..04`) and, when custom face/arms
  textures are present, `skin_head_texture`/`skin_arms_texture`. The runtime writes the
  appearance index fields into the custom-style `dplr` appearance (body `+0`, skin `+4`,
  shirt `+8`, branch `+12=0`, look bitfield `+16`: hair bits 23..27, eyeball bits 19..22).
  Stock shirt and skin keys are redirected to the character's `<prefix>_Shirt_01` /
  `<prefix>_Skin_01` archives (name lookup `sub_82329D58`, resource lookup `sub_8213DFF0`);
  embedded model names inside the copied shirt/skin archives are rewritten to the prefix
  name so the redirect resolves to the modded resource. Because several custom characters
  can share one stock shirt/skin variant, the toolkit also gives each copied shirt/skin
  archive a unique same-length directory token under `\characters\<token>\...`, rewrites the
  matching RSCF texture paths and `MARE` texture lookup keys (`hash31` of the path without
  `\graphics` and extension), and derives unique per-character material IDs in both the
  model payload and `MARE`. Without all three the renderer's texture/material cache serves
  one character's shirt/skin to others using the same stock variant. Older mods created
  before this fix can be migrated in place with
  `pdcmod character-refresh MOD [ID]` (or by re-saving in Mod Creator / re-running
  `character-add`), which preserves existing custom textures. Non-custom skin characters use
  their stock tone directly; custom skin archives take a free stock `(body, skin)` slot (3
  per body, non-custom characters reserve their exact tone first). Characters without a
  free slot log `no free skin slot ... custom skin texture skipped` and fall back to a
  stock tone.
- Extended walkouts: the player entrance is an environment cutscene (`Walkon_1` in
  `Envs/env_01..07.xbox360`). The runtime mounts a lazy read-only VFS provider *below* the
  mod overlays that decompresses each env on first open, extends `Walkon_1` by **+12 s per
  player** by default, moves its fade/end events to the new end, updates the `CUTS` event
  count, and inserts **6 extra camera-cut events** cycling through existing cutscene
  cameras (`Handcam`, `Crowdcam1`, `walkcam`, `Camera 0`, `Stagecam1`, `Flycam1`), then
  caches the patched archive in memory. `PDC_WALKOUT_EXTEND=<seconds>` changes the
  extension (`0` disables the patch, clamped to `0..30`). Because the provider is mounted
  before the mods, a mod that ships its own `Envs/env_XX.xbox360` still wins. Works for
  stock pros and custom characters; custom PCM walkout songs keep playing until the
  extended walk-in ends. Log lines: `mods: walkout cutscene extension enabled (+Ns per
  player)` and `mods: walkout cutscene extended in env_03.xbox360 (+12s, +6 camera cuts)`.
- Log line on startup: `mods: enabled '<name>' (<path>)` (plus
  `mods: set-break song from ...`, `MOD CHAR: N new character definition(s) loaded` with
  body/skin/hair/eyes/shirt/skin slot per character, ...).

All runtime overrides stay optional: with no `mods/` folder the game behaves like `main`.

## File formats and unpacking

`assets/` has 524 files (~1.5 GB); 490 are XCTD-compressed (`0x0FF512ED`), and 34 are
already raw/other formats (17 raw Asura resources, Bink FMVs, XEX, PIRS/system files, DDS).
Decompressed output is ~2.83 GB, and 505 files are Asura containers (all start with
`Asura   ` and parse cleanly to EOF).

### XCTD (`0x0FF512ED`, `XMemDecompressSegmentTD`)

16-byte big-endian header: magic, u16 version (1), u16 reserved, u32 crc/hash, u32 flags:

- `Segments = (flags >> 6) & 0xffff`
- `BitsPerSize = [20,32,0,0][(flags >> 22) & 3]`
- `CompressedBlockSize = 0x8000 << ((flags >> 4) & 3)` (the slot stride, usually 0x20000)
- `WindowSize = 1 << ((flags & 0xf) + 0xf)` (0x20000 in every file seen)

After the header is a packed table of `Segments` uncompressed segment sizes: 32-bit BE
directly when `BitsPerSize == 32`; otherwise 20-bit values packed into 32-bit words
(5 words per 8 segments; state machine from QuickBMS `unxmemlzx`). Note the 20-bit path is
unusual: a value landing at `bits == 0` yields the remaining 20 bits of the previous word
and clears the carry; a naïve C shift by 32 is UB and silently drops every 8th size.

Segment data starts at offset 16 + table size, and each segment lives in a fixed
`CompressedBlockSize` slot (segment 0 shares its slot with header+table; the last slot is
cut at EOF). Each segment is a sequence of chunks:

- 2-byte BE source length (or `0xFF` + u16 BE dest length + u16 BE source length)
- default dest length is 0x8000
- concatenating the chunk bodies gives one plain LZX stream (window from flags,
  `reset_interval = 0`); odd raw files with 0 segments (flags `0x22`, e.g.
  `Hair_Male_00.asrBE`, `GUIAudio.asrBE`) simply store the Asura payload after the
  16-byte header.

Our local `.tools/xctd.exe` (source `.tools/xctd.cpp` + libmspack `lzxd`) decodes all 490
files; `xbdecompress.exe`, QuickBMS and OpenAssetTools' XMem decompressor implement the
same Xbox format if you need a prebuilt tool. Unpacked assets live in `.tools/unpacked/`.

### Asura containers

- Outer file: `Asura   ` + chunks. Chunk header = 4-byte on-disk ID, u32 BE size
  (including header), u32 major, u32 minor. IDs appear byte-reversed on disk
  (`LFSR` = `RSFL`, `FCSR` = `RSCF`, `TXTH` = `HTXT`, ...). Body spans `size - 16` bytes.
- `RSFL`: u32 count; entries are NUL-terminated NUL-padded-to-4 names, then three **LE**
  u32s: offset, size, flags. The target file offset is `offset + rsfl_chunk_size`; it
  points at a run of whole chunks belonging to that resource.
- `RSCF`: kind, type, data size, aligned name, data. kind 0 = internal resource
  (e.g. type 10 = gameplay/object data), kind 2/3 = texture/sound; texture `.tga` names
  often contain raw `DDS ` payloads.
- `HTXT`: localized text table. `u32 count, dummy, byte_size`; entries are
  `{u32 id, u32 char_count, UTF-16BE chars, pad to 4}`; trailing key list has one
  NUL-terminated ASCII key per entry. `id = hash31(lowercase(key))` where backslashes
  become `/` and `h = h*31 + c` (the engine's general filename/key hash, `sub_82174648`).
  This lets you edit any localized string in `Text/Menu/Menu_*.asrBE` in place (same
  length is simplest; the table has no separate checksum).
- `ASTS` (`Sounds/*.asrBE`, `GmSnd.enBE`): u32 count; entries are `{AString4 name,
  u8 dummy, u32 BE size, u32 BE file offset}` (each string aligned to 4); followed by the
  raw WAV payloads. All streaming/foley/speech WAVs are Xbox XMA2 (`fmt` tag 0x0166,
  2 ch, 48 kHz, WAVE fmt + seek + data chunks).

### Asset areas relevant to the requested mods

- **Strings/UI**: `Text/Menu/Menu_{En,Fr,Ge,Sp,It,Du}.asrBE` (raw HTXT, already uncompressed
  on disc), `GUIMenu/Front_End.guiBE` (UI screens `UIMP`, 21.6 MB unpacked; names such as
  `FE_player_select*`, `FE_main_menu`, `FE_exhibitio*`), `main.guiBE`, `Hud.guiBE`, etc.
- **Characters**: `Chars/<name>.asrBE` (models/textures; ~18-84 MB) and
  `Chars/<name>_Walkin.asrBE` (walkout animation chunks, e.g. `HCAN`
  `PMR_WalkOn_Celebrate_01`). In-game custom bodies are `Cust_Man_00..05` /
  `Cust_Fem_00..01` (animation archive) with `_Shirt_01..17.asrBE` (torso mesh + outfit
  diffuse, e.g. 1024x1024 DXT5) and `_Skin_01..03.asrBE` (head/arms mesh + separate
  `*_head_*.tga` and `*_arms_*.tga` 1024x1024 DXT5 diffuses). Stock hair is
  `Hair_Male_00..16` (`00` empty/bald) / `Fem_Hair_01..15`, eyeballs
  `Cust_Man_eyeball_01..04` / `Cust_Fem_eyeball_01..04`; the custom appearance glasses table
  is empty. Shirt/skin archives carry the model name in four places (RSCF model resource +
  `HSKN`/`HMPT`/`HSBB`); `pdcmod` rewrites those in copied character archives. They also
  embed stock texture RSCF paths (`\graphics\characters\genericshirts\ae_shirt_01.tga`,
  `\graphics\characters\cust_man_05\...` etc.) and a `MARE` table with 32-bit texture keys
  (`hash31` of the path minus `\graphics` prefix and extension) and material IDs; copied
  archives are namespaced per character so the engine's texture/material caches do not
  collide between characters sharing a stock variant.
  PlayerSelect/Results portraits use `GUIMenu/Front_End.guiBE` (also embedded in
  `InGame.guiBE` and `loader.guiBE`) texture
  `\graphics\2010_menus\player_select\player_select_texture_nextgen.tga` (2048x1024 DXT1,
  8x4 grid of 256px cells). The 18 stock pros + 3 custom silhouettes occupy 21 cells; the
  portrait table at `0x8207b0c8` maps the `dplr` category byte (`+121`) to cell coordinates
  via `sub_8232E6C0`, and 9 blank cells are unused. `pdcmod character-portrait` puts new
  character headshots into those blank cells and the runtime hook on `sub_8232E6C0` returns
  the assigned cell UVs for new characters. The game
  builds paths from the XEX format strings `Chars\%s.%s`, `Chars\%s_Walkin.%s`,
  `Darts\%s.%s` (0x820f6818/24/38). `Darts/` holds 173 dart/board assets (`Phil_Taylor`,
  `Raymond_Van`, `Custom_Dart_01..30`, flights, shafts, `Board_Trainer`).
- **Roster tables** (in `default.xex`): a 26-pointer name array at `0x826a54d0`
  (0x826a54d0..0x826a5534): 18 playable pros + 8 custom slots (`Cust_Fem_00..01`,
  `Cust_Man_00..05`), sorted alphabetically: A_Hamilton, A_Lewis, C_LLoyd, C_Osborne,
  [customs], D_Priestley, G_Anderson, J_Klaasen, J_Wade, K_Painter, M_King, P_Manley,
  R_Baxter, R_Thornton, S_Whitlock, Taylor, Tjenkins, vanderbarn, W_Mardle.
  `sub_82324018` loops over these 26 entries to hash/match the requested character and
  load its model, walk-in animation, dart and related assets. Extra model/walk-in assets
  exist outside the playable table (e.g. `A_Jenkins`, `A_Tabern`), and `Russ_Bray` /
  `B_Spendley` are loaded explicitly for referee/MC roles.
  `Misc/Common.asrBE` is the raw-loaded profile/defaults database: `dplr` has 70 pro
  records (UTF-16 first/last/nickname + stats/attributes), `dtrn` has 7 tournament
  definitions (name/venue key hashes, rounds, prize values), plus `dchk`, `dcom`, `dcus`.
- **Arenas**: 8 `Envs/env_0*.xbox360` (50-69 MB unpacked) + `Frontend.xbox360`. The XEX has
  an 8-entry path table at `0x826a53b0`: `[env_03, env_07, env_02, env_06, env_05, env_01,
  env_04, env_08]`, indexed by a world/venue byte (`sub_82361ba0`, `sub_823530f0`,
  `sub_8236b200`). Default Exhibition currently loads `Envs/env_03.xbox360` (verified
  from the cache log). Each env is a normal Asura archive with embedded textures driven
  by RSCF names and level chunks (`VETC`/`CATC`/`RTTC`/`ITNE`/... reversed IDs);
  `GUIMenu/loadenv1..8.guiBE` are the matching loading screens.
- **Dartboard**: every arena embeds `\graphics\board\board_eclipse_prolg.tga` (DDS
  2048x2048 DXT5, 5,592,560 bytes), `_nrm.tga`, `_rel.tga` (XPR2, 2,820,108 bytes each) and
  the board model bundle: `MTRL` (60 B), `HSKN` (skin/skeleton), `HSBB` (bounds), RSCF
  `Board_Pro` kind-0/type-10 payload (182,350 B) plus the board's 288-byte material entry
  inside the arena's `MARE` table (entry key `0x3360ddd8` = u32 at offset 16 of the model
  payload; entry fields reference texture keys `\board\board_eclipse_prolg`,
  `\board\board_eclipse_prolg_nrm`, `\board\board_eclipse_prolg_rel`). `Frontend.xbox360`
  uses `board_eclipse_frontend.tga` + `Board_Pro_frontend`. `Darts/Board_Trainer.asrBE`
  holds a self-contained trainer board asset (`board_eclipse_trainer_pro{,_nrm,_rfl}.tga` +
  `MTRL`/`HSKN`/`HSBB`/RSCF `Board_Trainer`/MARE/Material Response Texture/XPR, loaded when
  the venue mode selects the trainer/party board via `Darts\Board_Trainer.asrBE` at
  0x820f6874). Swapping `Board_Pro` to the trainer model requires keeping the arena resource
  name `Board_Pro`, copying the trainer material entry into the arena `MARE` and swapping
  the board texture resources to the trainer names/payloads. Note the board diffuse
  `board_eclipse_prolg.tga` is DXT5 with the face colors in RGB while alpha holds the
  wire/rim/number mask (mostly 0 over the face). Normal image viewers therefore show only
  the rim; use `texture-get --opaque` / the Textures tab "Opaque RGB guide" option to edit
  the full RGB face, then import with `texture-set --keep-alpha` ("Keep original alpha
  mask") so the original alpha blocks are copied back onto the new texture.
- **Arena textures**: the 8 env files carry their own walls/backdrop/stage textures as RSCF
  kind-2 resources, most as DDS DXT1/DXT5 (`t=0` with mipmaps or `t=32` single level), e.g.
  in `Envs/Env_03.xbox360` (default Exhibition): `gr_env_03_stage_01..03.tga` (stage
  backdrop), `ae_rileybannerandlogos.tga` (banner/logo panels), `gr_env_03_wall_01..04.tga`
  (arena walls), `gr_env_03_entrance_02.tga`, `gr_env_03_stageside_01.tga`,
  `gr_env_03_sign_01.tga`, and `\graphics\environments\env_02\gr_env_02_dartsurround_01.tga`
  (1024x1024 DXT1, the red surround/background behind the dartboard). Texture edits work
  by replacing a same-size DDS payload in place; custom imports must keep the exact
  dimensions, fourcc and mip count/size. Normal/illumination/reflection maps stored as
  `XPR2` are not freely editable yet.
- **Scoreboard**:
  - On-screen match HUD: `GUIMenu/Hud.guiBE` RSCF `\graphics\menus\hud\scorebar_texture.tga`
    (256x256 DXT5, 65,664 B) is the scoreboard sprite sheet used by the
    `Scoreboard_Standard` UIMP screen (together with `bars_and_frames.dds`); replacing its
    texture restyles panels/bars while the names, scores, "Sets/Legs" headers and digits are
    text drawn by the UI. Overlay shapes/positions/labels are in the `UIMP`/`UIAN` UI
    scripts.
  - In-arena physical scoreboard: each env also has RSCF model `Scoreboard` (6,948 B),
    `Digit_Large`/`Digit_Small`, `\graphics\environments\env_02\ae_scores.tga` (512x128
    DXT5) and `\graphics\environments\env_01\jg_score_01.tga` (256x512 DXT5 scoresheet).
    These can be overlaid through the same env texture format, though they are not visible
    in the default Exhibition gameplay camera.
- **TV-channel watermark**: a mod manifest `"tv_logo": "logo.png"` (or `PDC_TV_LOGO`) is
  drawn by a host-side click-through layered window over the top-right of the game while a
  match is active (walk-in lifecycle events start it, dynamic-music reset hides it, and it
  stays hidden in the frontend/unfocused). It is independent of guest HUD assets (works
  offline/online; borderless/windowed verified, exclusive fullscreen not tested).
- **Audio**:
  - `Sounds/StreamingSounds.asrBE` (raw, 41.3 MB) is one `ASTS` chunk with 38 streams:
    23 pro walk-in tracks (`Walkin_<Pro>_<bpm>.wav`, including some pros outside the
    playable roster), 8 custom walk-in slots (`Walkin_Custom01..08_*.wav`),
    `WalkinMusic.wav`, and 6 title/UI/stats/ambience/crowd helpers.
  - `Sounds/GmSnd.asrBE` (4 MB unpacked) has 87 embedded XMA2 SFX RSCF chunks
    (crowd reactions, dart impacts, party popups, win/lose jingles, UI, heartbeat) and
    the sound-event scripts: `SDMX` (7 mix snapshots: Master/Crowd/Commentary/Walkin/
    Music/...), `DYMC` (dynamic music: track names + file paths + DMT ids, including all
    `DMT_Walkin_*` mappings used per character and `DMT_Walkin_Stop`), `SDSM`, `SDEV`,
    and `DLEV` (3058 dialogue events).
  - `Sounds/GmSnd.enBE` (171 MB raw) has speaker/line metadata (`DLET`/`DLLT`/`DLLN`) and
    an `ASTS` bank with 4320 XMA2 speech clips (commentary/referee/MC, including 10 files
    with `180` in their names, e.g. `bs_s_180.wav`, `rb_s_180.wav`, `TE_180_*.wav`).
  - No shipped music track exists for 180s or set breaks; 180 is commentary + crowd
    reactions only. The dynamic-music trace (`DMT_*` triggers) shows `DMT_Walkin_<pro>`
    and `DMT_Walkin_Stop` at match start, then no music event across set breaks (only the
    walk-off/return cutscene, crowd/commentary and SFX).
- **FMVs**: `FMV/*.bik` are Bink 1 videos; boot logos are `OG_logo`, `PDC_logo`, `redoubt`
  (already skipped when `PDC_SKIP_INTRO` is set). Replacing `.bik` files is a straightforward
  asset swap if you have a Bink encoder; the engine only needs the filename.
- **Misc**: `Graphics/Beams.asrBE`, `Graphics/buttons.asrBE`, `Fonts/Fonts.asrBE`.

## Verified proofs of concept (raw asset overlays)

All tests used release build + `PDC_SKIP_INTRO=1` and raw files in a mod overlay.

1. **Text**: replacing `Text/Menu/Menu_En.asrBE` with the unpacked raw file and changing
   `Exhibition` -> `MODTESTING` makes the main menu label show `MODTESTING` (screenshot
   `.tools/playmodtest2/cap_020,0s.png`). Default `mods/` discovery was re-verified with
   `mods/demo-text/Text/Menu/Menu_En.asrBE`.
2. **Character slot swap**: placing C_LLoyd's unpacked `C_LLoyd.asrBE` at
   `mods/.../Chars/Taylor.asrBE` loads in match without errors: Taylor's slot renders the
   C_LLoyd model/walkout (scoreboard still says Taylor) - `.tools/modchar/g_059,1s.png`.
   The loader resolves character assets by file path and does not require matching
   internal model names.
3. **Dartboard swap**: copying the three `Board_Trainer` texture payloads (same byte sizes)
   over `board_eclipse_prolg{,_nrm,_rel}.tga` inside `Envs/env_03.xbox360` and overlaying
   the raw env file changes the in-arena board to the practice/trainer look
   (`.tools/modboard3/g_057,1s.png`; baseline `.tools/modchar/g_059,1s.png`).
4. **Set-break / match-end song (built-in feature)**: `pdc_protour_hooks.cpp` contains a
   host-side music player with a built-in default track (`chasethesun.wav`, shipped next to
   the game executable in the release payload). `PDC_SET_BREAK_SONG=<pcm wav>` (or
   `mod.json`'s `"set_break_song"` via `pdcmod song-setbreak`) overrides the built-in track.
   Any 8/16-bit PCM or 32-bit float WAV (resampled to 48 kHz stereo) is mixed into the
   title's own audio frames in a `__imp__XAudioSubmitRenderDriverFrame` hook.
   - **Set breaks:** the set/match evaluator (`sub_82379E08`) notices when a player's set
     count increases; if the match is not over, the song starts from the beginning for the
     break. It stops when the next set's first dart is scored (`sub_82382AD0`), when it
     reaches EOF, or on a dynamic-music reset (`sub_8224C960`).
   - **Match end:** when the same evaluator sees the match-over flag (`0x82853241`) set (a
     second watch on the alternate match-over path `sub_82329908` covers party/other game
     modes), the song starts from the beginning with `(match end)` instead of being
     suppressed. On the results-screen music setup (`sub_8235D750`), the dynamic-music
     reset is allowed to run but does not stop our song, and the game's own results track
     (`PDCDarts_Stats`, hash `0x33A8ED25`, started through `sub_8224CA18`) is skipped while
     the match-end song is active. The song loops on the Final Score screen until the player
     leaves (music reset outside the results transition) or starts a new match.
   Verified via `mod.json` and in an online match (set break) and offline (match end):
   log shows `MOD SETBREAK: loaded ...`, `playing ... (set break)` / `playing ... (match end)`,
   `keeping match-end song across results music transition`,
   `skipping results music while match-end song plays`, and `stopped after N frames (...)`
   when leaving results or starting the next set. The same hooks run on both clients in
   online matches, so both sides play the track. This bypasses XMA2 entirely for custom
   music; `PDC_ONLINE_TEST_PLAY=host0sets` shortens an automated match to two single-leg sets
   and `host0fast` to one set for testing.
5. **Dartboard textures & model**: `pdcmod texture-set` imported a custom 2048x2048 DXT5
   diffuse (`board_eclipse_prolg.tga`, purple face + yellow "PDC MOD" text) and it rendered
   in match (`.tools/custom_run/screen_game1.png`, `.tools/showcase_run/screen_game1.png`).
   `pdcmod dartboard-model 3 --source trainer` swaps the arena `Board_Pro` RSCF payload
   (keeping the `Board_Pro` resource name), the 288-byte `MARE` material entry, and the
   three board texture resources to the trainer asset; verified in match
   (`.tools/model7_sheet.png`: brighter trainer material/textures, no invalid-fetch
   warnings). Generic board texture swap between arenas/trainer was already verified in
   proof 3.
6. **Arena textures**: `texture-set` on `gr_env_03_stage_01.tga` (blue/black "ARENA MOD"
   checker), `ae_rileybannerandlogos.tga` ("RILEYS"), `gr_env_03_wall_01..04.tga`,
   `gr_env_03_entrance_02.tga`, and `gr_env_02_dartsurround_01.tga` (green/yellow
   "SURROUND MOD" checker behind the board) all rendered in match/arena views
   (`.tools/arena_score_run/` and `.tools/showcase_run/` screenshots). DDS DXT1 and DXT5
   imports both work; encoding is done by pure-Python `pdc_toolkit/texture.py`.
7. **Scoreboard HUD texture**: replacing `Hud.guiBE`'s `scorebar_texture.tga` with an
   orange/blue "SCORE MOD" checker changed the in-match bottom-right scoreboard panels
   (`.tools/custom_run/screen_game1.png`, `.tools/showcase_run/screen_game1.png`); names,
   points and headers still render as text on top. The arena `Scoreboard` model and
   `ae_scores.tga` / `jg_score_01.tga` resources use the same env texture path but are off
   the default gameplay camera.
8. **TV-channel watermark**: `pdcmod tv-logo` + `mod.json` `"tv_logo"` showed a transparent
   red "PDC LIVE / TV CHANNEL LOGO" badge at top-right in walk-on and gameplay screenshots
   (`.tools/showcase_run/screen_game1.png`), hidden on the main menu
   (`.tools/showcase_run/screen_menu.png`); logs `mods: tv logo from '...' -> ...`,
   `MOD TVLOGO: loaded ...`, `MOD TVLOGO: showing top-right watermark during matches`.
   Implemented in `src/main.cpp` (manifest -> `PDC_TV_LOGO`) and
   `src/pdc_protour_hooks.cpp` (GDI+ + layered window; `sub_82327F38` lifecycle /
   `sub_82382AD0` / `sub_82379E08` activate, `sub_8224C960` hides).

## What is feasible for the roadmap

| Goal | Asset-only | Notes / next step |
|---|---|---|
| Text / menu labels / dialogue text | Yes | Edit raw HTXT (keys hashed with `hash31`); keys and English text parsed (`Menu_En`: 1234 entries). |
| Reskin/replace a character (model, textures, walk-in, darts, song) | Yes | Override `Chars/<slot>.asrBE`, `<slot>_Walkin.asrBE`, `Darts/<dart>.asrBE`, `Misc/Common.asrBE` name text, `Text/Menu` and DYMC/stream entries. Verified slot swap. |
| Add a brand-new playable character | Yes (runtime roster hook + mod) | `pdcmod character-add MOD ID --first ... --last ... [--body ...] [--skin 01..03] [--hair ...] [--eyeball 01..04] [--face-texture IMAGE] [--arms-texture IMAGE] [--shirt-texture IMAGE] [--walkout WAV]` (or Mod Creator **Characters** tab) appends cloned `dplr` entries to the runtime roster before the 8 save custom slots, so they show in PlayerSelect and the online Personal Settings character list like default pros. Each uses one of the 8 in-game custom body models (`Cust_Man_00..05`, `Cust_Fem_00..01`), stock skin tone/hair/eyeball assets, a stock shirt variant as mesh base and a unique 11-char prefix with `<prefix>.asrBE`, `<prefix>_Walkin.asrBE`, `<prefix>_Shirt_01.asrBE` and optionally `<prefix>_Skin_01.asrBE`. Copied shirt/skin archives get per-character texture namespaces, `MARE` lookup keys and material IDs, so multiple custom characters using the same stock shirt/skin variant each render their own (custom) textures; older mods can be migrated with `pdcmod character-refresh MOD [ID]` (or re-saving in Mod Creator / `character-add`). Head/face and arms diffuses, shirt diffuse and walkout WAV are replaceable; model geometry is not editable (body/head/arms/shirt meshes are stock copies). **Player-select portraits:** `pdcmod character-portrait MOD ID [IMAGE]` (or the Mod Creator portrait section; auto-updates on save/texture import) embeds a generated headshot/custom image into blank PlayerSelect atlas cells and the runtime redirects the portrait UVs, so the big card and character squares show the character's face (up to 9 portrait characters per mod). **Shirt designer:** the Mod Creator has an embedded 1024x1024 shirt texture editor (base tint/colorize/replace, checker/stripes, rectangles/rounded/ellipse/triangle shapes, text, logo images, drag/resize/rotate/opacity, layers) with live character preview/import. Online: both players need the same character mod installed. Verified offline (including custom body appearance/skin textures/hair/eyeballs, portraits, designed shirts and two custom characters on the same stock shirt) and online (roster, shirt, walkout). |
| New arena | Asset swap easy; extra slot needs hooks | All 8 env files share the same structure; override `Envs/env_XX.xbox360` + `loadenvX.guiBE` + venue text to replace an arena. New arena index needs patching the env path table at `0x826a53b0` (same-length/new filenames can live in mod overlay) and venue/tournament tables/UI; `Common.asrBE` `dtrn` defines the 7 tournaments. |
| Updated dartboard | Yes | Replace the diffuse DDS (`board_eclipse_prolg.tga`) with a custom PNG/DDS; swap the three board textures between arenas/trainer; `dartboard-model` swaps the `Board_Pro` payload + `MARE` material entry + trainer textures. Bump/lighting maps stored as `XPR2` are not freely editable. Verified. |
| Arena backdrop / dartboard surround textures | Yes | Replace same-size DDS DXT1/DXT5 RSCF textures inside `Envs/Env_XX.xbox360` (stage, walls, banners, `env_02/gr_env_02_dartsurround_01.tga`, etc.) via `texture-set`. Verified. |
| Scoreboard | Yes (HUD texture) | `GUIMenu/Hud.guiBE` `scorebar_texture.tga` restyles the match HUD panels; names/values are text/UI scripts (`UIMP`/`UIAN`) and not changed by texture edits. Arena `Scoreboard` model and `ae_scores.tga`/`jg_score_01.tga` can be overlaid the same way. Verified HUD texture. |
| TV channel logo (top-right, matches) | Yes (host overlay) | Mod manifest `"tv_logo"` / `PDC_TV_LOGO` draws a PNG/JPG/BMP watermark in a click-through layered window during matches/walk-ons (hidden in menus); works offline and online, borderless/windowed. Verified. |
| New walkout songs | Yes (per new character, PCM) | For existing pros, `StreamingSounds.asrBE` ASTS entry + `GmSnd.asrBE` DYMC mapping are editable and swapping an existing XMA2 track works; truly new XMA2 audio needs an Xbox encoder. New roster characters can instead use `pdcmod character-song MOD ID file.wav` (PCM/float WAV, resampled to 48 kHz stereo) mixed host-side during their walk-in; the default walk-in track is suppressed on that client. `sub_82342228` (DMT selection) is hooked and the walk-in lifecycle (`sub_82327F38`) stops the track when the walkout ends. **Longer walkouts / more shots:** the runtime patches `Walkon_1` in `Envs/env_01..07.xbox360` to add +12 s per player and 6 extra camera cuts by default (existing cutscene cameras; `PDC_WALKOUT_EXTEND` seconds overrides, `0` disables; a mod-shipped env asset takes precedence). Verified offline with custom characters and stock pros; custom WAVs keep playing through the extension. |
| Set-break / match-end song | Built-in | Built-in default track ("Chase the Sun", `chasethesun.wav` next to the exe/payload) with no mod needed; a mod/env can still override it. Hooks: the set/match evaluator (`sub_82379E08`) detects a won set while the match continues and detects the match-over flag for the match-end play; `sub_82329908` watches the alternate match-over path for party/other modes. `XAudioSubmitRenderDriverFrame` mixes a host-side PCM WAV (48 kHz stereo) into the 6-channel float output frame. Between sets, the next set's first scored dart (`sub_82382AD0`) stops it. At match end it plays from the winning dart through the Final Score screen, keeps playing across the results-music transition (`sub_8235D750`) while skipping the game's `PDCDarts_Stats` track (`sub_8224CA18` id hash `0x33A8ED25`), and loops until leaving the results/menu transition (music reset `sub_8224C960`). Works offline and in online matches. Verified offline match-end, including leaving results via Continue. See proof of concept 4. |
| New gameplay features | Hooks | `src/pdc_protour_hooks.cpp` already has the rex detour/hook pattern and game-state globals (skip intro, online flow, scoring, match tick). |

### Caveats / open questions

- Mod files are raw Asura assets, so env/character mods are large on disk (e.g. raw
  `env_03.xbox360` is 58.9 MB vs 20.9 MB compressed). Recompressing XCTD would need an
  encoder (not required by the title, only for distribution size).
- Native UI uses localized key hashes (not strings) in GUI scripts; changing labels through
  `Text/Menu` HTXT is reliable. Adding new UI rows/pages requires editing `UIMP`/UI resources
  or hooking the list builders.
- The cache directory accumulates content-hashed copies after repeated mod edits; safe to
  delete between runs.
- Current VFS overlay runs before `title.Launch()` but after `title.Load()`; XEX image data
  (roster/env tables) is not in the assets tree, so table edits require runtime writes in
  hooks (`WriteBe32` helpers already exist in `pdc_protour_hooks.cpp`) or a mod manifest
  consumed by new hooks.
- Texture edits: DDS DXT1/DXT5 payloads are editable/importable at the exact same dimensions,
  fourcc and mip count/size; `XPR2` textures (board normal/reflection, many normal maps) can
  only be copied from existing resources, not authored yet. The pure-Python DXT encoder is
  slow on 2048x2048 diffuse maps (~1-2 minutes for the 12-mip board); importing a
  pre-encoded DDS is instant. Arena/character material changes use the same resource system.
- Dartboard model: swapping to the existing trainer board works by replacing the `Board_Pro`
  RSCF payload (name preserved), its `MARE` material entry and the three board texture
  resources. Importing arbitrary custom 3D meshes would need a converter for the Asura
  model/skin/MARE format (not implemented); the trainer swap is the verified model change.
- TV watermark is a separate topmost click-through window owned by the game process, not
  guest-rendered HUD; it was verified in borderless fullscreen and shows in desktop/screen
  captures (PrintWindow of the game window alone skips layered windows). Exclusive fullscreen
  was not tested and may hide it. It is client-side only (not synced online).
- New roster characters are injected as ordinary `dplr` entries (`+121` category `100+k`) so
  the existing PlayerSelect/online character-list filters include them next to the pros.
  Their body/walk-in/shirt (and optional skin) archives are copies of the game's in-game
  custom body assets written into the mod by the toolkit (no game data is redistributed by
  the project itself), with embedded model names rewritten to `<prefix>_Shirt_01` /
  `<prefix>_Skin_01`, per-character texture path namespaces / `MARE` lookup keys / material
  IDs (so custom characters sharing a stock shirt or skin variant render their own
  textures; old mods migrate via `character-refresh`), optional custom shirt/face/arms
  diffuses and a host-mixed PCM walkout song. Appearance editing means choosing one of the
  8 stock body meshes plus skin tone,
  stock hair style, stock eyeball asset and painting the face/head, arms and shirt diffuse
  textures; arbitrary vertex/geometry sculpting or new face/body meshes are **not**
  supported (the Asura RSCF model v3 format used here has no public converter yet — see the
  Xentax Asura RSCF model notes/Asura.bt reference in `.tools`), and XPR2 normal/specular
  maps are read-only. Glasses are not available for custom appearances. The stock
  appearance tables hold only 3 skin tones per body, so custom-skin archives use those
  lookup slots: at most 3 custom-skinned new characters per body can have custom face/arms
  textures at once (other characters/saved custom slots may occupy tones; extras fall back
  to stock with a warning). Portraits patch 9 blank 256x256 cells in the shared PlayerSelect
  atlas and make the mod overlays for `GUIMenu/Front_End.guiBE`, `InGame.guiBE` and
  `loader.guiBE` (~29 MB raw, compresses in mod zips); at most 9 new characters per mod can
  have a portrait, and multiple mods that both patch the atlas conflict (highest-priority
  mod's atlas wins), so keep portrait characters in one mod. Auto portrait generation and
  live preview need `numpy` (custom portrait images do not). The embedded shirt designer
  edits a flattened 1024x1024 diffuse with layers held while the panel is open (no project
  file/layer persistence across close/reopen; use Reset base image to undo base color
  edits). For online matches both computers must have the same character
  mod installed (roster order, appearance, portraits and archive keys must match); the
  launcher's Mods tab packs/installs it like any mod. Texture PNGs must match the base
  diffuse size (e.g. 1024x1024 for shirt/head/arms).

## Mod creator toolkit

Use `tools/pdcmod.py` to build the folder layout above without hand-editing binaries:

```powershell
python tools\pdcmod.py new my-mod
python tools\pdcmod.py text-set my-mod S_EXHIBITION "Tournament Mode"
python tools\pdcmod.py character-swap my-mod Taylor C_LLoyd
python tools\pdcmod.py character-add my-mod nova --first Nova --last Storm --body Cust_Man_00 --shirt 05 --shirt-texture shirt.png --walkout walkout.wav
python tools\pdcmod.py character-add my-mod littler --first Luke --last Littler --body Cust_Man_02 --skin 02 --hair 11 --eyeball 02 --face-texture face.png --arms-texture arms.png --shirt-texture shirt.png --walkout walkout.wav
python tools\pdcmod.py character-preview my-mod littler_preview.png --id littler --view full --angle -22
python tools\pdcmod.py character-portrait my-mod littler
python tools\pdcmod.py character-shirt-template shirt_base.png --body Cust_Man_02 --shirt 05
python tools\pdcmod.py dartboard-swap my-mod 3 --source trainer
python tools\pdcmod.py dartboard-model my-mod 3 --source trainer
python tools\pdcmod.py texture-set my-mod Envs/Env_03.xbox360 \graphics\board\board_eclipse_prolg.tga board.png
python tools\pdcmod.py texture-set my-mod GUIMenu/Hud.guiBE \graphics\menus\hud\scorebar_texture.tga scorebar.png
python tools\pdcmod.py tv-logo my-mod logo.png
python tools\pdcmod.py song-setbreak my-mod setbreak.wav
```

It includes a pure-Python XCTD/LZX unpacker (cached in `mods/.cache/`), text/ASTS/RSCF/
texture editors, mod zip pack/install and an interactive `wizard`; `launcher/PDCModCreator`
is a launcher-styled WPF UI over the same toolkit (including a **Textures** tab to browse
and export existing textures as PNG editing guides, import replacements, swap the dartboard
model/material and set the TV logo, and a **Characters** tab to add/edit new roster
characters with body/skin/hair/eyeball choices, a live 3D **software preview** pane (full
body or head close-up, rotate slider/buttons, updates as options or pending texture files
change), a **Player-select portrait** section (auto-generated headshot or custom image),
an embedded **Shirt designer** (base color tint/colorize/replace, checker/stripes, shapes,
text, logo images, drag/resize/rotate, layers with live preview), import/export face/head,
arms and shirt textures and set walkout songs). The same preview is available from the CLI
as `pdcmod character-preview` (needs `numpy`; approximate lighting, opaque hair, no XPR2
normal maps). Full command reference and limits: `docs/MODS_TOOLKIT.md`.

## Local tooling (gitignored)

- `.tools/xctd.cpp` / `.tools/xctd.exe` - XCTD -> raw Asura decoder (`xctd in out 1`).
- `.tools/unpack_assets.py` + `.tools/unpacked/` - decompressed mirror of `assets/`
  (505 Asura containers, `.tools/unpacked_manifest.json`).
- `.tools/parse_asts.py`, `.tools/parse_hxtx.py`, `.tools/parse_gmsnd.py`,
  `.tools/make_board_mod.py` - format probes and the dartboard-overlay builder.
- `.tools/probe_arena_assets.py`, `.tools/asura_edit.py`, `.tools/dxt5_np.py`,
  `.tools/contact_sheet.py`, `.tools/seq_cap_screen.ps1` - asset/texture probes, resizable
  Asura edits and desktop screen capture for the watermark tests.
- `.tools/image.bin` from `PDC_DUMP_IMAGE` plus pointer/table scans in `.tools/*.py`.
- Rebuild: `cmake --build --preset win-amd64-release` with LLVM, CMake/Ninja and
  `.tools/rexglue-sdk-0.15.0/win-amd64/bin` on `PATH`.
