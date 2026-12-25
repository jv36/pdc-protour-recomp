# Online / Xbox LIVE — research notes (branch `online`)

**Status: not playable online yet.** This branch holds the research and the experimental
hooks used to map what the game's online mode needs. `main` is untouched and remains the
known-good offline build.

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
3. The hooks complete the overlapped block via the SDK's `XMsgCompleteIORequest`, answer
   `X_E_SUCCESS` for every XLIVEBASE message, and fill the logon id / NAT type. The game
   still ends at *"Could not establish a connection to Xbox LIVE"*, so those calls are not
   satisfied by blanket success — the XStorage download and the follow-up checks need real
   responses.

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
$env:PDC_ONLINE_EXPERIMENT = "1"
.\out\build\win-amd64\Debug\pdc_protour.exe --title.game_root=assets --hid.mnk_mode=true --log.level=debug
```

Then open **Xbox LIVE** in the main menu and look for `ONLINE:` lines in the log. Without
the environment variable every hook forwards to the stock SDK implementation, so the branch
behaves like `main`.
