# Online / Xbox LIVE — research notes (branch `online`)

## Implemented improvements (branch `online-party-tournament`)

- **Real leaderboards**: `src/pdc_protour_hooks.cpp` tracks per-match darts, points, legs and
  legs-won-against-throw from the live match scoring/leg-win hooks and submits them with
  `submit_result`. The title's leaderboard stats wrappers (`sub_823BCF70` start and
  `sub_823BD730` enumerate) are intercepted and fed server rows in the Xam
  `X_USER_STATS_READ_RESULTS` layout (48-byte rows, 24-byte columns, contiguous row array);
  the game's Leaderboards menu now shows real players and stats. Server columns:
  `wins/losses/legs_won/legs_played/darts/points/lwat/three_dart_avg`.
- **Online party games / custom rules**: the **in-game Online Hub** (Online Play → *Party Games
  and Tournaments*) lets the player pick any game type (ids 1..18), host a party game
  (`Host Party Game`) or join the next open lobby (`Find Party Game`). The host sends
  mode/sets/legs with `open_lobby`; `find_lobby` returns the matched lobby's rules and the
  runtime applies them to both peers at match initialization (`sub_82379228` / `sub_823794A0`
  override the active match config and globals). This runs the normal online 1v1 transport with
  a party game's rules/HUD. The launcher no longer needs party/tournament mode selectors.
- **Online tournaments (Play It Your Way)**: `server/pdc_server.py` maintains 2–8 player
  single-elimination brackets with fixed game type/sets/legs. The in-game Tournaments tab
  creates/joins/lists open tournaments, starts the bracket, shows the pairings/bracket and
  whether you are HOME (launch the match) or AWAY (find the reserved match). Tournament lobbies
  are reserved for their paired opponent, carry the tournament rules, and `submit_result` (with
  the lobby id) advances the winner automatically; the champion's account gets
  `tournaments_won`. The hub is drawn as a host-side ImGui overlay (`src/online_ui.cpp`) with
  mouse, keyboard and controller navigation; title input is suppressed while it is open.
- **Main-menu Quit Game / accurate menu wording without shipping game data**: at launch
  `src/main.cpp` reads the user's own `Text/Menu/Menu_En.asrBE` and `GUIMenu/Front_End.guiBE`
  (decompressing XCTD/LZX if needed) and generates temporary VFS overlays. The HText overlay
  updates wording that implied unavailable Xbox LIVE invite/party features and labels the
  server leaderboards; `src/gui_patch.cpp` adds a native **Quit Game** row (with focus chain and
  bottom info text) to `FE_main_menu`. Selecting it shuts the game down cleanly.
- **`server/pdc_server.py`** remains stdlib-only and migrates existing SQLite DBs in place;
  `server/selftest.py` covers stats, leaderboards and a full 2-player tournament.

---

*The notes below are the original research log that led to the online implementation.*


**Status: the online 1v1 flow works end-to-end — discover/join, lobby, full match (legs →
sets → Final Score → stats upload → session end), rematch loop. Two instances on one PC or on
the same LAN (UDP discovery + auto LAN IP, cross-IP verified) play; player profile (name,
persistent XUID, W/L record) and join-by-IP (`PDC_ONLINE_HOST`) are in. Relay/rendezvous
server + launcher to come.** `main` is untouched and remains the known-good offline build.

## Two-window lobby (latest)

With `PDC_ONLINE_EXPERIMENT=1`, the online layer is now understood well enough to run two
instances side by side (`.tools/two_instances.ps1`):

- **Peer protocol is the title's own, over TCP port 27010.** It is *not* XNK/Winsock peer
  transport. When a session is created/joined, the title opens a TCP listener on
  `0.0.0.0:27010`, calls `XNetQosListen`, reads its own address via `XNetGetTitleXnAddr`
  (SDK returns `127.0.0.1`) and **connects to itself** (`XSessionCreate` → `sub_8220DD50` →
  `sub_8220F918` → `connect(ip, 27010)`), sending a framed stream:
  `{u16 type, u16 size_be, u32 checksum}` + payload. First message is type `0xF000` with a
  236-byte payload `[u32 5][232-byte player descriptor]` (XUID, XNADDR, gamertag, ...). The
  receiver parses it (`sub_8220F488`) and dispatches the "player joined" event (`0xE8` =
  payload size - 4) to `sub_82215460`, which adds the player to the selected game (`gsel`)
  via `sub_822194B0` → `sub_822BD190` → `XSessionJoinLocal` (`0xB0012`, xuid array null) or
  `XSessionJoinRemote` (`0xB0012` with xuid array).
- **Search result → join**: a `XSessionSearchEx` result's host `XNADDR` is converted to
  `ip:27010` (`sub_822BCF48` → `XNetXnAddrToInAddr`-like helper), and the joiner's
  `sub_822160E0` calls `sub_8220DD50` to connect and send its own `0xF000` descriptor. When
  the host's server accepts and its reply reaches the joiner, the joiner's dialog object
  (`uobj`) advances `[uobj+48]` 1→2→4, `uflag` (`0x826BC1FC`) becomes 1, the connect gate
  passes (`state 5 → state 6`), `XSessionJoinRemote` adds the host and the joiner enters
  `state 2` (lobby).
- **Session directory** (`PDC_ONLINE_DIR`, default `%TEMP%\pdc_protour_live\host.txt`): a host
  `XSessionCreate` (flags bit 0 = host) gets a synthetic 60-byte `XSESSION_INFO` (XNKID,
  loopback XNADDR, XNKEY) filled by the hook and written to `host.txt`; `XSessionSearchEx`
  returns it as the search result (falling back to the old `PDC_ONLINE_SEARCH=fake` result
  only when nobody is hosting). `XSessionDelete` removes it.
- **Identity per instance**: `PDC_ONLINE_XUID` (hex) and `PDC_ONLINE_NAME` feed
  `XamUserGetXUID` / `XamUserGetGamerTag` / `XamUserGetName` / `XamUserGetSigninInfo`, so the
  two windows are *Host* and *Guest* instead of the same player. The title builds its 232-byte
  player descriptor in `sub_82212070` + `sub_8221A708` (XUID, XNADDR from
  `XNetGetTitleXnAddr`, NAT type via `0x58006`, gamertag from `sub_823BD058`/global string).
  `XamUserGetSigninInfo` must fill `X_USER_SIGNIN_INFO` exactly as the SDK defines it:
  `xuid` (8 bytes), `unk08`, `signin_state` at +12, `unk10`, `unk14`, and `name` as a **narrow
  16-byte ASCII string at +24** — not UTF-16. Writing wide chars there overflowed the caller's
  40-byte stack struct into its saved `r28` (seen as guest read `0x0064F9CF` in `sub_822B9BF0`
  for a 13-char name) and crashed the title→main-menu transition during sign-in-change
  handling (`sub_822B5318` → `sub_822B5430` → `sub_822B7AF8` → `sub_822B7CF8` → `XamUserGetSigninInfo`).
- **Observed result**: Host (Create Private Match) and Guest (Quick Match → Search) both show
  *Match Settings* listing **Host** and **Guest** with "The match will start in 60 seconds"
  countdown and "When both players are ready the match will start immediately".
- The title also talks XGI `SetContext` (`0x800A=1`, `0x800B=0`) and `SetProperty`
  (`0x10000001=5<<16`, `0x10000002`, `0x10000034..37`, `0x10000005`) just before creating the
  session; the loopback stream carries a `0x0058`-byte type-0 session snapshot after join.
- `PDC_ONLINE_SCAN=1` dumps the title's notification-pump handler table (`0x826A5698`) and
  UI/dispatch tables (`0x82113B00..`). XNotificationKeys in the pump table include
  `0x02000001` (LIVE connection changed), `0x02000003` (link state), `0x04000001..3`,
  `0x06000003`, `0x0A000001..3`, `0x0E040002`.

**Next**: let the 60 s lobby countdown expire / ready up and follow the XGI messages that
start the match (`0xB001A` arbitration, `0xB0014` start, ...); make both windows agree on
session start; then follow the gameplay traffic (still over the same TCP stream?).

## Two-window match (gameplay reached)

Running `.tools/two_instances.ps1` longer shows the full online match boot:

- After the 60 s lobby countdown both instances leave the lobby themselves:
  `state 10` → `state 12` (`g44=4`) → `state 13` (`g44=5`) → **XSessionStart `0xB0014`**
  (join step 6) → `state 14` (`g44=6`); both load the venue and play the arena walk-on
  in sync (301 / 501 / 701 and the venue are picked by the lobby/session settings).
- During the match the peers keep talking over the same TCP connection (the host's
  accepted socket) with these frames observed (`{u16 type, u16 size, u32 checksum}` +
  payload):
  - `0x0000` 88 B — session/game settings snapshot (sent on join and at match start)
  - `0x0001` 44 B / `0x0003` 64 B — player/session info exchanges (during join + start)
  - `0x0006` 4 B — ~5 s keepalive/ping
  - `0x0008` 36 B — high-rate state sync (30 Hz when aiming): `2×f32` position + 7 ints
    (own/opponent state flags, dart index 1..3, turn counter, ...)
  - `0x0009` 16 B — **dart thrown**: `2×f32` release point, `f32` power, `u32` packed
  - `0x000A` 4 B — event/state code (`1..6`, `0x7FFFFFFD`, `0x7FFFFFFE`)
  - `0x000E` 0 B, `0xF000` 236 B (player descriptor, also used on join), `0xF001..F003`
    acks / heartbeat (`0xF003` every ~2.6 s)
- Both windows show the dartboard with the `Host / Guest` HUD and alternate turns in sync.
  Without input a turn auto-throws after the on-screen `Timeout` (darts land, state
  advances on both sides).
- Throwing controls (from `assets/Text/Menu/Menu_En.asrBE`): *"Aim with either stick then
  hold one of the bumpers to lock that target. Pull a stick back then flick forwards and
  release the bumper to let go of the dart. Throw power is determined by how far you pull
  the stick back, horizontal accuracy is determined by how straight you flick it
  forwards."* In `--hid.mnk_mode=true` that is `1`/`3` = bumpers, `S`/`W` (left stick) or
  `Down`/`Up` (right stick) for pull-back/flick, `W A S D`/arrows to aim.
- **Where the sync lives** (found while tracing the incoming `T9`): the peer connection
  object (`vtable 0x820EDFD0`, listener at `[obj+84]`) trampolines message events through
  `sub_8220E2D0` → listener `[+16]` (`sub_82214E48`) → global handler pointer at
  `0x826BC1E4` → `sub_8233FBA8` → **`sub_8233F890(event, size, data)`**, the online match
  message dispatcher (events 8..14):
  - `8` (T8, 36 B): copies the 36-byte state block to `0x8286B40C` (9 u32s + tick at +40)
  - `9` (T9, 16 B): copies the dart record to `0x82856664` (4 u32s), reads byte +14
  - `10` (TA, 4 B): stores the u32 at global `+36`
  - `11` (TB, 0 B), `12` (TC, 4 B), `13` (TD, 4 B → calls `sub_8233FC40`), `14` (TE, 0 B)
  The online match state machine helpers around `0x8232Dxxx`/`0x8233Fxxx` compare local and
  remote counters (e.g. `sub_8233FBC0`). An incoming `T9` reaches `sub_8232D8D8`, which reads
  the 8-byte `(x, y)` at `0x82856664` and calls `sub_82336A00(&xy, out)` to turn it into the
  dart-result struct for the opponent's throw.
- **Both windows throw with real input now** (`two14`, after fixing a decimal-comma parsing
  bug in the driver): host and guest both send `T9` frames from their own `THROW` sequences
  (`x=0.0, y≈-0.75..-0.94, power≈90, flags 0x500000B0`), and each side receives the other's
  darts; darts render on both screens and turns alternate normally.
- **Online scoring / rules (solved, `two20`)** — the HUD staying at the starting score in
  `two16`/`two17` was **not** a missing score update: those matches had **double-in**
  enabled, and our scripted throws always hit single 20. In `two20` (301, double-in off) the
  scores decremented correctly on both screens (`301→281→261→241→221→201`).
  - **Match object**: `sub_8237DEA8` (factory, switch on global `0x828534FC`) builds a
    212-byte object (constructor `sub_82382A18` / base `sub_8237E498`, vtable `0x82107324`).
    Field `+4` = mode `1..6` = `{301,501,701} × {0,1}`; `+200/+204` = start score;
    `+208` = double-in flag; `+100` = player count; per-player entries at `+152 + 12*i`:
    `+0` remaining score, `+4` total scored, `+8` double-in-still-required flag
    (copied from `+208` by `sub_82382A88`); `+24` = current player index; `+32` = last/winner
    player; `+44` = bust flag; `+46` = leg-won (checkout) flag; `+64..` / `+120..` state.
  - The join snapshot `T0` (88 B) carries the settings: `+30` u16 game type/start score
    (`0x012D/0x01F5/0x02BD` = 301/501/701), `+34` u16 double-in flag, `+38` u16 sets,
    `+42` u16 legs (confirmed against the Match Settings lobby screen: e.g. two28 showed
    `Game Type: 701, Double In: Yes, Sets: 3, Legs: 3` with T0 `02BD 0001 0003 0003`).
  - **Dart result handler** = vtable`[+36]` = **`sub_82382AD0(obj, result)`**, called from
    the tick's `sub_8237E6C0` path. It decodes the hit byte at `result+36`
    (`(sector << 2) | ring`, bit1 = double, bit0 = treble):
    - double-in check first: if the player's entry flag `+8` is set and the dart is not a
      double (`hit & 2 == 0`), it jumps to the exit path (`0x82383114`) **without clearing
      the flag** (score unchanged); a double or a no-double-in match falls through, clears
      the flag and scores.
    - adds the points to entry`+4` (total scored) and computes `remaining - points`; updates
      entry`+0` on success; checkout requires `remaining == 0` **with a double** (otherwise
      bust); bust/leaving 1 resets entry`+0` to start score, sets byte `+44` and calls
      `sub_82383B00(16,-1,-1)`; a valid checkout writes 0, sets byte `+46`; the tick then
      calls `sub_8237A100([obj+32])`, which increments the winner's leg counter
      (`0x82853494 + 4*winner`, sets at `0x8285348C` for "player 4") and calls
      `sub_82379E08()`.
  - **Leg/set transition verified (`two23`, `two27`)**: in a 501 double-in match, the host
    checked out with D20 (`rem=40→0`, `obj46=1`); `sub_8237A100(0)` fired on **both** host and
    guest (`ONLINE LEG: winner=0 legs=[1,0] sets=[0,0]`), the HUD switched to
    `Sets 0 / Legs 1`, and leg 2 started automatically on both sides with scores reset to
    501 and the double-in flag re-armed (guest threw first in leg 2). All darts stayed in
    sync between host and guest logs through the legs. When the leg count reached the match
    setting (3 legs of a 5-leg set in `two27`), both sides logged
    `legs=[0,0] sets=[1,0]` — legs reset, set awarded, next set started, still in sync.
  - **Match end + rematch loop verified (`two28`)**: with `host0fast` (1 set of best-of-3
    legs) the host took 2 legs; both sides logged
    `winner=0 legs=[2,0] sets=[1,0] leg#=1 target=1 end=1`, the HUD showed Host
    `Sets 1 / Legs 2 / Score 0`, and a **Final Score** screen (`Host 2 - 0 Guest`,
    Statistics / Continue) appeared on both screens. ~36 s later both sides:
    `set state 15` → `XSessionWriteStats 0xB0025` (24-byte struct: obj/xuid/views, handled)
    → `XUserReadStats 0xB0021` → XStorage `GameCompletion.dat` upload (`0x58035`/`0x58004`/
    `0x5000B`) → **`XSessionEnd 0xB0015`** → `set state 16→17→2` = **Match Settings lobby**
    with a fresh 60 s countdown; when it expired the title did `state 10→12→13→
    XSessionStart 0xB0014→14` and a second match started normally (`two28` second match
    darts scored again). The earlier `two26` abort right after `0xB0025` was a stock SDK
    assert (`buffer_length == 20` vs the title's 24-byte 8-byte-aligned struct); fixed by
    accepting `0xB0025`/`0xB0026` (**XSessionWriteStats/XSessionFlushStats**) in the
    `XMsgStartIORequest[Ex]` hooks (log args, complete the overlapped with success,
    return `X_E_SUCCESS`).
  - **Natural scoring verified (no test override)**: `two20` (301, no double-in) — scripted
    throws land in single 20 (`hit=0x50`) and both screens' HUD drops 20 per dart
    (`301→281→261→241→221→201`). `two29` (701 double-in) — single-20 darts are correctly
    ignored while the double-in flag is set (score stays 701). `two30` — nudging the aim
    cursor before throwing (hold Down/S/Left/A) moved the real hits to outer bull `0x64`
    (25 pts, 608→583), single 5 `0x14` (5 pts, 523→518), single 12 `0x30` (12), treble 3
    `0x0D` (9), double 12 `0x32` (24 pts, 518→494), inner bull `0x66` (50) and misses `0x00`;
    the screenshots show the dart in the bull / on the double ring and host & guest logs
    match line for line. So scoring always equals the actual board hit — the `-60` seen
    during `two21`/`two23` etc. came only from `PDC_ONLINE_TEST_PLAY` rewriting the hit byte.
  - Test-only hit override: `PDC_ONLINE_TEST_PLAY=<mode>` rewrites the dart's hit byte
    before `sub_82382AD0` (checkout-aware strategy; `host0` makes player 1 score 0 so the
    host wins every leg; `host0fast` also forces 1 set of best-of-3 legs). This makes the
    HUD score jump by the simulated target (e.g. a dart that visibly lands in single 20 can
    be counted as treble 20 = 60) — it is **only** for automating leg/set/match-end tests,
    never set in normal play. Without it the hit byte from `sub_82336A00` is used as-is and
    matches the dart position (verified natural runs `two15`/`two20`: single 20 = −20 on
    both screens).
  - Diagnostics added: `PDC_ONLINE_SCAN_SCORE=1` (VirtualQuery-guarded scan of committed
    writable memory for 301/501/701 u32/f32 candidates, then logs every change),
    `PDC_ONLINE_DUMP_VT=1` (dumps the match/throw vtables and ring geometry constants),
    `ONLINE DART:` trace in the `sub_82382AD0` detour, `ONLINE LEG:` trace in the
    `sub_8237A100` detour (legs/sets/leg#/target/end globals), and the test-play override
    above. `two_instances.ps1` also accepts `THROW:<count>:<pullMs>` to vary the pull-back
    hold time (for natural aim/ring calibration runs).

## Different computers, profiles and W/L (added)

- **Player profile** (`online_profile.ini` next to the exe, or `PDC_ONLINE_PROFILE=<path>`):
  INI-style text file, editable by hand (a launcher UI can come later):
  ```
  name=Alex
  xuid=1111222233334444
  wins=0
  losses=0
  ```
  `xuid` is generated randomly on first run and stays fixed; **identity is the XUID**, `name`
  is just the displayed gamertag (sanitised to 15 printable ASCII chars, default `Player`).
  `PDC_ONLINE_NAME` / `PDC_ONLINE_XUID` env vars still override the file (used by the
  two-window driver). Without a central registry two players can pick the same display name
  (distinguished by XUID); a later launcher/server registry can enforce unique names.
- **W/L statistics**: in the `sub_8237A100` detour, when the match-over flag (`0x82853241`)
  becomes set on the final leg, the winner index (0 = session host, 1 = guest) is compared
  with this machine's role and the profile's `wins`/`losses` are updated and saved; log line
  `ONLINE RESULT: WIN|LOSS — local record XW-YL`. Verified in `two32`: Alex 0-0→1-0, Sam
  2-1→2-2. (The title's own `XSessionWriteStats` views are also dumped with `PDC_ONLINE_TRACE`
  for future stat/leaderboard work; server-side W/L/leaderboards come with the relay.)
- **Advertised address**: `PDC_ONLINE_ADVERTISE_IP` if set, else auto-detected LAN IPv4
  (routing-table trick: UDP connect to 8.8.8.8 + `getsockname` → default-route interface IP,
  here 192.168.1.164; fallback hostname private IP, then 127.0.0.1). For internet play
  without a relay, set `PDC_ONLINE_ADVERTISE_IP=<public IP>` / forward TCP 27010 to the host
  and let the joiner use `PDC_ONLINE_HOST=<host ip>`; allow the exe through Windows Firewall
  (inbound TCP 27010 on host, UDP 27011 for discovery).
- **LAN discovery (UDP 27011)**: while hosting, the host broadcasts a `PDCD` announcement
  (kind, port 27010, xuid, 60-byte `XSESSION_INFO`, name) to 255.255.255.255:27011 every
  ~0.9 s and answers query broadcasts immediately. A joiner binds UDP 27011, broadcasts a
  query, and waits up to 0.9 s for a fresh announcement. `XSessionSearchEx` resolves the host
  in this order: local `PDC_ONLINE_DIR\host.txt` (same-PC) → `PDC_ONLINE_HOST=<ipv4>`
  (join-by-IP, synthetic XSESSION_INFO to `<ip>`:27010) → LAN discovery → `PDC_ONLINE_SEARCH=fake`
  → 0 results. The title still self-connects via loopback (`XNetGetTitleXnAddr`) and listens
  on all interfaces (0.0.0.0:27010).
- **Cross-IP verified on one PC** (`two31`/`two32` with separate `PDC_ONLINE_DIR` dirs so no
  `host.txt` is shared): host announced `192.168.1.164:27010 as 'Alex'`; join logged
  `using lan host session xuid=1111222233334444 name='Alex'` with XNADDR IP `C0A801A4`
  (=192.168.1.164) and the host accepted a connection from `192.168.1.164` (not loopback);
  lobby + full match + W/L worked. `PDC_ONLINE_HOST=<ip>` (join-by-IP) is wired into the same
  search path for internet/direct play across networks.
- **Still to do**: rendezvous/relay server (NAT transversal + unique name registry + global
  leaderboards), launcher/name-picker UI.

## Online server (VPS) + relay + launcher

Components added:
- **`server/pdc_server.py`** — single-process Python 3 (stdlib `asyncio` + `sqlite3`) server.
  - **Control port** (default `27020`): one-line JSON requests.
    `register`, `auth_salt`, `login`, `token_login`, `open_lobby`, `find_lobby`,
    `heartbeat`, `close_lobby`, `submit_result`, `leaderboard`, `ping`. Passwords are
    PBKDF2-HMAC-SHA256 (120k iterations, 16-byte salt) computed by the client; the server stores
    salt+proof. Accounts have a unique username (3–15 chars `[A-Za-z0-9_]`), a persistent XUID,
    and `wins`/`losses`. Sessions are random tokens (persisted in SQLite).
  - **Relay ports** (`--relay-base 27100 --relay-max 27200` by default): each open lobby gets
    one free port with its own TCP listener. The host tunnel connects first (state
    `waiting_host→open`), then the joiner's redirected title connection (`joining→paired`);
    bytes are piped transparently both ways. If the guest disconnects the lobby reopens for
    another guest; host heartbeat (2 s from the hook tunnel thread) expires a lobby after 6 s;
    `close_lobby` / guest-target failures tear it down.
  - `server/pdc_cli.py` — tiny CLI client (ping/register/login/leaderboard);
    `server/selftest.py` — protocol+relay self test (`PASS`).
  - Run: `python pdc_server.py --host 0.0.0.0 --port 27020 --relay-base 27100 --relay-max 27200 --db pdc_server.db`
    (VPS firewall: allow TCP 27020 and the relay range 27100–27199; a 100-lobby range ≈ the
    default; CPU/bandwidth negligible — see the traffic math above).
- **Game hooks in server mode** (`PDC_ONLINE_SERVER=host:port` + `PDC_ONLINE_TOKEN=<token>`,
  plus `PDC_ONLINE_NAME`/`PDC_ONLINE_XUID` passed by the launcher):
  - server mode takes priority over local-directory / join-by-IP / LAN discovery; without
    those env vars the earlier LAN/direct code is unchanged.
  - `XSessionCreate` (host) → `open_lobby` → relay port; a tunnel thread connects the relay
    port and bridges it to the title's own local listener (`127.0.0.1:27010`), sending
    `heartbeat` every 2 s. `XSessionDelete` → `close_lobby`.
  - `XSessionSearchEx` (joiner) → `find_lobby`; on a match it builds a synthetic session info
    pointing at the server IP and stores `g_server_join_port`. The `NetDll_connect` hook sees
    the title connecting to `:27010` and rewrites the `sockaddr` to `server_ip:relay_port`
    (host's own loopback self-connect is untouched).
  - `RecordMatchResult` (match-over in `sub_8237A100`) now also calls `submit_result`, so the
    account's server-side W/L record is updated.
- **Launcher** (`launcher/`, C# / .NET 9 WPF, thin UI + `PDCLauncher.Core` library):
  - Core: `ServerClient` (login/register/token login/refresh, PBKDF2, friendly error text),
    `LauncherSettings` (`%APPDATA%\PDCProTour\launcher.json`: server, saved token, last user,
    install/game paths, plus display/start options `DisplayMode` = Borderless|Exclusive|Windowed,
    `Resolution` = WxH (defaults to the primary display size), `RenderQuality` =
    Performance|Balanced|High|Ultra, `VSync`, `SkipIntro`), `GameLauncher` (finds
    `pdc_protour.exe` by walking up to the repo root or `PDC_GAME_DIR`/`game_exe`, working dir =
    game root, args `--title.game_root=<path> --hid.mnk_mode=true` plus the ReXGlue setting flags
    below, and for online also the `PDC_ONLINE_*` env variables).
  - UI: small dark window with **Play** / **Settings** tabs. Play: server field, Sign in / Create
    account, account name + W/L record, Play Online / Play Offline / Refresh / Sign Out; Settings:
    display mode (Borderless fullscreen / Exclusive fullscreen / Windowed), resolution, render
    quality, V-Sync, and **Skip intro to main menu**. Options save immediately to `launcher.json`
    and can be extended in `GameLauncher.AddSettingFlags` (future mod manager etc.).
  - ReXGlue display/quality flags passed by the launcher:
    - mode: `--ui.fullscreen=true --no-ui.fullscreen_exclusive` (borderless),
      `--ui.fullscreen=true --ui.fullscreen_exclusive=true` (exclusive), or
      `--no-ui.fullscreen --no-ui.fullscreen_exclusive` (windowed);
    - resolution: `--ui.resolution=WxH` (sets both the title video mode and the window size);
    - quality: Performance = `--gpu.resolution_scale_x/y=1 --no-gpu.xenos.native_2x_msaa
      --gpu.xenos.swap_post_effect=none`; Balanced = stock defaults; High =
      `--gpu.resolution_scale_x/y=2 --gpu.xenos.swap_post_effect=fxaa`; Ultra =
      `--gpu.resolution_scale_x/y=2 --gpu.xenos.swap_post_effect=fxaa_extreme
      --gpu.anisotropic_override=5`. (Scale 3 at 1080p stalled D3D12 startup, so Ultra keeps 2x
      and raises post-AA/anisotropic quality instead.);
    - V-Sync off: `--no-gpu.vsync`.
  - **Skip intro to main menu**: `SkipIntro` sets `PDC_SKIP_INTRO=1` for the game. The boot logo
    FMVs are `sub_822AA268(filename, ...)` calls from `sub_823230E0` for `OG_logo` / `PDC_logo` /
    `redoubt`; with the env var set the hook returns immediately instead of playing them (other
    FMVs are unaffected). Then, once the title screen is ready (`byte[0x8285D0C8] != 0`), the
    `XamInputGetState` hook pulses button A (sets `X_INPUT_GAMEPAD_A=0x1000` in the returned
    `X_INPUT_STATE`, bumps packet number) for 8 polls, retrying every 6 s if needed, and stops
    permanently once the main menu flag `byte[0x828562D8] != 0`. Verified offline and online:
    game lands on the Main Menu ~10-12 s after start with no input (brief legal/loading screens
    still show; the one-time storage notice popup is still displayed).
  - Build: `dotnet build launcher\PDCLauncher\PDCLauncher.csproj -c Release`
    (or Debug) → `launcher\PDCLauncher\bin\...\PDCLauncher.exe`.
- **Verified end-to-end on one PC (`two34`)**: server on `127.0.0.1:27020`; Alex hosted
  (lobby opened, relay port 27100, host tunnel up), Sam searched and matched (relay redirect),
  the entire title protocol (F000/T0/T1/T2/T3/T8/T9/TA) flowed through the relay tunnel, both
  windows reached the lobby, played the full match (leg 1 synced, final checkout → match end),
  both clients logged `submit_result` (`{"ok":true,...}`) and the server stored
  `Alex 1W-0L`, `Sam 0W-1L` (leaderboard query confirmed). `PDC_ONLINE_TEST_PLAY=host0fast`
  was used to shorten the match; real play uses no such override.
- **Launcher verification**: `dotnet build` clean (0 warnings); `PDCLauncher.Core` tested
  against the server (login OK, token login OK, wrong password / duplicate name errors) and
  the WPF window renders (screenshot checked). Announce/join UI clicking was not automated;
  the Play path is the same env setup verified in `two34`.
- **Join-after-host fix (v0.1.2)**: the local host flag (`g_local_is_host`) and pending
  `g_server_join_port` are now reset when a server lobby is matched, on join-side
  `XSessionCreate`, and on `XSessionDelete`. Previously a client that hosted a private match
  and then searched Quick Match kept the host flag, so `NetDll_connect` skipped the relay
  redirect and the title timed out (`Connected to game 1/1` -> timeout). Log proof:
  `C:\PDC TEST\logs\pdc_protour_034.log` (old build had `matched lobby 11 ... relay_port=27100`
  with no `redirecting title peer connect` line; fixed build redirects on the next attempt).
- **Game files setup + direct ISO boot**: ReXGlue's `--title.game_root` accepts a GDFX disc
  image directly (no extraction needed). Verified: created an xiso from `assets/` with
  `extract-xiso -c assets testassets.iso` and booted
  `out\build\win-amd64\Release\pdc_protour.exe --title.game_root=<testassets.iso>` to the
  title screen (`Press A to Start`), and via `GameLauncher.LaunchOffline(..., isoPath)` from
  the launcher Core.
  - `GameData.Validate(path)` accepts either a disc image (`.iso`/`.xiso`/etc. — content is
    checked, not the extension: `MICROSOFT*XBOX*MEDIA` GDFX magic, root directory table for
    `default.xex`, `XEX2` header; warns if the XEX size differs from the EU 7,417,856 bytes)
    or an extracted folder (accepts `<dir>` or `<dir>\assets`, checks `default.xex` / `XEX2`).
    Trimmed/"optimized" XISOs made with `extract-xiso -r` or `extract-xiso -c` (~1.47 GB
    instead of the ~7 GB padded disc image) are the same GDFX format and work directly.
  - First run with no game data shows a **Game files** card: *Choose ISO…* / *Choose
    extracted folder…*. The chosen path is stored in `%APPDATA%\PDCProTour\launcher.json` as
    `GameDataDir`; nothing is copied (ISO stays where it is), so launcher/game updates never
    require re-selecting or re-extracting game files. A `Game files…` link at the bottom
    reopens the card later. Dev fallback: repo `assets/` is auto-detected when running the
    launcher from the repo (`PDC_GAME_DATA_DIR` env overrides for tests/portable setups).
  - `GameLauncher` starts the game with `--title.game_root="<iso-or-assets-path>" --hid.mnk_mode=true`
    from the game exe's folder. `FindGameExe` prefers `<launcherDir>\game\pdc_protour.exe`,
    then `<launcherDir>\pdc_protour.exe` (release layout), then the repo `out\build\...` dev
    layout (`Release` before `Debug`).
- **Install flow + updates (`GameInstaller`)**: after picking a valid ISO or extracted folder,
  the launcher asks **where to install the game** (folder picker; default suggestion
  `Documents\PDC Pro Tour Recomp`). It copies the launcher's `payload\` (`pdc_protour.exe` +
  runtime DLLs + `extract-xiso.exe`) into that folder and fills `<install>\assets` — from an
  ISO via `extract-xiso -x -d <install>\assets <iso>`, or by copying an extracted folder —
  with progress in the status line. The chosen folder is stored as `InstallDir` in
  `%APPDATA%\PDCProTour\launcher.json`; the game runs with working dir = install folder so
  its `user\` cache lives there. On every Play, `SyncPayload` refreshes only changed payload
  binaries (size/time comparison) into the install folder: **updates never touch
  `assets\` or `user\` and don't require re-extracting/reinstalling**.
- **Release package (built locally, not committed)**: `release\PDCProTourRecomp-v0.1.0-win64.zip`
  (69.7 MB) = `PDCLauncher.exe` (self-contained single-file .NET 9 publish, 59.9 MB) +
  `payload\` (23 files, 42.8 MB: Release `pdc_protour.exe` + `rex*.dll`/`SDL3.dll`/
  `TracyClient.dll` + `extract-xiso.exe` + its license) + `README.txt`; no game data inside.
  The compact XISO built from the repo assets for local testing lives separately at
  `release\PDC.World.Championship.Darts.Pro.Tour.EU.xiso.iso` (1,403.6 MB, 524 files).
  `CMakeLists.txt` now links `ws2_32` on Windows (the Release link needed it for the
  discovery/server helpers in `pdc_protour_hooks.cpp`).

## Earlier progress (single instance, with `PDC_ONLINE_EXPERIMENT=1`)

The gated hooks now take the title through its whole LIVE connection sequence and into the
online menu:

1. **Sign-in gate** — user 0 reports `SignedInToLive` (2) and every privilege is granted.
2. **XGI `0xB0021` XUserReadStats** — the title reads the TrueSkill view
   (`view=0xFFFF0000`, column 61 = `X_STATS_COLUMN_SKILL_SKILL`). The hook writes a synthetic
   `X_USER_STATS_READ_RESULTS` tree (1 view → 1 row → 1 INT64 column) into the results buffer.
3. **XLIVEBASE `0x58035` XStorageBuildServerPath** — the hook writes a real UTF-16BE path
   `//tuser.4f4707d1/u:<xuid16>/4f4707d1/<name>` and its character length.
4. **XLIVEBASE `0x50009` XStorageDownloadToMemory** — parses the marshalled
   `XLIVE_ASYNC_TASK` / request (user, UTF-16 path, size, buffer address), fills the results
   struct and download buffer, completes the overlapped block and returns `S_OK` from
   `XMsgStartIORequest` (the XDK wrapper expects `>= 0` and returns 997/IO_PENDING itself).
   `PDC_ONLINE_DL=zeros` serves a zero-filled 24-byte `GameCompletion.dat`; the default
   reports `X_ONLINE_E_STORAGE_FILE_NOT_FOUND` (0x8015C004) in the overlapped extended error.
   - Note: the title **polls** `XOVERLAPPED` itself (no event, no completion routine) and its
     state machine processes completion on a later frame, so completing the overlapped
     synchronously inside `XMsgStartIORequest` is fine as long as `S_OK` is returned.
5. With all of the above the connection dialog ("Connecting…") finishes and the **Online
   Menu** opens: *Quick Match*, *Create Private Match*, *Leaderboards*, *View Xbox LIVE
   Party* (greyed out).
6. `PDC_ONLINE_FRIENDS=ok` makes XLIVEBASE `0x58020` XFriendsCreateEnumerator return a fake
   enumerator handle (items of size 0xC4); the default returns `X_E_FAIL`, which the title
   tolerates (friends list stays empty).
7. **Quick Match → Match Preferences → Search** opens the matchmaking dialog
   (*"Searching for a match… Finding games / Found 0 games / Finding games…"*). The title
   calls XGI `0xB001C` **XSessionSearchEx** (via `XMsgStartIORequest`, overlapped on the
   stack): `proc_index=0, user_index=0, num_results=16, num_props=1, num_ctx=2,
   results_buffer_size=21224`, search contexts `{0x800A: 1, 0x800B: 0}` and one property
   (`0x10000001`, INT32 value). With the SDK stub returning success and no results the game
   reports 0 games and keeps searching.
8. With `PDC_ONLINE_SEARCH=fake` the hook writes one synthetic `XSESSION_SEARCHRESULT` into
   the results buffer (slots 1 open public / 1 filled public, contexts/properties copied from
   the search). The title then shows *"Found 1 game — Connecting to game 1/1…"* and:
   - calls `NetDll_XNetQosLookup` (XAM `0x46`) with the session's XNADDR/session id/key.
     The SDK stubs this out; the hook allocates an `XNQOS` block via `XamAlloc`, reports the
     target as `COMPLETE | TARGET_CONTACTED` with rtt 10ms / 5 MiB up+down, signals the event
     and frees the block in a matching `NetDll_XNetQosRelease` hook.
   - calls XGI `0x58006` XLiveBaseGetNatType (answered `NAT_OPEN`) and XGI `0xB0010`
     **XSessionCreate** (`flags=0x42E`, 2 public slots).
   - The title's join state machine (`sub_822BEFE8` / tick `sub_822BF208`, object at global
     `0x8284F90C`) goes to step 2 and stops there: no `XSessionArbitrationRegister`
     (`0xB001A`, step 3), `0xB0014` (step 5), `XSessionStart` (`0xB0015`, step 7) or
     `0xB0011` (step 9) follow. The step map and the per-frame `ONLINE TRACE` globals are
     documented in the hook source.
9. **Join-state-machine tracing** (with `REX_HOOK_RAW` / `REX_DETOUR` overrides of recompiled
   `sub_XXXX` functions — every generated function is a weak alias over `__imp__sub_XXXX`, so
   host hooks can wrap the title's own functions):
   - After the search result: `set state 4` (`sub_82214BB8`); `join step 1` (`sub_822BEFE8`
     with step 1, from `sub_822BCF48`) → **XSessionCreate** `0xB0010`; tick `sub_822BF208` →
     `join step 2`; `sub_822160E0` (dialog state 4) configures the dialog object
     (`sub_8220DA40`, vtable `0x820EDF78`) and sets **dialog state 5**
     (*"Connecting to game 1/1…"*).
   - Dialog state 5 stays while the dialog object's `[obj+48] != 4` and `uflag` (`0x826BC1FC`)
     is 0. It leaves to state 6 early only if `vtable+0x14(obj) == 2` (i.e. `[obj+48] == 4`)
     **and** `uflag != 0`; otherwise after ~21 s `sub_82219860` calls `sub_82215CE8(11)`,
     which is the cancel/teardown path (`set state 18` → `set state 0` → `XSessionDelete`
     `0xB0011` plus a fresh `XSessionSearchEx`), and the dialog says *"The connection to the
     game timed out / Refreshing games"*.
   - `uflag` is set to 1 only by the online event handler `sub_82215460` (referenced from XEX
     data, never reached here; it inspects event codes 40 / 232). The dialog object's
     `[obj+48]` stays 1 and no dialog vtable method runs while waiting (all detoured in
     `TRACE_DIALOG_VF`). So the missing piece is whatever sets `[obj+48]=4` / calls
     `sub_82215460` — the XOnline/XSession "connected" event the title waits for.
   - After that gate the state machine continues: state 6 (`sub_822BC3E0`: copies the session id
     from join obj+136 into the selected game) → state 2 (`sub_82215F80`) → state 11
     (`sub_82216748`) → `sub_822BC4C8` → `sub_822BEFE8(obj,3)` = **XSessionArbitrationRegister
     `0xB001A`** → `0xB0014` / `0xB0015` (XSessionStart/End) → `0xB0011`; `sub_822BEB98` uses
     `XSessionMigrateHost` `0xB001E`.
10. **Create Private Match** is invite-driven: it opens a *Private Match* screen ("Please
    invite a friend and remain on this screen while they accept your invitation…") and polls
    XLIVEBASE `0x5800E` (XUserMuteListQuery); no session is created until an invitation is
    sent/accepted (`0x50002` XInviteSend, `XInviteGetAcceptedInfo` `0x58023` …).

## Other static-recompilation projects with LIVE/session implementations

- `yassinsolim/aw-recomp` — `runtime/kernel/xam.cpp`: XAM/XGI handling for a recompiled CoD
  title: `XgiSessionCreate` (fills host XSESSION_INFO, key, nonce), `JoinRemote`/`LeaveRemote`,
  `SessionDelete`, `SessionStart`/`End`, `SessionModify`, `SessionSearch` from a session
  service, `MigrateHost`; XLiveBase storage on disk; `XNetQosLookup` filling `XNQOS`;
  overlapped completion semantics.
- `kitaaaaaa/Oratan-recomp` `sdk-patches/0007-system-link.patch`, `0008-lan-live.patch`,
  `0009-live-party.patch` — ReXGlue SDK patches: a LAN session directory over UDP 3076
  (`rex/system/lan_sessions.h`) answering `XSessionSearch`/`SearchEx`/`SearchByID`, host
  `XSessionCreate` info, `XNetXnAddrToInAddr` routing, Live notifications
  (`XN_LIVE_CONNECTIONCHANGED`, `XN_LIVE_LINK_STATE_CHANGED`) posted to
  `XamNotifyCreateListener` clients, party and invites (`XamParty*`, `XInviteGetAcceptedInfo`),
  `XamShow*UI` stubs that close at once.
- `Dyotson/RecompiledHaloReach` — ReXGlue title with a self-hosted "Reach Live" server
  (matchmaking, invites, System Link over the internet).
- `PaulCombal/mw2-recompiled` — `docs/multiplayer.md`: XSESSION_INFO 60-byte layout,
  `XSessionCreate` / search through `XMsgStartIORequest`, live vs system-link session ids.
- `SolarCookies/RexLiveless` — drop-in Guide for ReXGlue recompilations replacing XAM/XGI/XNet
  for sign-in, friends, invites and sessions against a self-hosted server.
- `wivi514/XenonLive` (XenonRecomp), `sp00nznet/xlive` (relay + client library).

## What "online" is in this game

- Xbox LIVE only: 1v1 head-to-head matches, quick match / search, leaderboards, Xbox LIVE
  party and friend invites. The online strings live in `assets/Text/Menu/Menu_En.asrBE`
  (`MP_PLAY_ONLINE`, `MP_ONLINE_MENU`, `MP_QUICKMATCH_MENU`, `MP_SEARCH`, `MP_LEADERBOARDS`,
  `MP_INVITE_FRIEND`, `MP_MATCHMAKING_*`, `Lobby_Join*` …).
- There is **no System Link / LAN mode**. Team XLink's supported-games list (which needs LAN
  system link) includes *PDC World Championship Darts 2008* and *Top Darts*, but not
  *Pro Tour*. So XLink Kai / Xenia's system-link netplay path cannot be used here.
- On the Xenia Netplay compatibility CSV the row is
  `PDC World Championship Darts: Pro Tour,4F4707D1,,?,,,,,,` — "Tested Locally" is `?`
  (unknown), not a confirmed result, and the Systemlink column is empty.

## How the title's online stack is built

The XEX imports 87 XAM exports. There are **no `XSession*` imports**: the XDK's XOnline /
XLive libraries are statically linked into the game and talk to XAM through app messages
(`XMsgInProcessCall` / `XMsgStartIORequest`, both imported), plus the XNK networking layer:

- XNK / Winsock: `NetDll_WSAStartup`, `_socket`, `_bind`, `_connect`, `_listen`, `_accept`,
  `_send`, `_sendto`, `_recv`, `_recvfrom`, `_select`, `_ioctlsocket`, `_setsockopt`,
  `_closesocket`, `_inet_addr`, `___WSAFDIsSet`, `_WSAGetLastError`
- XNet: `XNetStartup`, `XNetCreateKey` / `RegisterKey` / `UnregisterKey`,
  `XNetXnAddrToInAddr`, `XNetInAddrToString`, `XNetUnregisterInAddr`,
  `XNetQosListen` / `Lookup` / `ServiceLookup` / `Release`, `XNetGetTitleXnAddr`,
  `XNetGetEthernetLinkStatus`, `XNetGetBroadcastVersionStatus`
- `XamVoiceCreate` / `HeadsetPresent` / `SubmitPacket` / `Close` (voice chat)
- `XamSessionCreateHandle` / `RefObjByHandle` (handles used in the LIVE async task structs)
- `XamUserGetSigninState`, `XamUserGetSigninInfo`, `XamUserCheckPrivilege`, `XamUserGetXUID`, …

ReXGlue's XAM already implements the socket layer above host sockets (`src/xam/xam_net.cpp`,
`xam_user.cpp`) and the XGI/XAM/XMP/XLIVEBASE apps (`src/xam/app/`). XLiveBase (app `0xFC`)
has only a handful of handlers in the SDK (`XLiveBaseGetLogonId 0x58004`,
`GetNatType 0x58006`, `GetServiceInfo 0x58007`, `0x58037`, `0x58046`, `0x58020`, `0x58023`);
everything else returns `X_E_FAIL` and logs `Unimplemented XLIVEBASE message`.

## What the experiment showed

With `PDC_ONLINE_EXPERIMENT=1` (see `src/pdc_protour_hooks.cpp`):

1. Stock SDK profile is sign-in state `1` (signed in locally). Pressing **Xbox LIVE** shows
   *"You need to be signed into Xbox LIVE to access Xbox LIVE game play features"*.
2. The hooks report state `2` (`SignedInToLive`) and grant all privileges. The same screen now
   goes through the title's LIVE connection sequence (all logged by the hooks):
   - XGI async `0xB0021` → `XUserReadStats` (SDK logs it; fills nothing)
   - XLIVEBASE `0x58035` → `XStorageBuildServerPath` (sync)
   - XLIVEBASE `0x58004` → `XLiveBaseGetLogonId` (sync)
   - XLIVEBASE `0x50009` → `XStorageDownloadToMemory` (async, `XMsgStartIORequest` with an
     overlapped block)
3. Answering those with blanket success still ended at *"Could not establish a connection to
   Xbox LIVE"*. The title's own state machine (found in `generated/default/*.cpp`, functions
   `sub_822BA3E8`, `sub_822BD478`, `sub_822C0C38`, `sub_822C0DD8`) showed why:
   - `XMsgStartIORequest` must return `S_OK` (>= 0) when the request is accepted; the wrapper
     returns `ERROR_IO_PENDING` (997) itself and polls the overlapped result/extended error.
   - the XStorage download must report either 24 bytes of data or, for a missing file,
     `X_ONLINE_E_STORAGE_FILE_NOT_FOUND` (0x8015C004) in `overlapped->extended_error`.
   - the XUserReadStats results buffer must contain a valid view/row/column tree whose column
     is an INT64 value.
   With those three behaviours implemented the connection completes.

Observed message buffer for `XStorageDownloadToMemory` (`0x50009`, 0x28-byte request):
`2FFA1030 00000000 …` (marshalled XStorage request; Xenia's netplay fork deserialises it
with `XStorageDownloadToMemoryUnmarshaller` and serves it from a backend).

## Why this is a bigger job than a hook

Xbox LIVE here is a service, not a local API:

- **XLIVEBASE** must implement the OLive/XOnline message set the title uses: sign-in/presence,
  XStorage (upload/download/enumerate), stats/leaderboards, friend/invite, and — for the
  actual matchmaking — the XOnline session create/search/join messages, plus the async task
  model (marshalled requests / results / task progress).
- **XStorage** needs a backend (serving the title's per-title / per-user files).
- **Matchmaking + peer connection** needs session discovery between players and NAT / QoS
  handling; then the game's 1v1 gameplay traffic goes through XNK sockets between peers.

For reference, Xenia Canary's **netplay fork** (AdrianCassar/xenia-canary) implements exactly
this layer for Xbox LIVE: `xlivebase_app.cc` is ~3,300 lines plus unmarshallers, `XLiveAPI`
and the self-hostable *Xenia Web Services* REST backend. That is what a working
implementation for this title would have to cover (the game itself is listed as untested
there, `Tested Locally = ?`).

## Suggested path if this is picked up again

1. Port the XLiveBase message handlers needed by this title from Xenia's netplay fork
   (BSD-3-Clause, same family as ReXGlue) into a recomp-side XLiveBase layer. Since ReXGlue
   exposes no API to register an XAM app, the entry point used here is hooking
   `XMsgInProcessCall` / `XMsgStartIORequest` (already done on this branch).
2. Start with the sync messages used at the gate: `0x58035` XStorageBuildServerPath (write a
   real `//title.4f4707d1/...` path), `0x50009` XStorageDownloadToMemory (fill the results
   struct; first serve an empty/zeroed file to learn what the game does with it), then walk
   the messages that follow with the debug log (`ONLINE:` lines).
3. Presence + friends/invite (`0x58037` / `0x58046` / `0x58023` / `0x58020` …).
4. Matchmaking: log the `XOnline*` query/session messages the game sends from the quick-match
   and search screens, then implement local session discovery (e.g. a small LAN/UDP registry
   for two instances, or a HTTP backend shaped like Xenia Web Services).
5. Peer transport: verify two instances exchange data through the SDK's `NetDll_*` sockets /
   `XNetXnAddrToInAddr` path.

## Trying the experiment

```powershell
$env:PDC_ONLINE_EXPERIMENT = "1"   # enable the hooks (without it the branch behaves like main)
$env:PDC_ONLINE_DL = "zeros"       # serve a 24-byte zero GameCompletion.dat (else FILE_NOT_FOUND)
$env:PDC_ONLINE_FRIENDS = "ok"     # fake friends enumerator handle (else X_E_FAIL)
$env:PDC_ONLINE_SEARCH = "fake"    # fallback synthetic session when no local host is announced
$env:PDC_ONLINE_TRACE = "1"        # per-frame dump + state-machine / dialog-method logs
$env:PDC_ONLINE_DIR = "C:\temp\pdc_live"   # where the host advertises its session (two-window tests)
$env:PDC_ONLINE_XUID = "B13EBABEBABEBABF"  # per-instance identity (hex, default B13EBABEBABEBABE)
$env:PDC_ONLINE_NAME = "Guest"             # per-instance gamertag (default Player)
$env:PDC_ONLINE_ADVERTISE_IP = "127.0.0.1" # XNADDR IP put into the host session info
# .\.tools\two_instances.ps1 -Name two          # builds & runs Host + Guest windows, saves logs/screens
# .\.tools\online_run.ps1 -Name host -Mode host # single-window run (host or quick)
# .\out\build\win-amd64\Debug\pdc_protour.exe --title.game_root=assets --hid.mnk_mode=true --log.level=debug
```

Then open **Xbox LIVE** in the main menu → the Connecting dialog completes → Online Menu →
Quick Match → Search. Look for `ONLINE:` and `ONLINE TRACE:` lines in the log. Without
`PDC_ONLINE_EXPERIMENT` every hook forwards to the stock SDK implementation.
