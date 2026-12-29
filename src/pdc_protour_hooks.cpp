// pdc_protour - ReXGlue Recompiled Project
//
// EXPERIMENTAL online research (branch: online). Off unless the environment variable
// PDC_ONLINE_EXPERIMENT is set; without it every hook forwards to the stock SDK behaviour.
//
// See docs/ONLINE.md for the findings and the plan.

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>

#include <atomic>
#include <bit>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <rex/app/app.h>
#include <rex/kernel/export.h>
#include <rex/kernel/heap.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/call.h>
#include <rex/ppc/hook.h>
#include <rex/types.h>

#include "generated/default/pdc_protour_funcs.h"
#include "online_ui.h"

// Walkout song state/control live in the new-character section below.
void StopWalkoutSong(const char* reason);

namespace {

void PumpOnlineUiAction(PPCContext& ctx);
bool ExperimentEnabled();
bool ServerMode();

constexpr u32 kXLiveBaseAppId = 0xFC;

// ---------------------------------------------------------------------------
// Optional TV-channel watermark (mod manifest "tv_logo" / PDC_TV_LOGO).
// Rendered as a click-through, topmost, per-pixel-alpha host window over the
// top-right corner of the game while a match tick is running. It never alters
// the guest's own HUD assets and works identically offline and online.
// ---------------------------------------------------------------------------
std::atomic<u64> g_tv_logo_tick_until_ms{0};
std::atomic<bool> g_tv_logo_in_match{false};
std::atomic<bool> g_tv_logo_thread_started{false};

std::wstring TvLogoWiden(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

HWND TvLogoFindGameWindow(HWND overlay) {
  struct Search {
    DWORD pid;
    HWND overlay;
    HWND best;
    long area;
  } search{GetCurrentProcessId(), overlay, nullptr, 0};
  EnumWindows(
      [](HWND hwnd, LPARAM lp) -> BOOL {
        auto* s = reinterpret_cast<Search*>(lp);
        if (hwnd == s->overlay || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid != s->pid) return TRUE;
        if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
        if ((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0) return TRUE;
        RECT r{};
        if (!GetWindowRect(hwnd, &r)) return TRUE;
        const long w = r.right - r.left, h = r.bottom - r.top;
        if (w <= 0 || h <= 0) return TRUE;
        const long area = w * h;
        if (area > s->area) {
          s->area = area;
          s->best = hwnd;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.best;
}

struct TvLogoLayer {
  int w = 0;
  int h = 0;
  HBITMAP bmp = nullptr;
  HDC dc = nullptr;
  HGDIOBJ old = nullptr;
  void* bits = nullptr;

  void Release() {
    if (dc && old) SelectObject(dc, old);
    if (bmp) DeleteObject(bmp);
    if (dc) DeleteDC(dc);
    bmp = nullptr;
    dc = nullptr;
    old = nullptr;
    bits = nullptr;
    w = h = 0;
  }
};

bool TvLogoBuildLayer(Gdiplus::Bitmap* logo, int w, int h, TvLogoLayer& layer) {
  if (w <= 0 || h <= 0 || !logo) return false;
  if (layer.w == w && layer.h == h && layer.dc) return true;
  layer.Release();
  Gdiplus::Bitmap canvas(w, h, PixelFormat32bppARGB);
  if (canvas.GetLastStatus() != Gdiplus::Ok) return false;
  {
    Gdiplus::Graphics g(&canvas);
    g.SetCompositingMode(Gdiplus::CompositingModeSourceOver);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    g.Clear(Gdiplus::Color(0, 0, 0, 0));
    g.DrawImage(logo, Gdiplus::Rect(0, 0, w, h));
  }
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = -h;  // top-down
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!bmp || !bits) {
    if (bmp) DeleteObject(bmp);
    return false;
  }
  HDC dc = CreateCompatibleDC(nullptr);
  if (!dc) {
    DeleteObject(bmp);
    return false;
  }
  HGDIOBJ old = SelectObject(dc, bmp);
  Gdiplus::Rect rect(0, 0, w, h);
  Gdiplus::BitmapData bd{};
  if (canvas.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) {
    SelectObject(dc, old);
    DeleteDC(dc);
    DeleteObject(bmp);
    return false;
  }
  // GDI+ ARGB memory is BGRA (non-premultiplied); UpdateLayeredWindow wants premultiplied BGRA.
  for (int y = 0; y < h; ++y) {
    const u8* src = static_cast<const u8*>(bd.Scan0) + y * bd.Stride;
    u8* dst = static_cast<u8*>(bits) + y * w * 4;
    for (int x = 0; x < w; ++x) {
      const u32 a = src[x * 4 + 3];
      dst[x * 4 + 0] = static_cast<u8>((src[x * 4 + 0] * a + 127) / 255);
      dst[x * 4 + 1] = static_cast<u8>((src[x * 4 + 1] * a + 127) / 255);
      dst[x * 4 + 2] = static_cast<u8>((src[x * 4 + 2] * a + 127) / 255);
      dst[x * 4 + 3] = static_cast<u8>(a);
    }
  }
  canvas.UnlockBits(&bd);
  layer.w = w;
  layer.h = h;
  layer.bmp = bmp;
  layer.dc = dc;
  layer.old = old;
  layer.bits = bits;
  return true;
}

void TvLogoThreadMain(std::string path) {
  Gdiplus::GdiplusStartupInput gdi_input;
  ULONG_PTR gdi_token = 0;
  if (Gdiplus::GdiplusStartup(&gdi_token, &gdi_input, nullptr) != Gdiplus::Ok) {
    REXLOG_WARN("MOD TVLOGO: GDI+ startup failed");
    return;
  }
  std::unique_ptr<Gdiplus::Bitmap> logo(
      Gdiplus::Bitmap::FromFile(TvLogoWiden(path).c_str(), FALSE));
  if (!logo || logo->GetLastStatus() != Gdiplus::Ok) {
    REXLOG_WARN("MOD TVLOGO: cannot load image '{}'", path);
    Gdiplus::GdiplusShutdown(gdi_token);
    return;
  }
  const int logo_w = static_cast<int>(logo->GetWidth());
  const int logo_h = static_cast<int>(logo->GetHeight());
  REXLOG_INFO("MOD TVLOGO: loaded '{}' ({}x{})", path, logo_w, logo_h);

  const wchar_t* kClass = L"PDCTVLogoOverlay";
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = kClass;
  RegisterClassExW(&wc);
  HWND game = nullptr;
  while (!game) {
    Sleep(100);
    game = TvLogoFindGameWindow(nullptr);
  }
  // Owned popup (not a taskbar/main window); WS_EX_LAYERED gives per-pixel alpha.
  HWND hwnd = CreateWindowExW(
      WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
      kClass, L"", WS_POPUP, 0, 0, 1, 1, game, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!hwnd) {
    REXLOG_WARN("MOD TVLOGO: overlay window creation failed");
    Gdiplus::GdiplusShutdown(gdi_token);
    return;
  }
  TvLogoLayer layer;
  bool shown = false;
  bool logged_show = false;
  for (;;) {
    Sleep(50);
    const bool active = g_tv_logo_in_match.load(std::memory_order_relaxed) ||
                        GetTickCount64() <= g_tv_logo_tick_until_ms.load(std::memory_order_relaxed);
    if (!active) {
      if (shown) {
        ShowWindow(hwnd, SW_HIDE);
        shown = false;
      }
      continue;
    }
    if (!IsWindow(game) || !IsWindowVisible(game) || IsIconic(game)) game = TvLogoFindGameWindow(hwnd);
    const HWND fg = GetForegroundWindow();
    const HWND fg_root = fg ? GetAncestor(fg, GA_ROOT) : nullptr;
    if (!game || (fg != game && fg_root != game)) {
      if (shown) {
        ShowWindow(hwnd, SW_HIDE);
        shown = false;
      }
      continue;
    }
    RECT client{};
    if (!GetClientRect(game, &client)) continue;
    const int cw = client.right - client.left;
    const int ch = client.bottom - client.top;
    if (cw <= 0 || ch <= 0) continue;
    int h = static_cast<int>(ch * 0.075);
    if (h < 24) h = 24;
    if (h > 180) h = 180;
    int w = logo_h > 0 ? static_cast<int>(static_cast<long long>(logo_w) * h / logo_h) : h;
    if (w > cw / 3) {
      w = cw / 3;
      h = logo_w > 0 ? static_cast<int>(static_cast<long long>(logo_h) * w / logo_w) : w;
    }
    if (w <= 0 || h <= 0) continue;
    if (!TvLogoBuildLayer(logo.get(), w, h, layer)) continue;
    POINT origin{0, 0};
    ClientToScreen(game, &origin);
    const int margin_x = ch * 5 / 200;  // 2.5%
    const int margin_y = ch * 5 / 200;
    POINT dst{origin.x + cw - w - margin_x, origin.y + margin_y};
    SIZE size{w, h};
    POINT src{0, 0};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(hwnd, nullptr, &dst, &size, layer.dc, &src, 0, &blend, ULW_ALPHA);
    if (!shown) {
      ShowWindow(hwnd, SW_SHOWNOACTIVATE);
      SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
      shown = true;
      if (!logged_show) {
        logged_show = true;
        REXLOG_INFO("MOD TVLOGO: showing top-right watermark during matches");
      }
    }
  }
}

void TvLogoOnMatchTick() {
  const char* path = std::getenv("PDC_TV_LOGO");
  if (path == nullptr || *path == '\0') return;
  g_tv_logo_tick_until_ms.store(GetTickCount64() + 800, std::memory_order_relaxed);
  bool expected = false;
  if (!g_tv_logo_thread_started.compare_exchange_strong(expected, true)) return;
  std::thread(TvLogoThreadMain, std::string(path)).detach();
}

void TvLogoSetActive(bool active) {
  const char* path = std::getenv("PDC_TV_LOGO");
  if (path == nullptr || *path == '\0') return;
  g_tv_logo_in_match.store(active, std::memory_order_relaxed);
  if (active) {
    TvLogoOnMatchTick();
  } else {
    g_tv_logo_tick_until_ms.store(0, std::memory_order_relaxed);
  }
}

// Walk-in lifecycle dispatcher (events 1..12): event 1 fires when a match preloads, before
// the walk-ons; events 5/6 start the player 0/1 walk-in DMT track (hooked below for new
// characters), and events 2/3/4/11/12 end the walk-in phase. Any match lifecycle event marks
// the TV watermark active.
REX_DETOUR(sub_82327F38, void, (PPCContext& ctx, u32 event_id)) {
  TvLogoSetActive(true);
  if (event_id == 2 || event_id == 3 || event_id == 4 || event_id == 11 || event_id == 12) {
    StopWalkoutSong("walk-in ended");
  }
  if (std::getenv("PDC_CHAR_TRACE") != nullptr) {
    REXLOG_INFO("MOD CHAR: walk-in lifecycle event {}", event_id);
  }
  original(ctx, event_id);
  if (ExperimentEnabled() && ServerMode()) PumpOnlineUiAction(ctx);
}

// XAM export ordinals used for forwarding to the stock SDK implementations.
constexpr u32 kOrdinalXamUserGetSigninState = 0x0210;
constexpr u32 kOrdinalXamUserCheckPrivilege = 0x0212;
constexpr u32 kOrdinalXamUserGetSigninInfo = 0x0227;
constexpr u32 kOrdinalXamInputGetState = 0x0191;
constexpr u32 kOrdinalXMsgInProcessCall = 0x01F4;
constexpr u32 kOrdinalXMsgCompleteIORequest = 0x01F5;
constexpr u32 kOrdinalXMsgStartIORequest = 0x01F7;
constexpr u32 kOrdinalXMsgStartIORequestEx = 0x01FC;

constexpr u32 kSignedInToLive = 2;
constexpr u32 kXErrorSuccess = 0;
constexpr u32 kXErrorInvalidParameter = 0x80070057;
constexpr u32 kXErrorNoSuchUser = 0x80070490;
constexpr u32 kXErrorIoPending = 0x800703E5u;
constexpr u64 kPlayerXuid = 0xB13EBABEBABEBABEull;

// ---------------------------------------------------------------------------
// Local player profile: player-chosen display name + persistent online id + W/L record.
// Stored as a tiny INI-style file (default: online_profile.ini next to the exe, override with
// PDC_ONLINE_PROFILE). Environment variables PDC_ONLINE_NAME / PDC_ONLINE_XUID still win over
// the file (the two-window test driver uses them per instance).
// ---------------------------------------------------------------------------
struct OnlineProfile {
  std::string name = "Player";
  u64 xuid = 0;
  u32 wins = 0;
  u32 losses = 0;
  std::string path;
};

std::string ExeDir() {
  char buf[MAX_PATH] = {};
  const DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
  std::string p(buf, n);
  const size_t slash = p.find_last_of("\\/");
  return slash == std::string::npos ? std::string(".") : p.substr(0, slash);
}

std::string ProfilePath() {
  const char* p = std::getenv("PDC_ONLINE_PROFILE");
  if (p && *p) {
    return p;
  }
  return (std::filesystem::path(ExeDir()) / "online_profile.ini").string();
}

// Display name printed by XAM and sent in the player descriptor; keep it to 15 printable
// ASCII chars (the title's gamertag buffers are 16 chars incl. terminator).
std::string SanitizeGamertag(const std::string& in) {
  std::string out;
  for (char c : in) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u >= 0x20 && u <= 0x7E) {
      out.push_back(c);
    }
    if (out.size() >= 15) {
      break;
    }
  }
  while (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  if (out.empty()) {
    out = "Player";
  }
  return out;
}

u64 MakeRandomXuid() {
  u64 v = (static_cast<u64>(GetTickCount64()) << 21) ^
          (static_cast<u64>(GetCurrentProcessId()) << 37) ^
          static_cast<u64>(
              std::chrono::high_resolution_clock::now().time_since_epoch().count());
  v ^= v >> 33;
  v *= 0xff51afd7ed558ccdull;
  v ^= v >> 33;
  v *= 0xc4ceb9fe1a85ec53ull;
  v ^= v >> 33;
  return v ? v : 0x1000000000000001ull;
}

void SaveProfile(const OnlineProfile& p) {
  std::FILE* f = std::fopen(p.path.c_str(), "wb");
  if (!f) {
    return;
  }
  std::fprintf(f, "# PDC Pro Tour online profile (edit name= to pick your display name)\n");
  std::fprintf(f, "name=%s\n", p.name.c_str());
  std::fprintf(f, "xuid=%016llX\n", static_cast<unsigned long long>(p.xuid));
  std::fprintf(f, "wins=%u\n", p.wins);
  std::fprintf(f, "losses=%u\n", p.losses);
  std::fclose(f);
}

const OnlineProfile& GetProfile() {
  static const OnlineProfile prof = [] {
    OnlineProfile p;
    p.path = ProfilePath();
    bool dirty = false;
    if (std::FILE* f = std::fopen(p.path.c_str(), "rb")) {
      char line[512];
      while (std::fgets(line, sizeof(line), f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) {
          s.pop_back();
        }
        const size_t eq = s.find('=');
        if (eq == std::string::npos || (!s.empty() && s[0] == '#')) {
          continue;
        }
        const std::string k = s.substr(0, eq);
        const std::string v = s.substr(eq + 1);
        if (k == "name" && !v.empty()) {
          p.name = SanitizeGamertag(v);
        } else if (k == "xuid") {
          p.xuid = std::strtoull(v.c_str(), nullptr, 16);
        } else if (k == "wins") {
          p.wins = static_cast<u32>(std::strtoul(v.c_str(), nullptr, 10));
        } else if (k == "losses") {
          p.losses = static_cast<u32>(std::strtoul(v.c_str(), nullptr, 10));
        }
      }
      std::fclose(f);
    } else {
      dirty = true;
    }
    p.name = SanitizeGamertag(p.name);
    if (p.xuid == 0) {
      p.xuid = MakeRandomXuid();
      dirty = true;
    }
    if (dirty) {
      SaveProfile(p);
    }
    return p;
  }();
  return prof;
}

OnlineProfile& MutableProfile() {
  // GetProfile() caches the loaded values; reload into a mutable copy on first use.
  static OnlineProfile prof = GetProfile();
  return prof;
}

void SaveProfile() { SaveProfile(MutableProfile()); }

// Defined later in the server-mode section.
bool ServerMode();
bool ServerRequest(const char* cmd, const std::string& extra_json, std::string& out,
                   int timeout_ms = 2500);
bool ExperimentEnabled();

// Match statistics collected for online leaderboard submissions. All values are from the
// local player's point of view and reset when a new match is initialized or submitted.
struct MatchStats {
  std::mutex mutex;
  u32 legs_won = 0;
  u32 legs_played = 0;
  u32 darts = 0;
  u32 points = 0;
  u32 lwat = 0;
  int leg_starter = -1;
  bool awaiting_new_leg = true;
};
MatchStats g_match_stats;

// Server lobby (relay) id used by this process for the current/next match; sent with
// submit_result so the server can advance tournament brackets.
std::atomic<u32> g_server_lobby_id{0};

void ResetMatchStats() {
  std::lock_guard<std::mutex> lk(g_match_stats.mutex);
  g_match_stats.legs_won = 0;
  g_match_stats.legs_played = 0;
  g_match_stats.darts = 0;
  g_match_stats.points = 0;
  g_match_stats.lwat = 0;
  g_match_stats.leg_starter = -1;
  g_match_stats.awaiting_new_leg = true;
}

void RecordMatchResult(bool local_won) {
  OnlineProfile& p = MutableProfile();
  if (local_won) {
    ++p.wins;
  } else {
    ++p.losses;
  }
  SaveProfile(p);
  u32 legs_won = 0, legs_played = 0, darts = 0, points = 0, lwat = 0;
  {
    std::lock_guard<std::mutex> lk(g_match_stats.mutex);
    legs_won = g_match_stats.legs_won;
    legs_played = g_match_stats.legs_played;
    darts = g_match_stats.darts;
    points = g_match_stats.points;
    lwat = g_match_stats.lwat;
  }
  REXLOG_INFO("ONLINE RESULT: {} — local record {}W-{}L (profile {}) legs={}/{} darts={} "
              "points={} lwat={}",
              local_won ? "WIN" : "LOSS", p.wins, p.losses, p.path, legs_won, legs_played, darts,
              points, lwat);
  if (ServerMode()) {
    char extra[384];
    std::snprintf(extra, sizeof(extra),
                  "\"won\":%s,\"legs_won\":%u,\"legs_played\":%u,\"darts\":%u,\"points\":%u,"
                  "\"lwat\":%u,\"lobby_id\":%u",
                  local_won ? "true" : "false", legs_won, legs_played, darts, points, lwat,
                  g_server_lobby_id.load());
    std::string resp;
    const bool ok = ServerRequest("submit_result", extra, resp);
    REXLOG_INFO("ONLINE SRV: submit_result {} -> {}", local_won ? "win" : "loss",
                ok ? resp : std::string("request failed"));
  }
  ResetMatchStats();
}

// Per-instance identity (defaults: the profile; test driver overrides via env).
u64 PlayerXuid() {
  static const u64 xuid = [] {
    const char* s = std::getenv("PDC_ONLINE_XUID");
    if (s && *s) {
      return static_cast<u64>(std::strtoull(s, nullptr, 16));
    }
    return GetProfile().xuid;
  }();
  return xuid;
}

const std::string& PlayerName() {
  static const std::string name = [] {
    const char* s = std::getenv("PDC_ONLINE_NAME");
    if (s && *s) {
      return SanitizeGamertag(s);
    }
    return GetProfile().name;
  }();
  return name;
}

// ---------------------------------------------------------------------------
// Network helpers: local IPv4 detection, LAN session discovery (UDP 27011), join-by-IP.
// ---------------------------------------------------------------------------
constexpr u16 kTitlePort = 27010;
constexpr u16 kDiscoveryPort = 27011;

bool ParseIpv4(const char* s, u32& out) {
  unsigned a = 0, b = 0, c = 0, d = 0;
  if (!s || std::sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) {
    return false;
  }
  if (a > 255 || b > 255 || c > 255 || d > 255) {
    return false;
  }
  out = (a << 24) | (b << 16) | (c << 8) | d;
  return true;
}

u32 DetectLanIp() {
  WSADATA wsa{};
  WSAStartup(MAKEWORD(2, 2), &wsa);
  // Best: ask the routing table which local source address reaches the outside world (UDP
  // connect sends nothing; getsockname then returns the default-route interface's IP).
  {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s != INVALID_SOCKET) {
      sockaddr_in dst{};
      dst.sin_family = AF_INET;
      dst.sin_port = htons(53);
      dst.sin_addr.s_addr = htonl(0x08080808u);  // 8.8.8.8
      if (connect(s, reinterpret_cast<const sockaddr*>(&dst), sizeof(dst)) == 0) {
        sockaddr_in local{};
        int len = sizeof(local);
        if (getsockname(s, reinterpret_cast<sockaddr*>(&local), &len) == 0) {
          const u32 ip = ntohl(local.sin_addr.s_addr);
          if (ip != 0 && (ip >> 24) != 127) {
            closesocket(s);
            return ip;
          }
        }
      }
      closesocket(s);
    }
  }
  char host[256] = {};
  if (gethostname(host, sizeof(host)) == 0) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host, nullptr, &hints, &res) == 0) {
      u32 fallback = 0;
      for (addrinfo* p = res; p; p = p->ai_next) {
        const auto* sa = reinterpret_cast<const sockaddr_in*>(p->ai_addr);
        const u32 ip = ntohl(sa->sin_addr.s_addr);
        const u32 a = ip >> 24;
        if (a == 127 || ip == 0 || a >= 224) {
          continue;
        }
        const bool priv = (a == 10) || (a == 192 && ((ip >> 16) & 0xFF) == 168) ||
                          (a == 172 && ((ip >> 16) & 0xFF) >= 16 && ((ip >> 16) & 0xFF) <= 31);
        if (priv) {
          freeaddrinfo(res);
          return ip;
        }
        if (!fallback) {
          fallback = ip;
        }
      }
      freeaddrinfo(res);
      if (fallback) {
        return fallback;
      }
    }
  }
  return 0x7F000001u;
}

// Address put into the session XNADDR (what the other machine will connect to): explicit
// PDC_ONLINE_ADVERTISE_IP wins, otherwise the detected LAN IPv4, otherwise loopback.
u32 AdvertiseIp() {
  const char* adv = std::getenv("PDC_ONLINE_ADVERTISE_IP");
  u32 ip = 0;
  if (adv && *adv && ParseIpv4(adv, ip)) {
    return ip;
  }
  return DetectLanIp();
}

#pragma pack(push, 1)
struct DiscoveryPacket {
  char magic[4];  // "PDCD"
  u8 kind;        // 0 = announce, 1 = query
  u8 reserved[3];
  u32 port;
  u64 xuid;
  u8 info[60];
  char name[16];
};
#pragma pack(pop)

std::mutex g_disc_mutex;
bool g_host_announce = false;
DiscoveryPacket g_host_packet{};
bool g_joiner_found = false;
DiscoveryPacket g_joiner_packet{};
u64 g_joiner_seen_ms = 0;
std::atomic<bool> g_disc_started{false};

void SendDiscovery(SOCKET s, const DiscoveryPacket& pkt, u32 dst_ip) {
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_addr.s_addr = htonl(dst_ip);
  to.sin_port = htons(kDiscoveryPort);
  sendto(s, reinterpret_cast<const char*>(&pkt), sizeof(pkt), 0, reinterpret_cast<const sockaddr*>(&to),
         sizeof(to));
}

void DiscoveryThreadMain() {
  WSADATA wsa{};
  WSAStartup(MAKEWORD(2, 2), &wsa);
  SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) {
    return;
  }
  BOOL yes = TRUE;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
  setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&yes), sizeof(yes));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(kDiscoveryPort);
  if (bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
    REXLOG_INFO("ONLINE LAN: discovery bind 27011 failed ({})", WSAGetLastError());
    closesocket(s);
    return;
  }
  u_long nonblock = 1;
  ioctlsocket(s, FIONBIO, &nonblock);
  u64 last_announce = 0;
  for (;;) {
    const u64 now = GetTickCount64();
    for (;;) {
      DiscoveryPacket pkt{};
      sockaddr_in from{};
      int fromlen = sizeof(from);
      const int n = recvfrom(s, reinterpret_cast<char*>(&pkt), sizeof(pkt), 0,
                             reinterpret_cast<sockaddr*>(&from), &fromlen);
      if (n <= 0) {
        break;
      }
      if (n < static_cast<int>(sizeof(DiscoveryPacket)) || std::memcmp(pkt.magic, "PDCD", 4) != 0) {
        continue;
      }
      if (pkt.kind == 0) {
        if (pkt.xuid == PlayerXuid()) {
          continue;  // our own announcement
        }
        std::lock_guard<std::mutex> lk(g_disc_mutex);
        g_joiner_packet = pkt;
        g_joiner_seen_ms = now;
        g_joiner_found = true;
      } else if (pkt.kind == 1) {
        // Query: reply with an immediate broadcast if we are hosting.
        DiscoveryPacket reply{};
        bool host = false;
        {
          std::lock_guard<std::mutex> lk(g_disc_mutex);
          if (g_host_announce) {
            reply = g_host_packet;
            reply.kind = 0;
            host = true;
          }
        }
        if (host) {
          SendDiscovery(s, reply, 0xFFFFFFFFu);
          SendDiscovery(s, reply, 0x7F000001u);
        }
      }
    }
    // Periodic announcement while hosting.
    DiscoveryPacket out{};
    bool announce = false;
    {
      std::lock_guard<std::mutex> lk(g_disc_mutex);
      if (g_host_announce && now - last_announce >= 900) {
        out = g_host_packet;
        out.kind = 0;
        announce = true;
        last_announce = now;
      }
    }
    if (announce) {
      SendDiscovery(s, out, 0xFFFFFFFFu);
      SendDiscovery(s, out, 0x7F000001u);
    }
    Sleep(40);
  }
}

void EnsureDiscoveryThread() {
  if (g_disc_started.exchange(true)) {
    return;
  }
  std::thread(DiscoveryThreadMain).detach();
}

void BroadcastDiscoveryQuery() {
  WSADATA wsa{};
  WSAStartup(MAKEWORD(2, 2), &wsa);
  SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) {
    return;
  }
  BOOL yes = TRUE;
  setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&yes), sizeof(yes));
  DiscoveryPacket q{};
  std::memcpy(q.magic, "PDCD", 4);
  q.kind = 1;
  q.xuid = PlayerXuid();
  SendDiscovery(s, q, 0xFFFFFFFFu);
  SendDiscovery(s, q, 0x7F000001u);
  closesocket(s);
}

// Wait up to wait_ms for a fresh LAN announcement. Returns true and fills `out` if found.
bool LanLookupHost(DiscoveryPacket& out, u64 fresh_ms, int wait_ms) {
  EnsureDiscoveryThread();
  BroadcastDiscoveryQuery();
  const u64 start = GetTickCount64();
  for (;;) {
    {
      std::lock_guard<std::mutex> lk(g_disc_mutex);
      if (g_joiner_found && GetTickCount64() - g_joiner_seen_ms <= fresh_ms) {
        out = g_joiner_packet;
        return true;
      }
    }
    if (static_cast<int>(GetTickCount64() - start) >= wait_ms) {
      return false;
    }
    Sleep(30);
  }
}

// Host/guest role of this process's online session (set by XSessionCreate): player index 0 is
// the host, index 1 the guest.
bool g_local_is_host = false;

// ---------------------------------------------------------------------------
// Online server mode (PDC_ONLINE_SERVER=host:port + PDC_ONLINE_TOKEN=<token>): account lobby
// directory, TCP relay tunnel and match-result reporting. Without these env vars the
// LAN/local-directory discovery above is used instead.
// ---------------------------------------------------------------------------
struct ServerEndpoint {
  bool enabled = false;
  std::string host;
  u16 port = 27020;
  u32 ip = 0;  // host-order IPv4
};

const ServerEndpoint& ServerInfo() {
  static const ServerEndpoint info = [] {
    ServerEndpoint e;
    const char* s = std::getenv("PDC_ONLINE_SERVER");
    const char* tok = std::getenv("PDC_ONLINE_TOKEN");
    if (!s || !*s || !tok || !*tok) {
      return e;
    }
    std::string str(s);
    std::string host = str;
    u16 port = 27020;
    const size_t colon = str.rfind(':');
    if (colon != std::string::npos) {
      host = str.substr(0, colon);
      const int p = std::atoi(str.c_str() + colon + 1);
      if (p > 0 && p < 65536) {
        port = static_cast<u16>(p);
      }
    }
    u32 ip = 0;
    if (!ParseIpv4(host.c_str(), ip)) {
      WSADATA wsa{};
      WSAStartup(MAKEWORD(2, 2), &wsa);
      addrinfo hints{};
      hints.ai_family = AF_INET;
      hints.ai_socktype = SOCK_STREAM;
      addrinfo* res = nullptr;
      if (getaddrinfo(host.c_str(), nullptr, &hints, &res) == 0 && res) {
        ip = ntohl(reinterpret_cast<const sockaddr_in*>(res->ai_addr)->sin_addr.s_addr);
        freeaddrinfo(res);
      }
    }
    if (ip != 0) {
      e.enabled = true;
      e.host = host;
      e.port = port;
      e.ip = ip;
    }
    return e;
  }();
  return info;
}

const char* ServerToken() {
  const char* t = std::getenv("PDC_ONLINE_TOKEN");
  return (t && *t) ? t : nullptr;
}

bool ServerMode() { return ServerInfo().enabled && ServerToken() != nullptr; }

bool JsonFindKey(const std::string& s, const char* key, size_t& valpos) {
  const std::string pat = std::string("\"") + key + "\":";
  const size_t p = s.find(pat);
  if (p == std::string::npos) {
    return false;
  }
  valpos = p + pat.size();
  return true;
}

std::string JsonGetString(const std::string& s, const char* key) {
  size_t p = 0;
  if (!JsonFindKey(s, key, p) || p >= s.size() || s[p] != '"') {
    return {};
  }
  std::string out;
  for (size_t i = p + 1; i < s.size(); ++i) {
    if (s[i] == '"' || s[i] == '\\') {
      break;
    }
    out.push_back(s[i]);
  }
  return out;
}

long JsonGetInt(const std::string& s, const char* key, long def = 0) {
  size_t p = 0;
  if (!JsonFindKey(s, key, p)) {
    return def;
  }
  return std::strtol(s.c_str() + p, nullptr, 10);
}

bool JsonGetBool(const std::string& s, const char* key, bool def = false) {
  size_t p = 0;
  if (!JsonFindKey(s, key, p)) {
    return def;
  }
  return s.compare(p, 4, "true") == 0;
}

// One-line JSON request to the server control port (opens a short-lived TCP connection).
bool ServerRequest(const char* cmd, const std::string& extra_json, std::string& out, int timeout_ms) {
  const ServerEndpoint& ep = ServerInfo();
  if (!ep.enabled) {
    return false;
  }
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) {
    return false;
  }
  DWORD tv = static_cast<DWORD>(timeout_ms);
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(ep.ip);
  addr.sin_port = htons(ep.port);
  if (connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
    closesocket(s);
    return false;
  }
  std::string req = std::string("{\"cmd\":\"") + cmd + "\"";
  const char* tok = ServerToken();
  const bool auth_cmd = std::strcmp(cmd, "register") == 0 || std::strcmp(cmd, "auth_salt") == 0 ||
                        std::strcmp(cmd, "login") == 0 || std::strcmp(cmd, "token_login") == 0 ||
                        std::strcmp(cmd, "leaderboard") == 0 || std::strcmp(cmd, "ping") == 0;
  if (tok && !auth_cmd) {
    req += ",\"token\":\"" + std::string(tok) + "\"";
  }
  if (!extra_json.empty()) {
    req += "," + extra_json;
  }
  req += "}\n";
  if (send(s, req.c_str(), static_cast<int>(req.size()), 0) <= 0) {
    closesocket(s);
    return false;
  }
  std::string resp;
  char buf[512];
  while (resp.find('\n') == std::string::npos) {
    const int n = recv(s, buf, sizeof(buf), 0);
    if (n <= 0) {
      break;
    }
    resp.append(buf, n);
  }
  closesocket(s);
  const size_t nl = resp.find('\n');
  if (nl != std::string::npos) {
    resp.resize(nl);
  }
  out = resp;
  return !out.empty();
}

double JsonGetDouble(const std::string& s, const char* key, double def = 0.0) {
  size_t p = 0;
  if (!JsonFindKey(s, key, p)) {
    return def;
  }
  return std::strtod(s.c_str() + p, nullptr);
}

void WriteBe32(u8* base, u32 guest_addr, u32 value);
void WriteBe64(u8* base, u32 guest_addr, u64 value);

// ---------------------------------------------------------------------------
// Online overrides supplied by the launcher / server: party game mode id (0..18) and
// optional sets/legs. The host sends its values with open_lobby; find_lobby returns the
// matched lobby's values to the guest. Both sides apply them to the active match config.
// ---------------------------------------------------------------------------
std::atomic<int> g_online_ovr_mode{-2};
std::atomic<int> g_online_ovr_sets{-1};
std::atomic<int> g_online_ovr_legs{-1};

int EnvInt(const char* name, int def) {
  const char* s = std::getenv(name);
  if (!s || !*s) {
    return def;
  }
  return std::atoi(s);
}

void EnsureOnlineOverridesInit() {
  int expected = -2;
  if (g_online_ovr_mode.compare_exchange_strong(expected, -1)) {
    const int mode = EnvInt("PDC_ONLINE_MODE", -1);
    const int sets = EnvInt("PDC_ONLINE_SETS", -1);
    const int legs = EnvInt("PDC_ONLINE_LEGS", -1);
    g_online_ovr_mode.store(mode >= 0 && mode <= 18 ? mode : -1);
    g_online_ovr_sets.store(sets > 0 && sets <= 99 ? sets : -1);
    g_online_ovr_legs.store(legs > 0 && legs <= 99 ? legs : -1);
  }
}

void SetOnlineOverridesFromResponse(const std::string& resp) {
  const long mode = JsonGetInt(resp, "mode", -1);
  const long sets = JsonGetInt(resp, "sets", 0);
  const long legs = JsonGetInt(resp, "legs", 0);
  g_online_ovr_mode.store(mode >= 0 && mode <= 18 ? static_cast<int>(mode) : -1);
  g_online_ovr_sets.store(sets > 0 && sets <= 99 ? static_cast<int>(sets) : -1);
  g_online_ovr_legs.store(legs > 0 && legs <= 99 ? static_cast<int>(legs) : -1);
  REXLOG_INFO("ONLINE CFG: server overrides mode={} sets={} legs={}", g_online_ovr_mode.load(),
              g_online_ovr_sets.load(), g_online_ovr_legs.load());
}

void OnlineOverridesJson(char* buf, size_t n) {
  EnsureOnlineOverridesInit();
  std::snprintf(buf, n, "\"mode\":%d,\"sets\":%d,\"legs\":%d", g_online_ovr_mode.load(),
                g_online_ovr_sets.load(), g_online_ovr_legs.load());
}

void ApplyOnlineConfigOverrides(u8* base) {
  if (!(ExperimentEnabled() && ServerMode())) {
    return;
  }
  EnsureOnlineOverridesInit();
  const int mode = g_online_ovr_mode.load();
  const int sets = g_online_ovr_sets.load();
  const int legs = g_online_ovr_legs.load();
  if (mode >= 0 && mode <= 18) {
    WriteBe32(base, 0x826A4300, static_cast<u32>(mode));
  }
  if (sets > 0) {
    WriteBe32(base, 0x826A4308, static_cast<u32>(sets));
  }
  if (legs > 0) {
    WriteBe32(base, 0x826A430C, static_cast<u32>(legs));
  }
}

void ApplyOnlineOverridesToGlobals(u8* base) {
  if (!(ExperimentEnabled() && ServerMode())) {
    return;
  }
  EnsureOnlineOverridesInit();
  const int mode = g_online_ovr_mode.load();
  const int sets = g_online_ovr_sets.load();
  const int legs = g_online_ovr_legs.load();
  if (mode >= 0 && mode <= 18) {
    WriteBe32(base, 0x828534FC, static_cast<u32>(mode));
  }
  if (sets > 0) {
    WriteBe32(base, 0x828534BC, static_cast<u32>(sets));
  }
  if (legs > 0) {
    WriteBe32(base, 0x828534B4, static_cast<u32>(legs));
  }
  static int logged_mode = -1, logged_sets = -1, logged_legs = -1;
  if (logged_mode != mode || logged_sets != sets || logged_legs != legs) {
    logged_mode = mode;
    logged_sets = sets;
    logged_legs = legs;
    REXLOG_INFO("ONLINE CFG: applied match overrides mode={} sets={} legs={}", mode, sets, legs);
  }
}

// ---------------------------------------------------------------------------
// Leaderboards: intercept the title's Xam stats enumeration wrappers
// (sub_823BCF70 start, sub_823BD730 enumerate) and feed real server rows in the
// X_USER_STATS_READ_RESULTS buffer format the title's Asura.LB parser expects.
// ---------------------------------------------------------------------------
struct LbRow {
  std::string name;
  u64 xuid = 0;
  u32 wins = 0;
  u32 losses = 0;
  u32 legs_won = 0;
  u32 legs_played = 0;
  u32 lwat = 0;
  double avg = 0.0;
};

struct LbRequestState {
  u32 board = 0;
  std::vector<LbRow> rows;
};

bool ParseLeaderboardRows(const std::string& resp, std::vector<LbRow>& out) {
  const size_t rows_pos = resp.find("\"rows\"");
  if (rows_pos == std::string::npos) {
    return false;
  }
  const size_t lbr = resp.find('[', rows_pos);
  if (lbr == std::string::npos) {
    return false;
  }
  size_t p = lbr + 1;
  while (p < resp.size()) {
    const size_t open = resp.find('{', p);
    if (open == std::string::npos) {
      break;
    }
    const size_t close = resp.find('}', open + 1);
    if (close == std::string::npos) {
      break;
    }
    const std::string obj = resp.substr(open, close - open + 1);
    LbRow r;
    r.name = JsonGetString(obj, "name");
    const std::string xuid = JsonGetString(obj, "xuid");
    if (!xuid.empty()) {
      r.xuid = std::strtoull(xuid.c_str(), nullptr, 16);
    }
    r.wins = static_cast<u32>(JsonGetInt(obj, "wins", 0));
    r.losses = static_cast<u32>(JsonGetInt(obj, "losses", 0));
    r.legs_won = static_cast<u32>(JsonGetInt(obj, "legs_won", 0));
    r.legs_played = static_cast<u32>(JsonGetInt(obj, "legs_played", 0));
    r.lwat = static_cast<u32>(JsonGetInt(obj, "lwat", 0));
    r.avg = JsonGetDouble(obj, "three_dart_avg", 0.0);
    if (!r.name.empty()) {
      out.push_back(std::move(r));
    }
    p = resp.find(',', close);
    if (p == std::string::npos) {
      break;
    }
    ++p;
  }
  return true;
}

std::mutex g_lb_mutex;
std::unordered_map<u32, LbRequestState> g_lb_requests;
u32 g_lb_next_handle = 0x91000001u;

u32 LbColumnsForBoard(u32 board) { return board == 5 ? 5u : 7u; }

u32 FillLeaderboardBuffer(u8* base, u32 buf_addr, u32 buf_size, u32 board,
                          const std::vector<LbRow>& rows) {
  if (buf_addr < 0x10000 || buf_size < 24) {
    return 0;
  }
  const u32 ncols = LbColumnsForBoard(board);
  const u32 max_by_size = (buf_size - 24) / (48 + ncols * 24);
  u32 n = static_cast<u32>(rows.size());
  if (n > 100) n = 100;
  if (n > max_by_size) n = max_by_size;
  const u32 row_stride = 48 + ncols * 24;
  const u32 needed = 8 + 16 + n * row_stride;
  std::memset(base + buf_addr, 0, needed);
  const u32 views_addr = buf_addr + 8;
  const u32 rows_addr = views_addr + 16;
  static const u32 kViewIds[6] = {2, 3, 4, 5, 1, 6};
  WriteBe32(base, buf_addr + 0, 1);           // view count
  WriteBe32(base, buf_addr + 4, views_addr);  // views pointer
  WriteBe32(base, views_addr + 0, kViewIds[board <= 5 ? board : 0]);
  WriteBe32(base, views_addr + 4, n);  // total rows
  WriteBe32(base, views_addr + 8, n);  // rows in this page
  WriteBe32(base, views_addr + 12, rows_addr);
  const u32 cols_area = rows_addr + n * 48;
  for (u32 i = 0; i < n; ++i) {
    const LbRow& r = rows[i];
    // Rows are a contiguous 48-byte array; each row points at its own column block.
    const u32 row = rows_addr + i * 48;
    const u32 cols = cols_area + i * ncols * 24;
    WriteBe64(base, row + 0, r.xuid);
    WriteBe32(base, row + 8, i + 1);
    WriteBe32(base, row + 12, 0);
    const u32 avg100 =
        static_cast<u32>(std::llround((r.avg > 0.0 ? r.avg : 0.0) * 100.0));
    const u64 rating = board == 5 ? r.lwat : avg100;
    WriteBe64(base, row + 16, rating);
    const size_t name_len = r.name.size() < 15 ? r.name.size() : 15;
    std::memcpy(base + row + 24, r.name.data(), name_len);
    base[row + 24 + name_len] = 0;
    WriteBe32(base, row + 40, ncols);
    WriteBe32(base, row + 44, cols);
    u64 values[7] = {};
    if (board == 5) {
      values[0] = r.wins;
      values[1] = static_cast<u64>(r.wins) + r.losses;
      values[2] = r.legs_won;
      values[3] = r.legs_played;
      values[4] = avg100;
    } else {
      // Display field 0 is the row rating (3 dart average / 100); the seven Xam columns
      // fill display fields 1..7. Fields 1 and 2 are unused by the UI callbacks.
      values[0] = 0;
      values[1] = 0;
      values[2] = r.wins;
      values[3] = static_cast<u64>(r.wins) + r.losses;
      values[4] = r.legs_won;
      values[5] = r.legs_played;
      values[6] = r.lwat;
    }
    for (u32 c = 0; c < ncols; ++c) {
      const u32 col = cols + c * 24;
      base[col + 0] = 0;
      base[col + 1] = static_cast<u8>(c + 1);
      base[col + 8] = 2;  // X_USER_DATA_TYPE::INT64
      WriteBe64(base, col + 16, values[c]);
    }
  }
  return needed;
}

SOCKET TcpConnectIpv4(u32 ip, u16 port, int timeout_ms) {
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) {
    return s;
  }
  DWORD tv = static_cast<DWORD>(timeout_ms);
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(ip);
  addr.sin_port = htons(port);
  if (connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
    closesocket(s);
    return INVALID_SOCKET;
  }
  DWORD zero = 0;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&zero), sizeof(zero));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&zero), sizeof(zero));
  return s;
}

std::atomic<bool> g_host_tunnel_stop{false};
std::atomic<u32> g_server_lobby_port{0};
std::atomic<u32> g_server_join_port{0};

// Host side: bridge the relay's lobby port to the title's local listener (127.0.0.1:27010)
// so the title sees the relayed guest as just another TCP client.
void HostTunnelThread(u32 relay_port) {
  const ServerEndpoint& ep = ServerInfo();
  const SOCKET relay = TcpConnectIpv4(ep.ip, static_cast<u16>(relay_port), 3000);
  if (relay == INVALID_SOCKET) {
    REXLOG_INFO("ONLINE SRV: host tunnel could not connect to relay {}:{}", ep.host, relay_port);
    return;
  }
  Sleep(150);  // let the title's own loopback self-connect happen first
  SOCKET local = INVALID_SOCKET;
  for (int i = 0; i < 40 && local == INVALID_SOCKET; ++i) {
    local = TcpConnectIpv4(0x7F000001u, kTitlePort, 300);
    if (local == INVALID_SOCKET) {
      Sleep(50);
    }
  }
  if (local == INVALID_SOCKET) {
    closesocket(relay);
    REXLOG_INFO("ONLINE SRV: host tunnel could not reach local title listener");
    return;
  }
  REXLOG_INFO("ONLINE SRV: host tunnel up (relay port {} <-> 127.0.0.1:{})", relay_port, kTitlePort);
  u64 last_heartbeat = 0;
  bool ok = true;
  while (ok && !g_host_tunnel_stop.load() && g_server_lobby_port.load() == relay_port) {
    const u64 now = GetTickCount64();
    if (now - last_heartbeat >= 2000) {
      last_heartbeat = now;
      std::string resp;
      ServerRequest("heartbeat", "", resp, 1500);
    }
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(relay, &rfds);
    FD_SET(local, &rfds);
    timeval tv{0, 150000};
    const int n = select(0, &rfds, nullptr, nullptr, &tv);
    if (n <= 0) {
      continue;
    }
    auto pump = [](SOCKET from, SOCKET to) -> bool {
      char buf[4096];
      const int r = recv(from, buf, sizeof(buf), 0);
      if (r <= 0) {
        return false;
      }
      int sent = 0;
      while (sent < r) {
        const int w = send(to, buf + sent, r - sent, 0);
        if (w <= 0) {
          return false;
        }
        sent += w;
      }
      return true;
    };
    if (FD_ISSET(relay, &rfds)) {
      ok = ok && pump(relay, local);
    }
    if (ok && FD_ISSET(local, &rfds)) {
      ok = ok && pump(local, relay);
    }
  }
  closesocket(local);
  closesocket(relay);
  REXLOG_INFO("ONLINE SRV: host tunnel closed (relay port {})", relay_port);
}

// X_STORAGE_BUILD_SERVER_PATH (XLiveBase 0x58035), 0x28 bytes.
struct XStorageBuildServerPath {
  be_u32 user_index;
  be_u64 xuid;
  be_u32 storage_location;
  be_u32 storage_location_info_ptr;
  be_u32 storage_location_info_size;
  be_u32 file_name_ptr;
  be_u32 server_path_ptr;
  be_u32 server_path_length_ptr;
};
static_assert(sizeof(XStorageBuildServerPath) == 0x28);

// XLIVEBASE_ASYNC_MESSAGE (argument of async XLiveBase messages), 0x28 bytes.
struct XLiveBaseAsyncMessage {
  be_u32 xlive_async_task_ptr;
  be_u64 current_numerator;
  be_u64 current_denominator;
  be_u64 last_numerator;
  be_u64 last_denominator;
};
static_assert(sizeof(XLiveBaseAsyncMessage) == 0x28);

// XLIVE_ASYNC_TASK, 0x4C bytes.
struct XLiveAsyncTask {
  be_u32 ordinal;
  be_u32 schema_data_ptr;
  be_u32 schema_index;
  be_u32 task_flags;
  be_u32 live_async_task_internal_ptr;
  be_u32 internal_task_size;
  be_u32 marshalled_request_ptr;
  be_u32 marshalled_request_size;
  be_u32 total_wire_buffe_size;
  be_u32 counter;
  be_u32 logon_id;
  be_u32 results_ptr;
  be_u32 results_size;
  u8 wire_buffer[0x14];
  be_u32 overlapped_ptr;
};
static_assert(sizeof(XLiveAsyncTask) == 0x4C);

// X_STORAGE_DOWNLOAD_TO_MEMORY_RESULTS, 0x14 bytes (packed 1).
#pragma pack(push, 1)
struct XStorageDownloadToMemoryResults {
  be_u32 bytes_total;
  be_u64 xuid_owner;
  u8 ft_created[8];
};
#pragma pack(pop)
static_assert(sizeof(XStorageDownloadToMemoryResults) == 0x14);

u32 ReadBe32(const u8* base, u32 guest_addr);
u64 ReadBe64(const u8* base, u32 guest_addr);
void WriteBe32(u8* base, u32 guest_addr, u32 value);
void WriteBe64(u8* base, u32 guest_addr, u64 value);
std::string HexDump(const u8* base, u32 addr, u32 count);

// Set when the online match tick reports a dart result (sub_8237E6C0); used by the
// PDC_ONLINE_SCAN_SCORE diagnostic below.
bool g_match_dart_scored = false;

bool ExperimentEnabled() {
  static const bool enabled = [] { return std::getenv("PDC_ONLINE_EXPERIMENT") != nullptr; }();
  return enabled;
}

// ---------------------------------------------------------------------------
// XGI 0xB0021 (XUserReadStats) synthetic result. The title reads one view, one row and one
// INT64 column back from its results buffer (X_USER_STATS_READ_RESULTS tree).
// ---------------------------------------------------------------------------

constexpr u32 kXgiAppId = 0xFB;
constexpr u32 kXgiMsgReadStats = 0x000B0021;

// Logs the arguments of the XGI session messages the title sends while online.
void LogXgiMessage(u8* base, u32 message, u32 buffer_ptr) {
  if (buffer_ptr < 0x10000) {
    REXLOG_INFO("ONLINE: XGI msg={:#x} ptr={:#x}", message, buffer_ptr);
    return;
  }
  switch (message) {
    case 0x000B0006: {  // XGIUserSetContextEx
      REXLOG_INFO("ONLINE: XGI SetContext user={} ctx_id={:#x} ctx_val={:#x}", ReadBe32(base, buffer_ptr),
                  ReadBe32(base, buffer_ptr + 16), ReadBe32(base, buffer_ptr + 20));
      return;
    }
    case 0x000B0007: {  // XGIUserSetPropertyEx
      const u32 size = ReadBe32(base, buffer_ptr + 20);
      const u32 vptr = ReadBe32(base, buffer_ptr + 24);
      REXLOG_INFO("ONLINE: XGI SetProperty user={} prop_id={:#x} size={} ptr={:#x} val=[{}]",
                  ReadBe32(base, buffer_ptr), ReadBe32(base, buffer_ptr + 16), size, vptr,
                  vptr >= 0x10000 ? HexDump(base, vptr, size < 16 ? size : 16) : "");
      return;
    }
    case 0x000B0010: {  // XSessionCreate
      REXLOG_INFO(
          "ONLINE: XGI XSessionCreate session={:#x} flags={:#x} pub={} priv={} user_xuid={:#x} "
          "info_ptr={:#x} nonce_ptr={:#x}",
          ReadBe32(base, buffer_ptr + 0), ReadBe32(base, buffer_ptr + 4), ReadBe32(base, buffer_ptr + 8),
          ReadBe32(base, buffer_ptr + 12), ReadBe32(base, buffer_ptr + 16),
          ReadBe32(base, buffer_ptr + 20), ReadBe32(base, buffer_ptr + 24));
      const u32 info = ReadBe32(base, buffer_ptr + 20);
      if (info >= 0x10000) {
        REXLOG_INFO("ONLINE:   session_info before [{}]", HexDump(base, info, 0x40));
      }
      const u32 nonce = ReadBe32(base, buffer_ptr + 24);
      if (nonce >= 0x10000) {
        REXLOG_INFO("ONLINE:   nonce before [{}]", HexDump(base, nonce, 8));
      }
      return;
    }
    case 0x000B0011: {  // XSessionDelete
      REXLOG_INFO("ONLINE: XGI XSessionDelete obj={:#x} flags={:#x} nonce={:#x}", ReadBe32(base, buffer_ptr),
                  ReadBe32(base, buffer_ptr + 4), ReadBe32(base, buffer_ptr + 8));
      return;
    }
    case 0x000B0012:
    case 0x000B0013: {  // Join/Leave Local/Remote
      const u32 uid_ptr = ReadBe32(base, buffer_ptr + 8);
      const u32 user_idx_ptr = ReadBe32(base, buffer_ptr + 12);
      REXLOG_INFO("ONLINE: XGI {}Local/Remote obj={:#x} count={} xuid_ptr={:#x} user_idx_ptr={:#x} "
                  "priv_ptr={:#x}",
                  message == 0x000B0012 ? "Join" : "Leave", ReadBe32(base, buffer_ptr),
                  ReadBe32(base, buffer_ptr + 4), uid_ptr, user_idx_ptr,
                  ReadBe32(base, buffer_ptr + 16));
      if (uid_ptr >= 0x10000) {
        REXLOG_INFO("ONLINE:   xuid[0]={:#x} user_idx[0]={}", ReadBe64(base, uid_ptr),
                    user_idx_ptr >= 0x10000 ? ReadBe32(base, user_idx_ptr) : 0);
      }
      return;
    }
    case 0x000B0014:
    case 0x000B0015:
    case 0x000B0018: {
      REXLOG_INFO("ONLINE: XGI msg={:#x} obj={:#x} a2={:#x} a3={:#x}", message,
                  ReadBe32(base, buffer_ptr), ReadBe32(base, buffer_ptr + 4),
                  ReadBe32(base, buffer_ptr + 8));
      return;
    }
    case 0x000B001A: {
      REXLOG_INFO("ONLINE: XGI XSessionArbitrationRegister obj={:#x} flags={:#x} nonce={:#x} dur={} "
                  "res_size={} res_ptr={:#x}",
                  ReadBe32(base, buffer_ptr), ReadBe32(base, buffer_ptr + 4),
                  ReadBe32(base, buffer_ptr + 8), ReadBe32(base, buffer_ptr + 16),
                  ReadBe32(base, buffer_ptr + 20), ReadBe32(base, buffer_ptr + 24));
      return;
    }
    case 0x000B001D: {
      REXLOG_INFO("ONLINE: XGI XSessionGetDetails obj={:#x} size={} ptr={:#x} r1={:#x} r2={:#x} r3={:#x}",
                  ReadBe32(base, buffer_ptr), ReadBe32(base, buffer_ptr + 4),
                  ReadBe32(base, buffer_ptr + 8), ReadBe32(base, buffer_ptr + 12),
                  ReadBe32(base, buffer_ptr + 16), ReadBe32(base, buffer_ptr + 20));
      return;
    }
    case 0x000B001E: {
      REXLOG_INFO("ONLINE: XGI XSessionMigrateHost obj={:#x} info_ptr={:#x} user={}",
                  ReadBe32(base, buffer_ptr), ReadBe32(base, buffer_ptr + 4),
                  ReadBe32(base, buffer_ptr + 8));
      return;
    }
    case 0x000B001B:
    case 0x000B0060: {
      REXLOG_INFO("ONLINE: XGI msg={:#x} user={} num_ids={} ids_ptr={:#x} size={} results={:#x}",
                  message, ReadBe32(base, buffer_ptr), ReadBe32(base, buffer_ptr + 4),
                  ReadBe32(base, buffer_ptr + 8), ReadBe32(base, buffer_ptr + 12),
                  ReadBe32(base, buffer_ptr + 16));
      const u32 ids = ReadBe32(base, buffer_ptr + 8);
      if (ids >= 0x10000) {
        REXLOG_INFO("ONLINE:   ids[{}]", HexDump(base, ids, 8 * (ReadBe32(base, buffer_ptr + 4) < 4 ? ReadBe32(base, buffer_ptr + 4) : 4)));
      }
      return;
    }
    default:
      return;
  }
}

void HandleXgiReadStats(u8* base, u32 buffer_ptr) {
  if (buffer_ptr < 0x10000) {
    return;
  }
  const u32 title_id = ReadBe32(base, buffer_ptr + 0);
  const u32 xuids_count = ReadBe32(base, buffer_ptr + 4);
  const u32 xuids_ptr = ReadBe32(base, buffer_ptr + 8);
  const u32 specs_count = ReadBe32(base, buffer_ptr + 12);
  const u32 specs_ptr = ReadBe32(base, buffer_ptr + 16);
  const u32 results_size = ReadBe32(base, buffer_ptr + 20);
  const u32 results_ptr = ReadBe32(base, buffer_ptr + 24);
  u32 view_id = 0;
  u32 num_cols = 0;
  u32 col0 = 0;
  u32 col1 = 0;
  if (specs_ptr >= 0x10000) {
    view_id = ReadBe32(base, specs_ptr + 0);
    num_cols = ReadBe32(base, specs_ptr + 4);
    const u32 raw0 = ReadBe32(base, specs_ptr + 8);
    col0 = raw0 >> 16;
    col1 = raw0 & 0xFFFF;
  }
  u64 xuid = 0;
  if (xuids_ptr >= 0x10000) {
    std::memcpy(&xuid, base + xuids_ptr, 8);
    xuid = __builtin_bswap64(xuid);
  }
  REXLOG_INFO(
      "ONLINE: XGI XUserReadStats title={} xuids={}/{:#x}({:016X}) specs={}/{:#x} view={:#x} "
      "num_cols={} col0={} col1={} results={:#x}/{}",
      title_id, xuids_count, xuids_ptr, xuid, specs_count, specs_ptr, view_id, num_cols, col0,
      col1, results_ptr, results_size);
  if (results_ptr < 0x10000 || results_size < 0x60) {
    return;
  }
  // Layout: results header (8), view (0x10), row (0x30), column (0x18) -> 0x60.
  u8* r = base + results_ptr;
  std::memset(r, 0, 0x60);
  const u32 results_addr = results_ptr;
  const u32 views_addr = results_addr + 8;
  const u32 rows_addr = results_addr + 8 + 0x10;
  const u32 cols_addr = rows_addr + 0x30;
  WriteBe32(base, results_addr + 0, 1);      // num_views
  WriteBe32(base, results_addr + 4, views_addr);
  WriteBe32(base, views_addr + 0, view_id);  // view_id
  WriteBe32(base, views_addr + 4, 1);        // total_view_rows
  WriteBe32(base, views_addr + 8, 1);        // num_rows
  WriteBe32(base, views_addr + 12, rows_addr);
  WriteBe64(base, rows_addr + 0, xuid ? xuid : PlayerXuid());
  WriteBe32(base, rows_addr + 8, 1);         // rank
  WriteBe64(base, rows_addr + 16, 0);        // i64Rating
  std::memcpy(base + rows_addr + 24, "Player\0\0\0\0\0\0\0\0\0\0", 16);
  WriteBe32(base, rows_addr + 40, 1);        // num_columns
  WriteBe32(base, rows_addr + 44, cols_addr);
  // X_USER_STATS_COLUMN: column_id u16 @0, X_USER_DATA @8 (type @8, value @16).
  const u16 column_id = static_cast<u16>(col0 ? col0 : col1);
  base[cols_addr + 1] = static_cast<u8>(column_id & 0xFF);
  base[cols_addr + 0] = static_cast<u8>(column_id >> 8);
  base[cols_addr + 8] = 2;                   // X_USER_DATA_TYPE::INT64
  WriteBe64(base, cols_addr + 16, 0);
  REXLOG_INFO("ONLINE:   wrote synthetic stats (column_id={})", column_id);
}

u32 CallSdkExport(PPCContext& ctx, rex::kernel::ExportModule module, u32 ordinal, u8* base, u64 r3,
                  u64 r4, u64 r5, u64 r6 = 0) {
  const u64 saved_r3 = ctx.r3.u64;
  const u64 saved_r4 = ctx.r4.u64;
  const u64 saved_r5 = ctx.r5.u64;
  const u64 saved_r6 = ctx.r6.u64;
  const u64 saved_lr = ctx.lr;
  ctx.r3.u64 = r3;
  ctx.r4.u64 = r4;
  ctx.r5.u64 = r5;
  ctx.r6.u64 = r6;
  const auto* entry = rex::kernel::FindByOrdinal(module, static_cast<u16>(ordinal));
  u32 result = kXErrorInvalidParameter;
  if (entry && entry->fn) {
    entry->fn(ctx, base);
    result = ctx.r3.u32;
  }
  ctx.r3.u64 = saved_r3;
  ctx.r4.u64 = saved_r4;
  ctx.r5.u64 = saved_r5;
  ctx.r6.u64 = saved_r6;
  ctx.lr = saved_lr;
  return result;
}

// ---------------------------------------------------------------------------
// XNetQosLookup (XAM 0x46): the SDK stubs this out and leaves the title's XNQOS block
// unwritten. Allocate it via XamAlloc and report every target as contacted/complete.
// ---------------------------------------------------------------------------

constexpr u32 kOrdinalXamAlloc = 0x1EA;
constexpr u32 kOrdinalXamFree = 0x1EC;
constexpr u32 kOrdinalKeSetEvent = 0x9D;
constexpr u32 kOrdinalNetDllXNetQosLookup = 0x46;
constexpr u32 kOrdinalNetDllXNetQosRelease = 0x48;

u32 g_our_qos_blocks[16] = {};
int g_our_qos_count = 0;

bool TakeQosBlock(u32 addr) {
  for (int i = 0; i < g_our_qos_count; ++i) {
    if (g_our_qos_blocks[i] == addr) {
      g_our_qos_blocks[i] = g_our_qos_blocks[--g_our_qos_count];
      return true;
    }
  }
  return false;
}

void WriteBe16(u8* base, u32 addr, u32 value) {
  base[addr] = static_cast<u8>(value >> 8);
  base[addr + 1] = static_cast<u8>(value);
}

u32 HandleQosLookup(PPCContext& ctx, u8* base) {
  const u32 caller = ctx.r3.u32;
  const u32 num_remote = ctx.r4.u32;
  const u32 remote_ptrs = ctx.r5.u32;
  const u32 session_ptrs = ctx.r6.u32;
  const u32 key_ptrs = ctx.r7.u32;
  const u32 num_gateways = ctx.r8.u32;
  const u32 gateways = ctx.r9.u32;
  const u32 service_ids = ctx.r10.u32;
  const u32 sp = ctx.r1.u32;
  const u32 probes_count = ReadBe32(base, sp + 84);
  const u32 bits_per_second = ReadBe32(base, sp + 92);
  const u32 flags = ReadBe32(base, sp + 100);
  const u32 event_handle = ReadBe32(base, sp + 108);
  const u32 qos_ptr = ReadBe32(base, sp + 116);
  REXLOG_INFO(
      "ONLINE: XNetQosLookup caller={} remote={} gateways={} probes={} bps={} flags={:#x} "
      "event={:#x} qos_ptr={:#x} remote_ptrs={:#x} sessions={:#x} keys={:#x} gw={:#x} svc={:#x}",
      caller, num_remote, num_gateways, probes_count, bits_per_second, flags, event_handle,
      qos_ptr, remote_ptrs, session_ptrs, key_ptrs, gateways, service_ids);
  for (u32 i = 0; i < num_remote && i < 4; ++i) {
    if (remote_ptrs >= 0x10000) {
      const u32 p = ReadBe32(base, remote_ptrs + i * 4);
      if (p >= 0x10000) {
        REXLOG_INFO("ONLINE:   remote[{}] XNADDR [{}]", i, HexDump(base, p, 0x24));
      }
    }
    if (session_ptrs >= 0x10000) {
      const u32 p = ReadBe32(base, session_ptrs + i * 4);
      if (p >= 0x10000) {
        REXLOG_INFO("ONLINE:   session[{}] [{}]", i, HexDump(base, p, 8));
      }
    }
    if (key_ptrs >= 0x10000) {
      const u32 p = ReadBe32(base, key_ptrs + i * 4);
      if (p >= 0x10000) {
        REXLOG_INFO("ONLINE:   key[{}] [{}]", i, HexDump(base, p, 16));
      }
    }
  }
  if (qos_ptr < 0x10000) {
    return 0x80070057u;
  }
  const u32 count = num_remote + num_gateways;
  if (count == 0 || count > 64) {
    return 0x80070057u;
  }
  const u32 size = 0x20 + 0x18 * count;
  WriteBe32(base, qos_ptr, 0);
  const u32 alloc_result = CallSdkExport(ctx, rex::kernel::ExportModule::kXAM, kOrdinalXamAlloc,
                                         base, 0, size, qos_ptr);
  const u32 qos_addr = ReadBe32(base, qos_ptr);
  if (alloc_result != 0 || qos_addr < 0x10000) {
    REXLOG_WARN("ONLINE:   XamAlloc failed res={:#x}", alloc_result);
    return 0x80004005u;
  }
  if (g_our_qos_count < 16) {
    g_our_qos_blocks[g_our_qos_count++] = qos_addr;
  }
  WriteBe32(base, qos_addr + 0, count);
  WriteBe32(base, qos_addr + 4, 0);  // count_pending
  for (u32 i = 0; i < count; ++i) {
    const u32 info = qos_addr + 8 + i * 0x18;
    base[info + 0] = 0x01 | 0x02;  // XNET_XNQOSINFO_COMPLETE | TARGET_CONTACTED
    base[info + 1] = 0;
    WriteBe16(base, info + 2, probes_count ? probes_count : 1);  // probes_xmit
    WriteBe16(base, info + 4, probes_count);                      // probes_recv
    WriteBe16(base, info + 6, 0);                                 // data_len
    WriteBe32(base, info + 8, 0);                                 // data_ptr
    WriteBe16(base, info + 12, 10);                               // rtt_min
    WriteBe16(base, info + 14, 10);                               // rtt_med
    WriteBe32(base, info + 16, 5u * 1024 * 1024);                 // up_bits_per_sec
    WriteBe32(base, info + 20, 5u * 1024 * 1024);                 // down_bits_per_sec
  }
  if (event_handle) {
    CallSdkExport(ctx, rex::kernel::ExportModule::kXboxkrnl, kOrdinalKeSetEvent, base,
                  event_handle, 0, 0);
  }
  REXLOG_INFO("ONLINE:   qos block at {:#x} count={}", qos_addr, count);
  return 0;
}

u32 ForwardToSdk(u32 ordinal, PPCContext& ctx, u8* base) {
  const auto* entry = rex::kernel::FindByOrdinal(rex::kernel::ExportModule::kXAM,
                                                 static_cast<u16>(ordinal));
  if (entry && entry->fn) {
    entry->fn(ctx, base);
    return ctx.r3.u32;
  }
  return kXErrorInvalidParameter;
}

u32 ReadBe32(const u8* base, u32 guest_addr) {
  if (guest_addr < 0x1000) {
    return 0;
  }
  u32 value = 0;
  std::memcpy(&value, base + guest_addr, sizeof(value));
  return __builtin_bswap32(value);
}

u64 ReadBe64(const u8* base, u32 guest_addr) {
  if (guest_addr < 0x1000) {
    return 0;
  }
  u64 value = 0;
  std::memcpy(&value, base + guest_addr, sizeof(value));
  return __builtin_bswap64(value);
}

void WriteBe32(u8* base, u32 guest_addr, u32 value) {
  if (guest_addr < 0x1000) {
    return;
  }
  value = __builtin_bswap32(value);
  std::memcpy(base + guest_addr, &value, sizeof(value));
}

void WriteBe64(u8* base, u32 guest_addr, u64 value) {
  if (guest_addr < 0x1000) {
    return;
  }
  value = __builtin_bswap64(value);
  std::memcpy(base + guest_addr, &value, sizeof(value));
}

// Reads a big-endian UTF-16 string from guest memory. Returns empty on unreadable input.
std::string ReadGuestWide(u8* base, u32 guest_addr, size_t max_units = 128) {
  std::string out;
  if (guest_addr < 0x10000) {
    return out;
  }
  const u8* p = base + guest_addr;
  for (size_t i = 0; i < max_units; ++i) {
    const u16 unit = static_cast<u16>((p[i * 2] << 8) | p[i * 2 + 1]);
    if (!unit) {
      break;
    }
    if (unit < 0x20 || unit > 0x7E) {
      out.push_back('?');
    } else {
      out.push_back(static_cast<char>(unit));
    }
  }
  return out;
}

// Reads a narrow ASCII/UTF-8 guest string (NUL-terminated, truncated at max_len).
std::string ReadGuestCString(u8* base, u32 guest_addr, u32 max_len = 128) {
  std::string out;
  if (guest_addr < 0x10000) {
    return out;
  }
  for (u32 i = 0; i < max_len; ++i) {
    const u8 c = base[guest_addr + i];
    if (!c) {
      break;
    }
    out.push_back(static_cast<char>(c >= 0x20 && c < 0x7F ? c : '?'));
  }
  return out;
}

// Writes a UTF-16BE string plus terminator. Returns the number of code units including the
// terminator, or 0 when the destination is null.
u32 WriteGuestWide(u8* base, u32 guest_addr, const std::string& text, u32 capacity_units) {
  if (guest_addr < 0x10000 || capacity_units == 0) {
    return 0;
  }
  u8* p = base + guest_addr;
  const u32 count = static_cast<u32>(text.size());
  const u32 written = count + 1 <= capacity_units ? count : capacity_units - 1;
  for (u32 i = 0; i < written; ++i) {
    p[i * 2] = 0;
    p[i * 2 + 1] = static_cast<u8>(text[i]);
  }
  p[written * 2] = 0;
  p[written * 2 + 1] = 0;
  return written + 1;
}

void DumpOverlapped(const char* tag, u8* base, u32 overlapped_ptr) {
  if (overlapped_ptr < 0x10000) {
    return;
  }
  REXLOG_INFO(
      "ONLINE:   overlapped({}) @{:#x}: result={:#x} len={} ctx={:#x} event={:#x} routine={:#x} "
      "routine_ctx={:#x} ext={:#x}",
      tag, overlapped_ptr, ReadBe32(base, overlapped_ptr + 0), ReadBe32(base, overlapped_ptr + 4),
      ReadBe32(base, overlapped_ptr + 8), ReadBe32(base, overlapped_ptr + 12),
      ReadBe32(base, overlapped_ptr + 16), ReadBe32(base, overlapped_ptr + 20),
      ReadBe32(base, overlapped_ptr + 24));
}

void CompleteOverlapped(PPCContext& ctx, u8* base, u32 overlapped_ptr, u32 result,
                        u32 extended_error = 0, u32 length = 0) {
  // XMsgCompleteIORequest(overlapped, result, extended_error, length)
  DumpOverlapped("before", base, overlapped_ptr);
  const u64 saved_r3 = ctx.r3.u64;
  const u64 saved_r4 = ctx.r4.u64;
  const u64 saved_r5 = ctx.r5.u64;
  const u64 saved_r6 = ctx.r6.u64;
  ctx.r3.u64 = overlapped_ptr;
  ctx.r4.u64 = result;
  ctx.r5.u64 = extended_error;
  ctx.r6.u64 = length;
  ForwardToSdk(kOrdinalXMsgCompleteIORequest, ctx, base);
  ctx.r3.u64 = saved_r3;
  ctx.r4.u64 = saved_r4;
  ctx.r5.u64 = saved_r5;
  ctx.r6.u64 = saved_r6;
  DumpOverlapped("after", base, overlapped_ptr);
}

// File storage state kept across calls so downloads can serve what was uploaded / configured.
constexpr u32 kTitleId = 0x4F4707D1;
constexpr u32 kFacilityPerTitle = 2;
constexpr u32 kFacilityPerUserTitle = 3;

std::string FormatGuestServerPath(u32 facility, u64 xuid, const std::string& filename) {
  char buf[256];
  if (facility == kFacilityPerTitle) {
    std::snprintf(buf, sizeof(buf), "//title.%08x/t:%08x/%s", kTitleId, kTitleId,
                  filename.c_str());
  } else if (facility == kFacilityPerUserTitle) {
    std::snprintf(buf, sizeof(buf), "//tuser.%08x/u:%016llx/%08x/%s", kTitleId,
                  static_cast<unsigned long long>(xuid), kTitleId, filename.c_str());
  } else {
    return {};
  }
  return buf;
}

// ---------------------------------------------------------------------------
// XLiveBase message handlers
// ---------------------------------------------------------------------------

u32 HandleStorageBuildServerPath(u8* base, u32 buffer_ptr) {
  if (buffer_ptr < 0x10000) {
    return kXErrorInvalidParameter;
  }
  auto* args = reinterpret_cast<XStorageBuildServerPath*>(base + buffer_ptr);
  const u32 user_index = args->user_index;
  u64 xuid = args->xuid;
  const u32 storage_location = args->storage_location;
  const u32 info_ptr = args->storage_location_info_ptr;
  const u32 info_size = args->storage_location_info_size;
  const u32 file_name_ptr = args->file_name_ptr;
  const u32 server_path_ptr = args->server_path_ptr;
  const u32 server_path_length_ptr = args->server_path_length_ptr;
  const std::string file_name = ReadGuestWide(base, file_name_ptr);
  const u32 capacity = server_path_length_ptr ? ReadBe32(base, server_path_length_ptr) : 0;
  REXLOG_INFO(
      "ONLINE: XStorageBuildServerPath user={} xuid={:016X} location={} info={:#x}/{:#x} "
      "file='{}' path_ptr={:#x} len_ptr={:#x} cap={}",
      user_index, xuid, storage_location, info_ptr, info_size, file_name, server_path_ptr,
      server_path_length_ptr, capacity);
  if (xuid == 0) {
    xuid = PlayerXuid();
  }
  const std::string guest_path = FormatGuestServerPath(storage_location, xuid, file_name);
  if (guest_path.empty()) {
    REXLOG_WARN("ONLINE:   unsupported storage facility {}", storage_location);
    return kXErrorSuccess;
  }
  const u32 required = static_cast<u32>(guest_path.size()) + 1;
  if (server_path_ptr) {
    // Some titles pass the buffer capacity in *len_ptr, others pass 0.
    u32 write_capacity = capacity ? capacity : 520;
    if (write_capacity < required) {
      REXLOG_WARN("ONLINE:   capacity {} < required {}", write_capacity, required);
      if (server_path_length_ptr) {
        WriteBe32(base, server_path_length_ptr, required);
      }
      return 0x80070057u;  // X_E_INVALIDARG
    }
    WriteGuestWide(base, server_path_ptr, guest_path, write_capacity);
    REXLOG_INFO("ONLINE:   wrote '{}' to {:#x}", guest_path, server_path_ptr);
  }
  if (server_path_length_ptr) {
    WriteBe32(base, server_path_length_ptr, required);
  }
  REXLOG_INFO("ONLINE:   server path '{}' len={}", guest_path, required);
  return kXErrorSuccess;
}

u32 HandleStorageDownloadToMemory(u8* base, u32 buffer_ptr, u32& extended_error,
                                  u32& overlapped_length) {
  extended_error = 0;
  overlapped_length = 0;
  if (buffer_ptr < 0x10000) {
    return kXErrorInvalidParameter;
  }
  auto* msg = reinterpret_cast<XLiveBaseAsyncMessage*>(base + buffer_ptr);
  const u32 task_ptr = msg->xlive_async_task_ptr;
  if (task_ptr < 0x10000) {
    REXLOG_WARN("ONLINE: XStorageDownloadToMemory: null task");
    return kXErrorInvalidParameter;
  }
  auto* task = reinterpret_cast<XLiveAsyncTask*>(base + task_ptr);
  const u32 request_ptr = task->marshalled_request_ptr;
  const u32 request_size = task->marshalled_request_size;
  const u32 results_ptr = task->results_ptr;
  const u32 results_size = task->results_size;
  REXLOG_INFO(
      "ONLINE: XStorageDownloadToMemory task={:#x} ordinal={:#x} schema_idx={:#x} "
      "req={:#x}/{} results={:#x}/{}/ov={:#x}",
      task_ptr, static_cast<u32>(task->ordinal), static_cast<u32>(task->schema_index), request_ptr,
      request_size, results_ptr, results_size, static_cast<u32>(task->overlapped_ptr));

  if (request_ptr < 0x10000 || request_size < 16) {
    return kXErrorInvalidParameter;
  }
  REXLOG_INFO("ONLINE:   req[{}]", HexDump(base, request_ptr, request_size < 160 ? request_size : 160));
  const u32 user_index = ReadBe32(base, request_ptr + 0);
  const u32 path_len = ReadBe32(base, request_ptr + 4);
  const std::string server_path = ReadGuestWide(base, request_ptr + 8, path_len ? path_len : 1);
  const u32 after_path = 8 + path_len * 2;
  const u32 buffer_size = after_path + 4 <= request_size ? ReadBe32(base, request_ptr + after_path) : 0;
  const u32 download_buffer =
      after_path + 8 <= request_size ? ReadBe32(base, request_ptr + after_path + 4) : 0;
  REXLOG_INFO(
      "ONLINE:   download user={} path_len={} path='{}' buffer_size={} buffer_addr={:#x}",
      user_index, path_len, server_path, buffer_size, download_buffer);

  if (results_ptr >= 0x10000 && results_size >= sizeof(XStorageDownloadToMemoryResults)) {
    std::memset(base + results_ptr, 0, sizeof(XStorageDownloadToMemoryResults));
    auto* results = reinterpret_cast<XStorageDownloadToMemoryResults*>(base + results_ptr);
    results->xuid_owner = PlayerXuid();
  }

  // PDC_ONLINE_DL: "zeros" -> successful download of zero-filled data,
  //                "notfound" (default) -> proper X_ONLINE_E_STORAGE_FILE_NOT_FOUND.
  const char* mode = std::getenv("PDC_ONLINE_DL");
  const bool zeros = mode && std::strcmp(mode, "zeros") == 0;
  REXLOG_INFO("ONLINE:   results pre: bytes_total={} xuid={:016X} ft={:016X}", [&] {
    if (results_ptr < 0x10000) return 0u;
    return ReadBe32(base, results_ptr);
  }(), [&] {
    if (results_ptr < 0x10000) return 0ull;
    u64 v = 0;
    std::memcpy(&v, base + results_ptr + 4, 8);
    return __builtin_bswap64(v);
  }(), [&] {
    if (results_ptr < 0x10000) return 0ull;
    const u32 hi = ReadBe32(base, results_ptr + 12);
    const u32 lo = ReadBe32(base, results_ptr + 16);
    return (static_cast<u64>(hi) << 32) | lo;
  }());
  if (zeros) {
    if (download_buffer >= 0x10000 && buffer_size > 0 &&
        download_buffer + buffer_size <= 0x90000000) {
      std::memset(base + download_buffer, 0, buffer_size);
    }
    if (results_ptr >= 0x10000 && results_size >= sizeof(XStorageDownloadToMemoryResults)) {
      auto* results = reinterpret_cast<XStorageDownloadToMemoryResults*>(base + results_ptr);
      results->bytes_total = buffer_size;
      results->xuid_owner = PlayerXuid();
      // X_FILETIME: high_part then low_part. Use 2026-01-01 as a plausible timestamp.
      const u64 ft = 0x01DC4570F0000000ull;
      results->ft_created[0] = static_cast<u8>(ft >> 56);
      results->ft_created[1] = static_cast<u8>(ft >> 48);
      results->ft_created[2] = static_cast<u8>(ft >> 40);
      results->ft_created[3] = static_cast<u8>(ft >> 32);
      results->ft_created[4] = static_cast<u8>(ft >> 24);
      results->ft_created[5] = static_cast<u8>(ft >> 16);
      results->ft_created[6] = static_cast<u8>(ft >> 8);
      results->ft_created[7] = static_cast<u8>(ft);
    }
    overlapped_length = buffer_size;
    REXLOG_INFO("ONLINE:   -> zeros success (bytes_total={})", buffer_size);
    return kXErrorSuccess;
  }
  extended_error = 0x8015C004u;  // X_ONLINE_E_STORAGE_FILE_NOT_FOUND
  REXLOG_INFO("ONLINE:   -> file not found (extended={:#x})", extended_error);
  return 0x80004005u;  // X_ERROR_FUNCTION_FAILED
}

u32 HandleFriendsCreateEnumerator(u8* base, u32 task_ptr, u32 args_list_ptr) {
  (void)task_ptr;
  if (args_list_ptr < 0x10000) {
    return kXErrorInvalidParameter;
  }
  auto read_arg_ptr = [&](u32 index) -> u32 {
    return static_cast<u32>(ReadBe64(base, args_list_ptr + index * 0x10 + 8));
  };
  const u32 user_idx_ptr = read_arg_ptr(0);
  const u32 start_idx_ptr = read_arg_ptr(1);
  const u32 amount_ptr = read_arg_ptr(2);
  const u32 buffer_ptr = read_arg_ptr(3);
  const u32 handle_ptr = read_arg_ptr(4);
  const u32 user_index = user_idx_ptr >= 0x10000 ? ReadBe32(base, user_idx_ptr) : 0;
  const u32 start_index = start_idx_ptr >= 0x10000 ? ReadBe32(base, start_idx_ptr) : 0;
  const u32 amount = amount_ptr >= 0x10000 ? ReadBe32(base, amount_ptr) : 0;
  REXLOG_INFO(
      "ONLINE: XFriendsCreateEnumerator user={} start={} amount={} buffer_ptr={:#x} "
      "handle_ptr={:#x}",
      user_index, start_index, amount, buffer_ptr, handle_ptr);
  constexpr u32 kFriendItemSize = 0xC4;  // sizeof(X_ONLINE_FRIEND)
  const char* mode = std::getenv("PDC_ONLINE_FRIENDS");
  if (mode && std::strcmp(mode, "ok") == 0) {
    const u32 handle = 0xF9000001u;
    if (buffer_ptr >= 0x10000) {
      WriteBe32(base, buffer_ptr, amount * kFriendItemSize);
    }
    if (handle_ptr >= 0x10000) {
      WriteBe32(base, handle_ptr, handle);
    }
    REXLOG_INFO("ONLINE:   -> fake handle {:#x} buffer_size={}", handle, amount * kFriendItemSize);
    return kXErrorSuccess;
  }
  REXLOG_INFO("ONLINE:   -> not supported yet (X_E_FAIL)");
  return 0x80004005u;  // X_ERROR_FUNCTION_FAILED
}

// ---------------------------------------------------------------------------
// XGI 0xB001C (XSessionSearchEx) — log the search, and with PDC_ONLINE_SEARCH=fake write one
// synthetic session into the caller's results buffer.
// ---------------------------------------------------------------------------

constexpr u32 kXgiMsgSessionSearchEx = 0x000B001C;

std::string HexDump(const u8* base, u32 addr, u32 count) {
  std::string out;
  if (addr < 0x10000) {
    return out;
  }
  char hex[4];
  for (u32 i = 0; i < count; ++i) {
    std::snprintf(hex, sizeof(hex), "%02X", base[addr + i]);
    out += hex;
  }
  return out;
}

// ---------------------------------------------------------------------------
// Local LIVE session directory: a host instance writes the session info it was
// given by XSessionCreate (0xB0010, host flag) into a shared file; a searching
// instance reads it back and returns it as a search result. Two windows on one
// machine can then "discover" each other.
// ---------------------------------------------------------------------------

std::string SessionDirectoryFile() {
  const char* dir = std::getenv("PDC_ONLINE_DIR");
  std::string d;
  if (dir && *dir) {
    d = dir;
  } else {
    const char* temp = std::getenv("TEMP");
    d = std::string(temp && *temp ? temp : ".") + "\\pdc_protour_live";
  }
  return d + "\\host.txt";
}

bool WriteLiveHostSession(const u8* info60, u64 xuid, const std::string& name) {
  const std::string path = SessionDirectoryFile();
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) {
    REXLOG_WARN("ONLINE: could not write session directory {}", path);
    return false;
  }
  std::fprintf(f, "time=%lld\nxuid=%016llx\nname=%s\ninfo=", static_cast<long long>(std::time(nullptr)),
               static_cast<unsigned long long>(xuid), name.c_str());
  for (int i = 0; i < 60; ++i) {
    std::fprintf(f, "%02X", info60[i]);
  }
  std::fprintf(f, "\n");
  std::fclose(f);
  REXLOG_INFO("ONLINE: wrote session directory {}", path);
  return true;
}

bool ReadLiveHostSession(u8* info60, u64& xuid, std::string& name) {
  std::FILE* f = std::fopen(SessionDirectoryFile().c_str(), "rb");
  if (!f) {
    return false;
  }
  char line[512];
  long long stamp = 0;
  std::string infohex;
  while (std::fgets(line, sizeof(line), f)) {
    if (std::strncmp(line, "time=", 5) == 0) {
      stamp = std::atoll(line + 5);
    } else if (std::strncmp(line, "xuid=", 5) == 0) {
      xuid = std::strtoull(line + 5, nullptr, 16);
    } else if (std::strncmp(line, "name=", 5) == 0) {
      name = line + 5;
      while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) {
        name.pop_back();
      }
    } else if (std::strncmp(line, "info=", 5) == 0) {
      infohex = line + 5;
    }
  }
  std::fclose(f);
  if (infohex.size() < 120) {
    return false;
  }
  const long long now = static_cast<long long>(std::time(nullptr));
  if (now - stamp > 300) {
    return false;
  }
  auto hexval = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return 0;
  };
  for (int i = 0; i < 60; ++i) {
    info60[i] = static_cast<u8>((hexval(infohex[i * 2]) << 4) | hexval(infohex[i * 2 + 1]));
  }
  return true;
}

void HandleXgiSessionCreate(u8* base, u32 buffer_ptr) {
  if (buffer_ptr < 0x10000) {
    return;
  }
  const u32 flags = ReadBe32(base, buffer_ptr + 4);
  const u32 info_ptr = ReadBe32(base, buffer_ptr + 20);
  const u32 nonce_ptr = ReadBe32(base, buffer_ptr + 24);
  const bool host = (flags & 1) != 0;
  if (!host || info_ptr < 0x10000) {
    // Join-side XSessionCreate (or invalid host info): this process is a guest now, so the
    // NetDll_connect relay redirect must not be skipped because this process hosted earlier.
    g_local_is_host = false;
    return;
  }
  // Build a plausible host XSESSION_INFO: XNKID, XNADDR (loopback: on one machine both
  // windows reach each other over 127.0.0.1), XNKEY. XNADDR is at +8, XNKEY at +0x2C.
  u64 seed = static_cast<u64>(std::time(nullptr)) ^ (PlayerXuid() * 0x9E3779B97F4A7C15ull);
  auto next = [&seed]() {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
  };
  u8 info[60] = {};
  auto put32 = [&info](int off, u32 v) {
    info[off + 0] = static_cast<u8>(v >> 24);
    info[off + 1] = static_cast<u8>(v >> 16);
    info[off + 2] = static_cast<u8>(v >> 8);
    info[off + 3] = static_cast<u8>(v);
  };
  auto put16 = [&info](int off, u32 v) {
    info[off + 0] = static_cast<u8>(v >> 8);
    info[off + 1] = static_cast<u8>(v);
  };
  for (int i = 0; i < 8; i += 4) {
    put32(i, static_cast<u32>(next()));
  }
  const u32 ip = AdvertiseIp();
  put32(8, ip);
  put32(12, ip);
  put16(16, 3074);
  const u64 xuid = PlayerXuid();
  info[18] = 0x02;
  info[19] = 0x00;
  for (int i = 0; i < 4; ++i) {
    info[20 + i] = static_cast<u8>(xuid >> (24 - i * 8));
  }
  info[24] = 0x01;
  for (int i = 0; i < 16; ++i) {
    info[0x2C + i] = static_cast<u8>(next() & 0xFF);
  }
  std::memcpy(base + info_ptr, info, 60);
  if (nonce_ptr >= 0x10000) {
    const u64 nonce = next();
    WriteBe64(base, nonce_ptr, nonce);
  }
  REXLOG_INFO("ONLINE: XGI XSessionCreate host: filled session info at {:#x} [{}]", info_ptr,
              HexDump(base, info_ptr, 60));
  WriteLiveHostSession(info, PlayerXuid(), PlayerName());
  g_local_is_host = true;
  g_server_join_port.store(0);
  EnsureDiscoveryThread();
  {
    std::lock_guard<std::mutex> lk(g_disc_mutex);
    std::memset(&g_host_packet, 0, sizeof(g_host_packet));
    std::memcpy(g_host_packet.magic, "PDCD", 4);
    g_host_packet.kind = 0;
    g_host_packet.port = kTitlePort;
    g_host_packet.xuid = PlayerXuid();
    std::memcpy(g_host_packet.info, info, 60);
    std::strncpy(g_host_packet.name, PlayerName().c_str(), sizeof(g_host_packet.name) - 1);
    g_host_announce = true;
  }
  REXLOG_INFO("ONLINE LAN: announcing session at {}.{}.{}.{}:{} as '{}'", (ip >> 24) & 0xFF,
              (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF, kTitlePort, PlayerName());
  if (ServerMode()) {
    std::string resp;
    char extra[96];
    OnlineOverridesJson(extra, sizeof(extra));
    if (ServerRequest("open_lobby", extra, resp)) {
      const long relay_port = JsonGetInt(resp, "relay_port", 0);
      if (JsonGetBool(resp, "ok", false) && relay_port > 0) {
        g_server_lobby_port.store(static_cast<u32>(relay_port));
        g_server_lobby_id.store(static_cast<u32>(JsonGetInt(resp, "lobby_id", 0)));
        g_host_tunnel_stop.store(false);
        REXLOG_INFO("ONLINE SRV: lobby {} opened on server (relay port {}, extra [{}])",
                    g_server_lobby_id.load(), relay_port, extra);
        std::thread(HostTunnelThread, static_cast<u32>(relay_port)).detach();
      } else {
        REXLOG_INFO("ONLINE SRV: open_lobby failed: {}", resp);
      }
    } else {
      REXLOG_INFO("ONLINE SRV: server unreachable (open_lobby)");
    }
  }
}

void HandleXgiSessionDelete(u8* base, u32 buffer_ptr) {
  if (buffer_ptr < 0x10000) {
    return;
  }
  g_local_is_host = false;
  g_server_join_port.store(0);
  g_server_lobby_id.store(0);
  {
    std::lock_guard<std::mutex> lk(g_disc_mutex);
    g_host_announce = false;
  }
  if (ServerMode() && g_server_lobby_port.load() != 0) {
    g_host_tunnel_stop.store(true);
    g_server_lobby_port.store(0);
    std::string resp;
    ServerRequest("close_lobby", "", resp);
    REXLOG_INFO("ONLINE SRV: lobby closed");
  }
  const std::string path = SessionDirectoryFile();
  std::remove(path.c_str());
  REXLOG_INFO("ONLINE: XGI XSessionDelete: removed session directory {}", path);
}

// XGI 0xB0025 XSessionWriteStats / 0xB0026 XSessionFlushStats: the title sends a 24-byte
// 8-byte-aligned struct { u32 session_obj; u32 pad; u64 xuid; u32 num_views; u32 views_ptr }
// with buffer_length=24. The stock SDK handler asserts buffer_length == 20 (packed(4) layout),
// which aborts the process right after a match ends. Accept the message synchronously (the
// stock handler just returns X_E_SUCCESS too).
bool IsXgiSessionStatsMsg(u32 message) {
  return message == 0x000B0025 || message == 0x000B0026;
}

void LogXgiSessionStatsMsg(u8* base, u32 message, u32 buffer_ptr, u32 buffer_length) {
  if (!std::getenv("PDC_ONLINE_TRACE") || buffer_ptr < 0x10000) {
    REXLOG_INFO("ONLINE: XGI session-stats msg=0x{:08X} len={} buf={:#x}", message, buffer_length,
                buffer_ptr);
    return;
  }
  REXLOG_INFO(
      "ONLINE: XGI session-stats msg=0x{:08X} len={} obj={:#x} xuid={:#x} num_views={} views_ptr={:#x}",
      message, buffer_length, ReadBe32(base, buffer_ptr), ReadBe64(base, buffer_ptr + 8),
      ReadBe32(base, buffer_ptr + 16), ReadBe32(base, buffer_ptr + 20));
  const u32 views_ptr = ReadBe32(base, buffer_ptr + 20);
  if (message == 0x000B0025 && views_ptr >= 0x10000) {
    REXLOG_INFO("ONLINE:   views[{}]", HexDump(base, views_ptr, 0x60));
  }
}

void BuildSessionInfo(u8* info, u32 ip, u64 xuid, u64 seed) {
  std::memset(info, 0, 60);
  auto next = [&seed]() {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
  };
  for (int i = 0; i < 8; i += 4) {
    const u32 v = static_cast<u32>(next());
    info[i + 0] = static_cast<u8>(v >> 24);
    info[i + 1] = static_cast<u8>(v >> 16);
    info[i + 2] = static_cast<u8>(v >> 8);
    info[i + 3] = static_cast<u8>(v);
  }
  auto put32 = [info](int off, u32 v) {
    info[off + 0] = static_cast<u8>(v >> 24);
    info[off + 1] = static_cast<u8>(v >> 16);
    info[off + 2] = static_cast<u8>(v >> 8);
    info[off + 3] = static_cast<u8>(v);
  };
  put32(8, ip);   // XNADDR.ina
  put32(12, ip);  // XNADDR.inaOnline
  info[16] = 0x0C;
  info[17] = 0x02;  // wPortOnline = 3074
  info[18] = 0x02;
  info[19] = 0x00;
  for (int i = 0; i < 4; ++i) {
    info[20 + i] = static_cast<u8>(xuid >> (24 - i * 8));
  }
  info[24] = 0x01;
  for (int i = 0; i < 16; ++i) {
    info[0x2C + i] = static_cast<u8>(next() & 0xFF);
  }
}

void HandleXgiSessionSearchEx(u8* base, u32 buffer_ptr) {
  if (buffer_ptr < 0x10000) {
    return;
  }
  const u32 proc_index = ReadBe32(base, buffer_ptr + 0);
  const u32 user_index = ReadBe32(base, buffer_ptr + 4);
  const u32 num_results = ReadBe32(base, buffer_ptr + 8);
  const u32 props_ctx = ReadBe32(base, buffer_ptr + 12);
  const u32 num_props = props_ctx >> 16;
  const u32 num_ctx = props_ctx & 0xFFFF;
  const u32 props_ptr = ReadBe32(base, buffer_ptr + 16);
  const u32 ctx_ptr = ReadBe32(base, buffer_ptr + 20);
  const u32 results_size = ReadBe32(base, buffer_ptr + 24);
  const u32 results_ptr = ReadBe32(base, buffer_ptr + 28);
  const u32 num_users = ReadBe32(base, buffer_ptr + 32);
  REXLOG_INFO(
      "ONLINE: XGI XSessionSearchEx proc={} user={} num_results={} num_props={} num_ctx={} "
      "props={:#x} ctx={:#x} results={:#x}/{} num_users={}",
      proc_index, user_index, num_results, num_props, num_ctx, props_ptr, ctx_ptr, results_ptr,
      results_size, num_users);
  if (props_ptr >= 0x10000) {
    REXLOG_INFO("ONLINE:   props [{}]", HexDump(base, props_ptr, num_props * 24));
  }
  if (ctx_ptr >= 0x10000) {
    REXLOG_INFO("ONLINE:   ctx   [{}]", HexDump(base, ctx_ptr, num_ctx * 8));
  }
  // Find a host, in order: local session directory (same-PC), explicit join-by-IP
  // (PDC_ONLINE_HOST=ip[:port]), LAN UDP broadcast discovery, then optional
  // PDC_ONLINE_SEARCH=fake synthetic session.
  u8 host_info[60] = {};
  u64 host_xuid = 0;
  std::string host_name;
  const char* source = nullptr;
  if (ServerMode()) {
    std::string resp;
    bool found = false;
    if (ServerRequest("find_lobby", "", resp)) {
      const long relay_port = JsonGetInt(resp, "relay_port", 0);
      found = JsonGetBool(resp, "ok", false) && JsonGetBool(resp, "found", false) && relay_port > 0;
      if (found) {
        const std::string hname = JsonGetString(resp, "host_name");
        const std::string hxuid = JsonGetString(resp, "host_xuid");
        const u64 pxuid = hxuid.empty() ? 0 : std::strtoull(hxuid.c_str(), nullptr, 16);
        const ServerEndpoint& ep = ServerInfo();
        BuildSessionInfo(host_info, ep.ip, pxuid,
                         static_cast<u64>(std::time(nullptr)) ^
                             (static_cast<u64>(relay_port) * 0x9E3779B97F4A7C15ull));
        host_xuid = pxuid;
        host_name = hname.empty() ? "Host" : hname;
        g_server_join_port.store(static_cast<u32>(relay_port));
        g_server_lobby_id.store(static_cast<u32>(JsonGetInt(resp, "lobby_id", 0)));
        SetOnlineOverridesFromResponse(resp);
        g_local_is_host = false;  // this process is joining as a guest, even if it hosted earlier
        source = "server";
        REXLOG_INFO("ONLINE SRV: matched lobby {} host='{}' relay_port={} cfg(mode={},sets={},legs={})",
                    JsonGetInt(resp, "lobby_id", 0), host_name, relay_port,
                    g_online_ovr_mode.load(), g_online_ovr_sets.load(), g_online_ovr_legs.load());
        pdcui::OnMatchFound();
      }
    } else {
      REXLOG_INFO("ONLINE SRV: server unreachable (find_lobby)");
    }
    if (!found) {
      g_server_join_port.store(0);
      g_server_lobby_id.store(0);
      REXLOG_INFO("ONLINE SRV: no open lobby - 0 results");
      return;
    }
  } else if (ReadLiveHostSession(host_info, host_xuid, host_name)) {
    source = "local-dir";
  }
  if (!source && !ServerMode()) {
    const char* join = std::getenv("PDC_ONLINE_HOST");
    if (join && *join) {
      char ipstr[64] = {};
      size_t n = 0;
      while (join[n] && join[n] != ':' && n + 1 < sizeof(ipstr)) {
        ipstr[n] = join[n];
        ++n;
      }
      u32 ip = 0;
      if (ParseIpv4(ipstr, ip)) {
        BuildSessionInfo(host_info, ip, 0,
                         static_cast<u64>(std::time(nullptr)) ^ (ip * 0x9E3779B97F4A7C15ull));
        host_xuid = 0;
        host_name = "Host";
        source = "join-by-ip";
      } else {
        REXLOG_INFO("ONLINE: PDC_ONLINE_HOST='{}' is not an IPv4 address", join);
      }
    }
  }
  if (!source && !ServerMode()) {
    DiscoveryPacket dp{};
    if (LanLookupHost(dp, 4000, 900)) {
      std::memcpy(host_info, dp.info, 60);
      host_xuid = dp.xuid;
      host_name.assign(dp.name, strnlen(dp.name, sizeof(dp.name)));
      source = "lan";
    }
  }
  const char* mode = std::getenv("PDC_ONLINE_SEARCH");
  const bool fake = !ServerMode() && mode && std::strcmp(mode, "fake") == 0;
  if (!source && !fake) {
    REXLOG_INFO("ONLINE: XSessionSearchEx: no host found (local dir / join-by-ip / LAN) — 0 results");
    return;
  }
  if (results_ptr < 0x10000 || results_size < 0x64) {
    return;
  }
  std::memset(base + results_ptr, 0, 0x200 < results_size ? 0x200 : results_size);
  const u32 header_addr = results_ptr;
  const u32 result_addr = results_ptr + 8;
  const u32 ctx_dst = result_addr + 0x5C;
  const u32 props_dst = ctx_dst + num_ctx * 8;
  WriteBe32(base, header_addr + 0, 1);              // search_results_count
  WriteBe32(base, header_addr + 4, result_addr);    // search_results_ptr
  // XSESSION_SEARCHRESULT: XSESSION_INFO (0x3C) + slot counts + props/ctx.
  if (source) {
    std::memcpy(base + result_addr, host_info, 60);
    REXLOG_INFO("ONLINE:   using {} host session xuid={:016X} name='{}' info=[{}]", source, host_xuid,
                host_name, HexDump(base, result_addr, 60));
  } else {
    static const u8 kSessionId[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    std::memcpy(base + result_addr + 0, kSessionId, 8);
    // XNADDR @8: ina, inaOnline, wPortOnline, abEnet[6], abOnline[20]
    WriteBe32(base, result_addr + 8, 0x0A000001u);   // ina = 10.0.0.1
    WriteBe32(base, result_addr + 12, 0x0A000001u);  // inaOnline = 10.0.0.1
    WriteBe32(base, result_addr + 16, 3074u << 16);  // wPortOnline (BE u16 at +16)
    static const u8 kMac[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::memcpy(base + result_addr + 18, kMac, 6);
    static const u8 kOnline[20] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06};
    std::memcpy(base + result_addr + 24, kOnline, 20);
    for (u32 i = 0; i < 16; ++i) {
      base[result_addr + 0x2C + i] = static_cast<u8>(0x10 + i);  // keyExchangeKey
    }
  }
  WriteBe32(base, result_addr + 0x3C, 1);  // open_public_slots
  WriteBe32(base, result_addr + 0x40, 0);  // open_private_slots
  WriteBe32(base, result_addr + 0x44, 1);  // filled_public_slots
  WriteBe32(base, result_addr + 0x48, 0);  // filled_private_slots
  WriteBe32(base, result_addr + 0x4C, num_props);
  WriteBe32(base, result_addr + 0x50, num_ctx);
  WriteBe32(base, result_addr + 0x54, props_dst);
  WriteBe32(base, result_addr + 0x58, ctx_dst);
  if (ctx_ptr >= 0x10000 && num_ctx) {
    std::memcpy(base + ctx_dst, base + ctx_ptr, num_ctx * 8);
  }
  if (props_ptr >= 0x10000 && num_props) {
    std::memcpy(base + props_dst, base + props_ptr, num_props * 24);
  }
  REXLOG_INFO("ONLINE:   wrote search result ({}) result={:#x} ctx={:#x} props={:#x}",
              source ? source : "fake", result_addr, ctx_dst, props_dst);
}

u32 HandleXLiveBase(u32 message, u32 buffer_ptr, u32 buffer_length, u8* base,
                    u32& extended_error, u32& overlapped_length) {
  extended_error = 0;
  overlapped_length = 0;
  char dump[3 * 16 + 1] = {};
  if (buffer_ptr >= 0x1000 && message != 0x0005800E) {
    size_t pos = 0;
    for (u32 off = 0; off < 64 && pos + 4 < sizeof(dump); off += 4) {
      pos += static_cast<size_t>(std::snprintf(dump + pos, sizeof(dump) - pos, "%08X ",
                                               ReadBe32(base, buffer_ptr + off)));
    }
  }
  if (message != 0x0005800E) {
    REXLOG_INFO("ONLINE: XLIVEBASE msg=0x{:08X} ptr=0x{:08X} len=0x{:X} data=[{}]", message,
                buffer_ptr, buffer_length, dump);
  }

  switch (message) {
    case 0x00058004:  // XLiveBaseGetLogonId
      if (buffer_ptr >= 0x1000) {
        WriteBe32(base, buffer_ptr, 1);
      }
      return kXErrorSuccess;
    case 0x00058006:  // XLiveBaseGetNatType -> XONLINE_NAT_OPEN
      if (buffer_ptr >= 0x1000) {
        WriteBe32(base, buffer_ptr, 1);
      }
      return kXErrorSuccess;
    case 0x0005800E:  // XUserMuteListQuery: nobody is muted (second arg is the out value)
      if (buffer_length >= 0x10000) {
        WriteBe32(base, buffer_length, 0);
      }
      return kXErrorSuccess;
    case 0x00058035:  // XStorageBuildServerPath
      return HandleStorageBuildServerPath(base, buffer_ptr);
    case 0x00058020:  // XFriendsCreateEnumerator (sync, args: task, argument list)
      return HandleFriendsCreateEnumerator(base, buffer_ptr, buffer_length);
    case 0x00050009:  // XStorageDownloadToMemory
      return HandleStorageDownloadToMemory(base, buffer_ptr, extended_error, overlapped_length);
    default:
      return kXErrorSuccess;
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// Sign-in: report user 0 as signed in to Xbox LIVE (only with PDC_ONLINE_EXPERIMENT).
// ---------------------------------------------------------------------------

REX_HOOK_RAW(__imp__XamUserGetSigninState) {
  if (!ExperimentEnabled()) {
    ForwardToSdk(kOrdinalXamUserGetSigninState, ctx, base);
    return;
  }
  ctx.r3.u64 = ctx.r3.u32 == 0 ? kSignedInToLive : 0;
}

REX_HOOK_RAW(__imp__XamUserGetSigninInfo) {
  if (!ExperimentEnabled()) {
    ForwardToSdk(kOrdinalXamUserGetSigninInfo, ctx, base);
    return;
  }
  const u32 user_index = ctx.r3.u32;
  const u32 info_ptr = ctx.r5.u32;
  if (!info_ptr) {
    ctx.r3.u64 = kXErrorInvalidParameter;
    return;
  }
  u8* info = base + info_ptr;
  std::memset(info, 0, 40);
  if (user_index != 0) {
    ctx.r3.u64 = kXErrorNoSuchUser;
    return;
  }
  WriteBe64(base, info_ptr, PlayerXuid());
  WriteBe32(base, info_ptr + 12, kSignedInToLive);
  // X_USER_SIGNIN_INFO::name is a narrow 16-byte string at offset 24 (not UTF-16).
  const std::string& name = PlayerName();
  const u32 n = name.size() < 15 ? static_cast<u32>(name.size()) : 15u;
  for (u32 i = 0; i < n; ++i) {
    base[info_ptr + 24 + i] = static_cast<u8>(name[i]);
  }
  base[info_ptr + 24 + n] = 0;
  ctx.r3.u64 = kXErrorSuccess;
}

REX_HOOK_RAW(__imp__XamUserCheckPrivilege) {
  if (!ExperimentEnabled()) {
    ForwardToSdk(kOrdinalXamUserCheckPrivilege, ctx, base);
    return;
  }
  const u32 user_index = ctx.r3.u32;
  const u32 out_ptr = ctx.r5.u32;
  if (user_index != 0 && user_index != 0xFF) {
    ctx.r3.u64 = kXErrorNoSuchUser;
    return;
  }
  if (!out_ptr) {
    ctx.r3.u64 = kXErrorInvalidParameter;
    return;
  }
  WriteBe32(base, out_ptr, 1);
  ctx.r3.u64 = kXErrorSuccess;
}

constexpr u32 kOrdinalXamUserGetXUID = 0x020A;
constexpr u32 kOrdinalXamUserGetGamerTag = 0x020C;
constexpr u32 kOrdinalXamUserGetName = 0x020E;

REX_HOOK_RAW(__imp__XamUserGetXUID) {
  const u32 user_index = ctx.r3.u32;
  const u32 xuid_ptr = ctx.r5.u32;
  if (!ExperimentEnabled() || user_index != 0 || xuid_ptr < 0x10000) {
    ForwardToSdk(kOrdinalXamUserGetXUID, ctx, base);
    return;
  }
  WriteBe64(base, xuid_ptr, PlayerXuid());
  ctx.r3.u64 = kXErrorSuccess;
}

REX_HOOK_RAW(__imp__XamUserGetGamerTag) {
  const u32 user_index = ctx.r3.u32;
  const u32 buffer = ctx.r4.u32;
  const u32 buffer_len = ctx.r5.u32;
  if (!ExperimentEnabled() || user_index != 0 || buffer < 0x10000) {
    ForwardToSdk(kOrdinalXamUserGetGamerTag, ctx, base);
    return;
  }
  WriteGuestWide(base, buffer, PlayerName(), buffer_len < 16 ? buffer_len : 16);
  ctx.r3.u64 = kXErrorSuccess;
}

REX_HOOK_RAW(__imp__XamUserGetName) {
  const u32 user_index = ctx.r3.u32;
  const u32 buffer = ctx.r4.u32;
  const u32 buffer_len = ctx.r5.u32;
  if (!ExperimentEnabled() || user_index != 0 || buffer < 0x10000) {
    ForwardToSdk(kOrdinalXamUserGetName, ctx, base);
    return;
  }
  const std::string& name = PlayerName();
  const u32 n = buffer_len ? (name.size() < buffer_len - 1 ? static_cast<u32>(name.size()) : buffer_len - 1) : 0;
  for (u32 i = 0; i < n; ++i) {
    base[buffer + i] = static_cast<u8>(name[i]);
  }
  if (buffer_len) {
    base[buffer + n] = 0;
  }
  ctx.r3.u64 = kXErrorSuccess;
}

// ---------------------------------------------------------------------------
// Diagnostic state trace: dumps the title's online state machine globals every
// few frames (sampled from XamInputGetState, which the input loop calls).
// Enable with PDC_ONLINE_TRACE=1.
// ---------------------------------------------------------------------------

void TraceOnlineState(u8* base) {
  static bool enabled = std::getenv("PDC_ONLINE_TRACE") != nullptr;
  if (!enabled) {
    return;
  }
  // One-time vtable dump (PDC_ONLINE_DUMP_VT=1): match object vtable 0x82107324 and friends.
  if (std::getenv("PDC_ONLINE_DUMP_VT") != nullptr) {
    static bool vtdumped = false;
    if (!vtdumped) {
      vtdumped = true;
      for (u32 a = 0x821072E0u; a < 0x821073A0u; a += 0x10u) {
        REXLOG_INFO("ONLINE VT: {:#x}: {}", a, HexDump(base, a, 0x10));
      }
      for (u32 a = 0x820F6940u; a < 0x820F6980u; a += 0x10u) {
        REXLOG_INFO("ONLINE VT: {:#x}: {}", a, HexDump(base, a, 0x10));
      }
      const u32 consts[] = {0x8207AF80u, 0x8207AFA0u, 0x8207AFC0u, 0x8207AFE0u, 0x8207B000u,
                            0x8207B020u, 0x820E5BF0u, 0x820E5E10u, 0x820E6700u, 0x826A8270u};
      for (u32 a : consts) {
        REXLOG_INFO("ONLINE VT: {:#x}: {}", a, HexDump(base, a, 0x20));
      }
    }
  }
  // One-time scan of the loaded title image for pointers to interesting online functions.
  if (std::getenv("PDC_ONLINE_SCAN") != nullptr) {
    static bool scanned = false;
    if (!scanned) {
      scanned = true;
      const u32 targets[] = {0x82215460u, 0x82219860u, 0x8220DE50u, 0x8220DDD0u, 0x8232D8D8u,
                             0x82370210u, 0x82336A00u, 0x8233F890u};
      for (u32 addr = 0x82000000u; addr < 0x82880000u; addr += 4u) {
        const u32 v = ReadBe32(base, addr);
        for (u32 t : targets) {
          if (v == t) {
            REXLOG_INFO("ONLINE SCAN: {:#x} -> {:#x} [{}]", addr, v,
                        HexDump(base, addr >= 0x20 ? addr - 0x10 : 0, 0x28));
          }
        }
      }
      REXLOG_INFO("ONLINE SCAN: done");
      for (u32 a = 0x82113B00u; a < 0x82114300u; a += 0x40u) {
        REXLOG_INFO("ONLINE TBL: {:#x}: {}", a, HexDump(base, a, 0x40));
      }
      // Title notification pump table (sub_822B5318) at 0x826A5698: {id, cb1, cb2}.
      for (u32 a = 0x826A5600u; a < 0x826A5A00u; a += 0x20u) {
        REXLOG_INFO("ONLINE NTF: {:#x}: {}", a, HexDump(base, a, 0x20));
      }
      const u32 main_handle = ReadBe32(base, 0x828559B0);
      REXLOG_INFO("ONLINE NTF: main handle at 0x828559B0 = {:#x}", main_handle);
    }
  }
  // Experimental: force the dialog's "connection complete" gate (state 5 -> 6) to see how the
  // rest of the join state machine behaves.
  if (std::getenv("PDC_ONLINE_FORCE_CONNECT") != nullptr) {
    const u32 ustate = ReadBe32(base, 0x826BC298);
    const u32 join = ReadBe32(base, 0x8284F90C);
    if (ustate == 5 && join >= 0x10000 && ReadBe32(base, join + 216) == 2) {
      const u32 uo = ReadBe32(base, 0x8285510C);
      if (uo >= 0x10000 && ReadBe32(base, uo + 48) == 1 && base[0x826BC1FC] == 0) {
        WriteBe32(base, uo + 48, 4);
        base[0x826BC1FC] = 1;
        REXLOG_INFO("ONLINE: forced connect gate ([uobj+48]=4, uflag=1)");
      }
    }
  }
  // Fast change log of the online UI state machine and join object.
  {
    const u32 ustate = ReadBe32(base, 0x826BC298);
    const u32 upend = ReadBe32(base, 0x826BC24C);
    const u32 utgt = ReadBe32(base, 0x826BC294);
    const u32 join = ReadBe32(base, 0x8284F90C);
    const u32 gsel = ReadBe32(base, 0x826BC22C);
    const u32 uo = ReadBe32(base, 0x8285510C);
    const u32 uflag = base[0x826BC1FC];
    u32 jstep = 0, jh = 0, g44 = 0, g8 = 0, gcount = 0, uo48 = 0;
    if (join >= 0x10000) {
      jstep = ReadBe32(base, join + 216);
      jh = ReadBe32(base, join + 0);
    }
    if (gsel >= 0x10000) {
      g44 = base[gsel + 44];
      g8 = ReadBe32(base, gsel + 8);
      gcount = ReadBe32(base, gsel + 120);
    }
    if (uo >= 0x10000) {
      uo48 = ReadBe32(base, uo + 48);
    }
    struct LastFields {
      u32 ustate, upend, utgt, jstep, jh, gsel, g44, g8, gcount, uo48, uflag, uo;
      bool valid;
    };
    static LastFields last = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, false};
    if (!last.valid || last.ustate != ustate || last.upend != upend || last.utgt != utgt ||
        last.jstep != jstep || last.jh != jh || last.gsel != gsel || last.g44 != g44 ||
        last.g8 != g8 || last.gcount != gcount || last.uo48 != uo48 || last.uflag != uflag ||
        last.uo != uo) {
      last = {ustate, upend, utgt, jstep, jh, gsel, g44, g8, gcount, uo48, uflag, uo, true};
      REXLOG_INFO(
          "ONLINE CHG: ustate={} upend={} utgt={} jstep={} jh={:#x} gsel={:#x} g44={} g8={:#x} "
          "gcount={} uo=0x{:x} uo48={} uflag={}",
          ustate, upend, utgt, jstep, jh, gsel, g44, g8, gcount, uo, uo48, uflag);
    }
  }
  static u32 counter = 0;
  if ((++counter % 15) != 0) {
    return;
  }
  const u32 join = ReadBe32(base, 0x8284F90C);
  const u32 gsel = ReadBe32(base, 0x826BC22C);
  u32 jstep = 0, jres = 0, jovr = 0, jovx = 0, j180 = 0, jh = 0, j212 = 0;
  if (join >= 0x10000) {
    jstep = ReadBe32(base, join + 216);
    jres = ReadBe32(base, join + 184);
    jovr = ReadBe32(base, join + 152);
    jovx = ReadBe32(base, join + 176);
    j180 = base[join + 180];
    jh = ReadBe32(base, join + 0);
    j212 = ReadBe32(base, join + 212);
  }
  REXLOG_INFO(
      "ONLINE TRACE: conn={} prog={} b28_0={} g24={} g26={} sess={:#x} dlFin={} dlPend={} res56={:#x} "
      "ovRes={:#x} ovLen={} g0={} g1={} g2={} g3={} g4={} g5={} join={:#x} jstep={} jres={:#x} "
      "jovr={:#x} jovx={:#x} j180={} jh={:#x} j212={:#x} gsel={:#x} ustate={} utimer={} uobj={:#x} "
      "uflag={} vt20={:#x} vt44={:#x}",
      ReadBe32(base, 0x826BB4E8), ReadBe32(base, 0x82855AE0), base[0x82855ADC], base[0x8285C85C],
      base[0x8285C85E], ReadBe32(base, 0x826CE394), base[0x826A7C24], base[0x826A7C25],
      ReadBe32(base, 0x826A7C20), ReadBe32(base, 0x826A7C04), ReadBe32(base, 0x826A7C08),
      ReadBe32(base, 0x8285C844), ReadBe32(base, 0x8285C848), ReadBe32(base, 0x8285C84C),
      ReadBe32(base, 0x8285C850), ReadBe32(base, 0x8285C854), ReadBe32(base, 0x8285C858), join,
      jstep, jres, jovr, jovx, j180, jh, j212, gsel, ReadBe32(base, 0x826BC298), [&] {
        const u32 bits = ReadBe32(base, 0x826BC1F4);
        float f = 0;
        std::memcpy(&f, &bits, 4);
        return f;
      }(), ReadBe32(base, 0x8285510C), base[0x826BC1FC], [&] { const u32 uo = ReadBe32(base, 0x8285510C); if (uo < 0x10000) return 0u; const u32 vt = ReadBe32(base, uo); if (vt < 0x10000) return 0u; return ReadBe32(base, vt + 20); }(), [&] { const u32 uo = ReadBe32(base, 0x8285510C); if (uo < 0x10000) return 0u; const u32 vt = ReadBe32(base, uo); if (vt < 0x10000) return 0u; return ReadBe32(base, vt + 44); }());
  // Online match sync module globals (dispatcher sub_8233F890): T8 state block at +0,
  // TA store at +0x24, tick at +0x28; received T9 record at 0x82856664.
  REXLOG_INFO("ONLINE MX: t8[{}] t9[{}]", HexDump(base, 0x8286B40C, 0x40),
              HexDump(base, 0x82856664, 0x10));
  // Diagnostic PDC_ONLINE_SCAN_SCORE=1: once a dart result has been reported, find candidate
  // score variables (301/501/701) in committed writable memory and log every change they make.
  if (std::getenv("PDC_ONLINE_SCAN_SCORE") != nullptr) {
    struct ScoreWatch {
      int state = 0;
      std::vector<u32> addrs;
      std::vector<u32> vals;
    };
    static ScoreWatch watch;
    if (watch.state == 0 && g_match_dart_scored) {
      u64 committed = 0;
      for (u64 ga = 0; ga < 0x100000000ull && watch.addrs.size() < 2000;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(base + ga, &mbi, sizeof(mbi)) == 0) {
          break;
        }
        const u64 rbase = static_cast<u64>(reinterpret_cast<u8*>(mbi.BaseAddress) - base);
        const u64 rsize = mbi.RegionSize;
        const u64 rend = rbase + rsize;
        const bool writable = (mbi.State == MEM_COMMIT) &&
                              (mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY |
                                              PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) &&
                              !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS));
        if (writable) {
          committed += rsize;
          for (u64 a = (rbase + 3) & ~3ull; a + 4 <= rend && watch.addrs.size() < 2000; a += 4) {
            const u32 v = ReadBe32(base, static_cast<u32>(a));
            bool hit = (v == 301 || v == 501 || v == 701);
            const u32 fv = ReadBe32(base, static_cast<u32>(a));
            float f = 0;
            std::memcpy(&f, &fv, 4);
            if (!hit && (f == 301.0f || f == 501.0f || f == 701.0f)) {
              hit = true;
            }
            if (hit) {
              watch.addrs.push_back(static_cast<u32>(a));
              watch.vals.push_back(v);
              REXLOG_INFO("ONLINE SCORE: candidate {:#x} = {:#x} f={}", a, v, f);
            }
          }
        }
        if (rend <= ga) {
          break;
        }
        ga = rend;
      }
      watch.state = 1;
      REXLOG_INFO("ONLINE SCORE: scan done, {} candidates ({} MB writable)", watch.addrs.size(),
                  committed >> 20);
    } else if (watch.state == 1) {
      for (size_t i = 0; i < watch.addrs.size(); ++i) {
        const u32 v = ReadBe32(base, watch.addrs[i]);
        if (v != watch.vals[i]) {
          float f = 0;
          std::memcpy(&f, &v, 4);
          REXLOG_INFO("ONLINE SCORE: CHG {:#x}: {:#x} -> {:#x} f={}", watch.addrs[i],
                      watch.vals[i], v, f);
          watch.vals[i] = v;
        }
      }
    }
  }
}

REX_HOOK_RAW(__imp__XamInputGetState) {
  const u32 user_index = ctx.r3.u32;
  const u32 state_ptr = ctx.r5.u32;
  ForwardToSdk(kOrdinalXamInputGetState, ctx, base);
  // Launcher "Skip intro to main menu": the boot logo FMVs are skipped by the
  // sub_822AA268 hook below. Once the title screen is ready, pulse A for a few polls so the
  // title's own transition runs and lands on the main menu (then stop for good).
  if (std::getenv("PDC_SKIP_INTRO") != nullptr && user_index == 0 && state_ptr >= 0x10000) {
    static int auto_pulse_frames = 0;
    static DWORD last_pulse_tick = 0;
    static bool auto_start_done = false;
    const bool menu_loaded = base[0x828562D8] != 0;  // main menu loaded flag
    if (menu_loaded) {
      auto_start_done = true;
      auto_pulse_frames = 0;
    } else if (!auto_start_done && base[0x8285D0C8] != 0) {  // title screen ready
      const DWORD now = GetTickCount();
      if (auto_pulse_frames == 0 && (last_pulse_tick == 0 || now - last_pulse_tick >= 6000)) {
        last_pulse_tick = now;
        auto_pulse_frames = 8;
      }
    }
    if (!auto_start_done && auto_pulse_frames > 0) {
      --auto_pulse_frames;
      WriteBe32(base, state_ptr, ReadBe32(base, state_ptr) + 1);
      const u16 buttons = static_cast<u16>((base[state_ptr + 4] << 8) | base[state_ptr + 5]);
      const u16 next = static_cast<u16>(buttons | 0x1000);  // X_INPUT_GAMEPAD_A
      base[state_ptr + 4] = static_cast<u8>(next >> 8);
      base[state_ptr + 5] = static_cast<u8>(next & 0xFF);
    }
  }
  // Clear the title's pad state while our in-game hub is open (the ImGui dialog itself
  // still receives host keyboard/mouse and XInput through the UI system).
  if (pdcui::IsOpen() && state_ptr >= 0x10000) {
    for (u32 i = 4; i < 16; ++i) {
      base[state_ptr + i] = 0;
    }
  }
  if (ExperimentEnabled() && ServerMode()) {
    PumpOnlineUiAction(ctx);
  }
  if (ExperimentEnabled()) {
    TraceOnlineState(base);
  }
}

// ---------------------------------------------------------------------------
// XLIVEBASE (app 0xFC) message handling.
// ---------------------------------------------------------------------------

REX_HOOK_RAW(__imp__XMsgInProcessCall) {
  const u32 app = ctx.r3.u32;
  const u32 message = ctx.r4.u32;
  const u32 arg1 = ctx.r5.u32;
  const u32 arg2 = ctx.r6.u32;
  if (ExperimentEnabled() && app == kXLiveBaseAppId) {
    if (message != 0x0005800E) {
      REXLOG_INFO("ONLINE: XMsgInProcessCall msg=0x{:08X} caller lr={:#x}", message, ctx.lr);
    }
    u32 extended_error = 0;
    u32 overlapped_length = 0;
    ctx.r3.u64 = HandleXLiveBase(message, arg1, arg2, base, extended_error, overlapped_length);
    return;
  }
  if (ExperimentEnabled() && app == kXgiAppId && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE: XMsgInProcessCall XGI msg=0x{:08X} lr={:#x}", message, ctx.lr);
    LogXgiMessage(base, message, arg1);
  }
  ForwardToSdk(kOrdinalXMsgInProcessCall, ctx, base);
}

REX_HOOK_RAW(__imp__XMsgStartIORequest) {
  const u32 app = ctx.r3.u32;
  const u32 message = ctx.r4.u32;
  const u32 overlapped_ptr = ctx.r5.u32;
  const u32 buffer_ptr = ctx.r6.u32;
  const u32 buffer_length = ctx.r7.u32;
  if (ExperimentEnabled()) {
    REXLOG_INFO("ONLINE: XMsgStartIORequest app=0x{:08X} msg=0x{:08X} overlapped=0x{:08X} lr={:#x}", app,
                message, overlapped_ptr, ctx.lr);
  }
  if (ExperimentEnabled() && app == kXgiAppId && message == kXgiMsgReadStats) {
    HandleXgiReadStats(base, buffer_ptr);
  }
  if (ExperimentEnabled() && app == kXgiAppId && message == kXgiMsgSessionSearchEx) {
    HandleXgiSessionSearchEx(base, buffer_ptr);
  }
  if (ExperimentEnabled() && app == kXgiAppId && message == 0x000B0010) {
    HandleXgiSessionCreate(base, buffer_ptr);
  }
  if (ExperimentEnabled() && app == kXgiAppId && message == 0x000B0011) {
    HandleXgiSessionDelete(base, buffer_ptr);
  }
  if (ExperimentEnabled() && app == kXgiAppId && std::getenv("PDC_ONLINE_TRACE")) {
    LogXgiMessage(base, message, buffer_ptr);
  }
  if (ExperimentEnabled() && app == kXgiAppId && IsXgiSessionStatsMsg(message)) {
    LogXgiSessionStatsMsg(base, message, buffer_ptr, buffer_length);
    if (overlapped_ptr) {
      CompleteOverlapped(ctx, base, overlapped_ptr, 0, 0, 0);
    }
    ctx.r3.u64 = 0;
    return;
  }
  if (ExperimentEnabled() && app == kXLiveBaseAppId) {
    REXLOG_INFO("ONLINE: XMsgStartIORequest caller lr={:#x}", ctx.lr);
    u32 extended_error = 0;
    u32 overlapped_length = 0;
    const u32 result =
        HandleXLiveBase(message, buffer_ptr, buffer_length, base, extended_error, overlapped_length);
    REXLOG_INFO("ONLINE:   handle result=0x{:08X} ext=0x{:08X} len={}", result, extended_error,
                overlapped_length);
    if (overlapped_ptr) {
      CompleteOverlapped(ctx, base, overlapped_ptr, result, extended_error, overlapped_length);
    }
    // The title's XDK wrapper expects S_OK (>= 0) when the async request was accepted; it returns
    // ERROR_IO_PENDING (997) to its own callers and polls the overlapped block.
    ctx.r3.u64 = result;
    return;
  }
  ForwardToSdk(kOrdinalXMsgStartIORequest, ctx, base);
  // The XDK wrappers expect S_OK (>= 0) when an async request is accepted and then poll the
  // overlapped block; the stock SDK returns X_ERROR_IO_PENDING instead.
  if (overlapped_ptr && ctx.r3.u32 == kXErrorIoPending) {
    ctx.r3.u64 = kXErrorSuccess;
  }
}

REX_HOOK_RAW(__imp__XMsgStartIORequestEx) {
  const u32 app = ctx.r3.u32;
  const u32 message = ctx.r4.u32;
  const u32 overlapped_ptr = ctx.r5.u32;
  const u32 buffer_ptr = ctx.r6.u32;
  const u32 buffer_length = ctx.r7.u32;
  if (ExperimentEnabled()) {
    REXLOG_INFO("ONLINE: XMsgStartIORequestEx app=0x{:08X} msg=0x{:08X} overlapped=0x{:08X}", app,
                message, overlapped_ptr);
  }
  if (ExperimentEnabled() && app == kXgiAppId && message == kXgiMsgReadStats) {
    HandleXgiReadStats(base, buffer_ptr);
  }
  if (ExperimentEnabled() && app == kXgiAppId && message == kXgiMsgSessionSearchEx) {
    HandleXgiSessionSearchEx(base, buffer_ptr);
  }
  if (ExperimentEnabled() && app == kXgiAppId && message == 0x000B0010) {
    HandleXgiSessionCreate(base, buffer_ptr);
  }
  if (ExperimentEnabled() && app == kXgiAppId && message == 0x000B0011) {
    HandleXgiSessionDelete(base, buffer_ptr);
  }
  if (ExperimentEnabled() && app == kXgiAppId && std::getenv("PDC_ONLINE_TRACE")) {
    LogXgiMessage(base, message, buffer_ptr);
  }
  if (ExperimentEnabled() && app == kXgiAppId && IsXgiSessionStatsMsg(message)) {
    LogXgiSessionStatsMsg(base, message, buffer_ptr, buffer_length);
    if (overlapped_ptr) {
      CompleteOverlapped(ctx, base, overlapped_ptr, 0, 0, 0);
    }
    ctx.r3.u64 = 0;
    return;
  }
  if (ExperimentEnabled() && app == kXLiveBaseAppId) {
    REXLOG_INFO("ONLINE: XMsgStartIORequest caller lr={:#x}", ctx.lr);
    u32 extended_error = 0;
    u32 overlapped_length = 0;
    const u32 result =
        HandleXLiveBase(message, buffer_ptr, buffer_length, base, extended_error, overlapped_length);
    REXLOG_INFO("ONLINE:   handle result=0x{:08X} ext=0x{:08X} len={}", result, extended_error,
                overlapped_length);
    if (overlapped_ptr) {
      CompleteOverlapped(ctx, base, overlapped_ptr, result, extended_error, overlapped_length);
    }
    // The title's XDK wrapper expects S_OK (>= 0) when the async request was accepted; it returns
    // ERROR_IO_PENDING (997) to its own callers and polls the overlapped block.
    ctx.r3.u64 = result;
    return;
  }
  ForwardToSdk(kOrdinalXMsgStartIORequestEx, ctx, base);
  if (overlapped_ptr && ctx.r3.u32 == kXErrorIoPending) {
    ctx.r3.u64 = kXErrorSuccess;
  }
}

// ---------------------------------------------------------------------------
// XNet QoS (XAM 0x46 / 0x48)
// ---------------------------------------------------------------------------

REX_HOOK_RAW(__imp__NetDll_XNetQosLookup) {
  if (!ExperimentEnabled()) {
    ForwardToSdk(kOrdinalNetDllXNetQosLookup, ctx, base);
    return;
  }
  ctx.r3.u64 = HandleQosLookup(ctx, base);
}

REX_HOOK_RAW(__imp__NetDll_XNetQosRelease) {
  if (ExperimentEnabled() && TakeQosBlock(ctx.r4.u32)) {
    CallSdkExport(ctx, rex::kernel::ExportModule::kXAM, kOrdinalXamFree, base, ctx.r4.u32, 0, 0);
    ctx.r3.u64 = 0;
    return;
  }
  ForwardToSdk(kOrdinalNetDllXNetQosRelease, ctx, base);
}

// ---------------------------------------------------------------------------
// Diagnostic detours into the title's online state machine (PDC_ONLINE_TRACE=1).
// sub_XXXX is a weak alias; defining it here replaces the recompiled entry point and the
// original body stays reachable as __imp__sub_XXXX.
// ---------------------------------------------------------------------------

REX_DETOUR(sub_82215460, void, (PPCContext& ctx, u32 a, u32 b, u32 c)) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM: sub_82215460 a={:#x} b={:#x} c={:#x} lr={:#x}", a, b, c,
                static_cast<u32>(ctx.lr));
  }
  original(ctx, a, b, c);
}

REX_DETOUR(sub_82215CE8, void, (PPCContext& ctx, u32 state)) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM: request state {} lr={:#x}", state, static_cast<u32>(ctx.lr));
  }
  original(ctx, state);
}

REX_DETOUR(sub_82215768, void, (PPCContext& ctx, u32 state)) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM: set state {} lr={:#x}", state, static_cast<u32>(ctx.lr));
  }
  original(ctx, state);
}

REX_DETOUR(sub_822BEFE8, void, (PPCContext& ctx, u32 obj, u32 step)) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM: join step {} obj={:#x} lr={:#x}", step, obj, static_cast<u32>(ctx.lr));
  }
  original(ctx, obj, step);
}

// Dialog-object vtable method detours (the object polled by UI state 5).
#define TRACE_DIALOG_VF(sym)                                                                   \
  REX_HOOK_RAW(sym) {                                                                          \
    const u32 obj = ctx.r3.u32;                                                                \
    const u64 a1 = ctx.r4.u64;                                                                 \
    const u64 a2 = ctx.r5.u64;                                                                 \
    const u64 a3 = ctx.r6.u64;                                                                 \
    const bool trace = ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE") != nullptr;      \
    __imp__##sym(ctx, base);                                                                   \
    if (trace) {                                                                               \
      u32 v48 = 0;                                                                             \
      if (obj >= 0x10000) {                                                                    \
        v48 = ReadBe32(base, obj + 48);                                                        \
      }                                                                                        \
      REXLOG_INFO("ONLINE VF: " #sym " obj={:#x} a1={:#x} a2={:#x} a3={:#x} ret={:#x} v48={}", \
                  obj, a1, a2, a3, ctx.r3.u32, v48);                                           \
    }                                                                                          \
  }

TRACE_DIALOG_VF(sub_8220DCF0)
TRACE_DIALOG_VF(sub_8220DD50)
TRACE_DIALOG_VF(sub_8220DD88)
TRACE_DIALOG_VF(sub_8220DDF8)
TRACE_DIALOG_VF(sub_8220DE90)
TRACE_DIALOG_VF(sub_8220DEF0)
TRACE_DIALOG_VF(sub_8220DF40)
TRACE_DIALOG_VF(sub_8220DF50)
TRACE_DIALOG_VF(sub_8220DFD0)
TRACE_DIALOG_VF(sub_8220E068)
TRACE_DIALOG_VF(sub_8220E108)

REX_HOOK_RAW(sub_82219860) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM: sub_82219860 r3={} r4={:#x} r5={:#x} lr={:#x}", ctx.r3.u32, ctx.r4.u32,
                ctx.r5.u32, static_cast<u32>(ctx.lr));
  }
  __imp__sub_82219860(ctx, base);
}

// ---------------------------------------------------------------------------
// Notification pump tracing: the title calls XNotifyGetNext(handle, match_id, &id, &param)
// from its own pump (sub_822B5318). Log what it dequeues so we know which notification
// IDs its online UI listens to (PDC_ONLINE_TRACE=1).
// ---------------------------------------------------------------------------

constexpr u32 kOrdinalXamNotifyCreateListener = 0x28A;
constexpr u32 kOrdinalXNotifyGetNext = 0x28B;

REX_HOOK_RAW(__imp__XamNotifyCreateListener) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE") != nullptr) {
    REXLOG_INFO("ONLINE NTF: XamNotifyCreateListener mask={:#x} max_version={} lr={:#x}",
                ctx.r3.u64, ctx.r5.u32, static_cast<u32>(ctx.lr));
  }
  ForwardToSdk(kOrdinalXamNotifyCreateListener, ctx, base);
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE") != nullptr) {
    REXLOG_INFO("ONLINE NTF:   -> handle {:#x}", ctx.r3.u32);
  }
}

REX_HOOK_RAW(__imp__XNotifyGetNext) {
  const u32 handle = ctx.r3.u32;
  const u32 match_id = ctx.r4.u32;
  const u32 id_ptr = ctx.r5.u32;
  const u32 param_ptr = ctx.r6.u32;
  ForwardToSdk(kOrdinalXNotifyGetNext, ctx, base);
  const u32 ret = ctx.r3.u32;
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE") != nullptr && ret != 0) {
    REXLOG_INFO("ONLINE NTF: XNotifyGetNext handle={:#x} match={:#x} -> id={:#x} param={:#x} lr={:#x}",
                handle, match_id, id_ptr >= 0x10000 ? ReadBe32(base, id_ptr) : 0,
                param_ptr >= 0x10000 ? ReadBe32(base, param_ptr) : 0, static_cast<u32>(ctx.lr));
  }
}

// Event dispatch trampoline (calls registered listener [r6+4](&local, r4, r5)).
REX_DETOUR(sub_8220E218, void, (PPCContext& ctx, u32 a, u32 b, u32 c)) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    u8* base = REX_RUNTIME()->GetMembase().GetBase();
    REXLOG_INFO("ONLINE SM: sub_8220E218 r3={:#x} r4={:#x} r5={:#x} r6={:#x} r7={:#x} lr={:#x}", a, b,
                c, ctx.r6.u32, ctx.r7.u32, static_cast<u32>(ctx.lr));
    if (c >= 0x10000) {
      REXLOG_INFO("ONLINE SM:   r5 payload [{}]", HexDump(base, c, 0xE8));
    }
    if (ctx.r6.u32 >= 0x10000) {
      REXLOG_INFO("ONLINE SM:   r6 struct [{}]", HexDump(base, ctx.r6.u32, 0x20));
    }
  }
  original(ctx, a, b, c);
}

// XOnline operation completion callback (dispatches to the object listener, e.g. event 0xE8).
REX_DETOUR(sub_8220F618, void, (PPCContext& ctx, u32 a, u32 b, u32 c, u32 d, u32 e)) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    u8* base = REX_RUNTIME()->GetMembase().GetBase();
    REXLOG_INFO("ONLINE SM: sub_8220F618 r3={:#x} r4={:#x} r5={:#x} r6={:#x} r7={:#x} lr={:#x} +84={:#x}",
                a, b, c, d, e, static_cast<u32>(ctx.lr), a >= 0x10000 ? ReadBe32(base, a + 84) : 0);
    if (a >= 0x10000 && b != 8) {
      REXLOG_INFO("ONLINE SM:   obj [{}]", HexDump(base, a, 0x60));
      const u32 lis = ReadBe32(base, a + 84);
      if (lis >= 0x10000) {
        REXLOG_INFO("ONLINE SM:   listener [{}]", HexDump(base, lis, 0x40));
      }
    }
  }
  original(ctx, a, b, c, d, e);
}

// ---------------------------------------------------------------------------
// Network tracing (PDC_ONLINE_TRACE=1): log socket / XNet calls so the peer
// transport and any XOnline service connections can be followed.
// ---------------------------------------------------------------------------

constexpr u32 kOrdNetDllSocket = 0x03;
constexpr u32 kOrdNetDllClosesocket = 0x04;
constexpr u32 kOrdNetDllBind = 0x0B;
constexpr u32 kOrdNetDllConnect = 0x0C;
constexpr u32 kOrdNetDllListen = 0x0D;
constexpr u32 kOrdNetDllAccept = 0x0E;
constexpr u32 kOrdNetDllSelect = 0x0F;
constexpr u32 kOrdNetDllRecv = 0x12;
constexpr u32 kOrdNetDllRecvfrom = 0x14;
constexpr u32 kOrdNetDllSend = 0x16;
constexpr u32 kOrdNetDllSendto = 0x18;
constexpr u32 kOrdNetDllXNetStartup = 0x33;
constexpr u32 kOrdNetDllXNetCreateKey = 0x36;
constexpr u32 kOrdNetDllXNetRegisterKey = 0x37;
constexpr u32 kOrdNetDllXNetUnregisterKey = 0x38;
constexpr u32 kOrdNetDllXNetXnAddrToInAddr = 0x39;
constexpr u32 kOrdNetDllXNetInAddrToString = 0x3E;
constexpr u32 kOrdNetDllXNetQosListen = 0x45;
constexpr u32 kOrdNetDllXNetQosServiceLookup = 0x47;
constexpr u32 kOrdNetDllXNetGetTitleXnAddr = 0x49;

bool NetTraceEnabled() {
  static const bool trace = ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE") != nullptr;
  return trace;
}

std::string FormatXsockaddr(const u8* base, u32 ptr) {
  if (ptr < 0x10000) {
    return "(null)";
  }
  char buf[96];
  const u32 family = (static_cast<u32>(base[ptr]) << 8) | base[ptr + 1];
  const u32 port = (static_cast<u32>(base[ptr + 2]) << 8) | base[ptr + 3];
  std::snprintf(buf, sizeof(buf), "fam=%u %u.%u.%u.%u:%u", family, base[ptr + 4], base[ptr + 5],
                base[ptr + 6], base[ptr + 7], port);
  return buf;
}

REX_HOOK_RAW(__imp__NetDll_socket) {
  ForwardToSdk(kOrdNetDllSocket, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: socket(af={}, type={}, proto={}) -> {:#x}", ctx.r4.u32, ctx.r5.u32,
                ctx.r6.u32, ctx.r3.u32);
  }
}

REX_HOOK_RAW(__imp__NetDll_closesocket) {
  ForwardToSdk(kOrdNetDllClosesocket, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: closesocket({:#x}) -> {}", ctx.r4.u32, static_cast<i32>(ctx.r3.u32));
  }
}

REX_HOOK_RAW(__imp__NetDll_bind) {
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: bind(sock={:#x}, {})", ctx.r4.u32, FormatXsockaddr(base, ctx.r5.u32));
  }
  ForwardToSdk(kOrdNetDllBind, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET:   bind -> {}", static_cast<i32>(ctx.r3.u32));
  }
}

REX_HOOK_RAW(__imp__NetDll_connect) {
  const u32 sock = ctx.r4.u32;
  const u32 sa_ptr = ctx.r5.u32;
  if (ExperimentEnabled() && sa_ptr >= 0x10000 && !g_local_is_host) {
    const u32 relay_port = g_server_join_port.load();
    if (relay_port != 0) {
      const u32 family = (static_cast<u32>(base[sa_ptr]) << 8) | base[sa_ptr + 1];
      const u32 dport = (static_cast<u32>(base[sa_ptr + 2]) << 8) | base[sa_ptr + 3];
      if (family == 2 && dport == kTitlePort) {
        const ServerEndpoint& ep = ServerInfo();
        base[sa_ptr + 2] = static_cast<u8>(relay_port >> 8);
        base[sa_ptr + 3] = static_cast<u8>(relay_port & 0xFF);
        base[sa_ptr + 4] = static_cast<u8>(ep.ip >> 24);
        base[sa_ptr + 5] = static_cast<u8>(ep.ip >> 16);
        base[sa_ptr + 6] = static_cast<u8>(ep.ip >> 8);
        base[sa_ptr + 7] = static_cast<u8>(ep.ip & 0xFF);
        g_server_join_port.store(0);
        REXLOG_INFO("ONLINE SRV: redirecting title peer connect to relay {}:{} (was port {})", ep.host,
                    relay_port, dport);
      }
    }
  }
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: connect(sock={:#x}, {})", sock, FormatXsockaddr(base, sa_ptr));
  }
  ForwardToSdk(kOrdNetDllConnect, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET:   connect -> {}", static_cast<i32>(ctx.r3.u32));
  }
}

REX_HOOK_RAW(__imp__NetDll_listen) {
  ForwardToSdk(kOrdNetDllListen, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: listen(sock={:#x}, backlog={}) -> {}", ctx.r4.u32, ctx.r5.u32,
                static_cast<i32>(ctx.r3.u32));
  }
}

REX_HOOK_RAW(__imp__NetDll_accept) {
  const u32 sock = ctx.r4.u32;
  const u32 addr_ptr = ctx.r5.u32;
  ForwardToSdk(kOrdNetDllAccept, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: accept(sock={:#x}) -> {:#x} peer={}", sock, ctx.r3.u32,
                ctx.r3.u32 != 0xFFFFFFFFu && addr_ptr >= 0x10000 ? FormatXsockaddr(base, addr_ptr)
                                                                 : "-");
  }
}

REX_HOOK_RAW(__imp__NetDll_select) {
  const u32 nfds = ctx.r4.u32;
  const u32 readfds = ctx.r5.u32;
  const u32 writefds = ctx.r6.u32;
  const u32 exceptfds = ctx.r7.u32;
  const u32 timeout = ctx.r8.u32;
  u32 rcount = 0, rfd0 = 0, wcount = 0, wfd0 = 0;
  if (NetTraceEnabled()) {
    if (readfds >= 0x10000) {
      rcount = ReadBe32(base, readfds);
      rfd0 = ReadBe32(base, readfds + 4);
    }
    if (writefds >= 0x10000) {
      wcount = ReadBe32(base, writefds);
      wfd0 = ReadBe32(base, writefds + 4);
    }
  }
  ForwardToSdk(kOrdNetDllSelect, ctx, base);
  if (NetTraceEnabled() && static_cast<i32>(ctx.r3.u32) != 0) {
    REXLOG_INFO("ONLINE NET: select(nfds={}, r={}#{:#x}, w={}#{:#x}, x={:#x}, t={:#x}) -> {} rret={}#{:#x} wret={}#{:#x}",
                nfds, rcount, rfd0, wcount, wfd0, exceptfds, timeout,
                static_cast<i32>(ctx.r3.u32), readfds >= 0x10000 ? ReadBe32(base, readfds) : 0,
                readfds >= 0x10000 ? ReadBe32(base, readfds + 4) : 0,
                writefds >= 0x10000 ? ReadBe32(base, writefds) : 0,
                writefds >= 0x10000 ? ReadBe32(base, writefds + 4) : 0);
  }
}

REX_HOOK_RAW(__imp__NetDll_send) {
  const u32 sock = ctx.r4.u32;
  const u32 buf = ctx.r5.u32;
  const u32 len = ctx.r6.u32;
  const u32 flags = ctx.r7.u32;
  ForwardToSdk(kOrdNetDllSend, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: send(sock={:#x}, len={}, flags={:#x}) -> {} [{}]", sock, len, flags,
                static_cast<i32>(ctx.r3.u32), buf >= 0x10000 ? HexDump(base, buf, len < 48 ? len : 48) : "");
  }
}

REX_HOOK_RAW(__imp__NetDll_recv) {
  const u32 sock = ctx.r4.u32;
  const u32 buf = ctx.r5.u32;
  const u32 len = ctx.r6.u32;
  const u32 flags = ctx.r7.u32;
  ForwardToSdk(kOrdNetDllRecv, ctx, base);
  if (NetTraceEnabled()) {
    const i32 ret = static_cast<i32>(ctx.r3.u32);
    REXLOG_INFO("ONLINE NET: recv(sock={:#x}, len={}, flags={:#x}) -> {} [{}]", sock, len, flags, ret,
                ret > 0 && buf >= 0x10000 ? HexDump(base, buf, ret < 48 ? ret : 48) : "");
  }
}

REX_HOOK_RAW(__imp__NetDll_sendto) {
  const u32 sock = ctx.r4.u32;
  const u32 buf = ctx.r5.u32;
  const u32 len = ctx.r6.u32;
  const u32 flags = ctx.r7.u32;
  const u32 to = ctx.r8.u32;
  const u32 tolen = ctx.r9.u32;
  ForwardToSdk(kOrdNetDllSendto, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: sendto(sock={:#x}, len={}, flags={:#x}, to={}/{}) -> {} [{}]", sock, len,
                flags, tolen, FormatXsockaddr(base, to), static_cast<i32>(ctx.r3.u32),
                buf >= 0x10000 ? HexDump(base, buf, len < 48 ? len : 48) : "");
  }
}

REX_HOOK_RAW(__imp__NetDll_recvfrom) {
  const u32 sock = ctx.r4.u32;
  const u32 buf = ctx.r5.u32;
  const u32 len = ctx.r6.u32;
  const u32 flags = ctx.r7.u32;
  const u32 from = ctx.r8.u32;
  const u32 fromlen = ctx.r9.u32;
  ForwardToSdk(kOrdNetDllRecvfrom, ctx, base);
  if (NetTraceEnabled()) {
    const i32 ret = static_cast<i32>(ctx.r3.u32);
    REXLOG_INFO("ONLINE NET: recvfrom(sock={:#x}, len={}, flags={:#x}) -> {} from={} [{}]", sock, len,
                flags, ret, from >= 0x10000 ? FormatXsockaddr(base, from) : "-",
                ret > 0 && buf >= 0x10000 ? HexDump(base, buf, ret < 48 ? ret : 48) : "");
  }
}

REX_HOOK_RAW(__imp__NetDll_XNetStartup) {
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: XNetStartup(params={:#x})", ctx.r4.u32);
  }
  ForwardToSdk(kOrdNetDllXNetStartup, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET:   XNetStartup -> {}", static_cast<i32>(ctx.r3.u32));
  }
}

REX_HOOK_RAW(__imp__NetDll_XNetGetTitleXnAddr) {
  const u32 addr_ptr = ctx.r4.u32;
  ForwardToSdk(kOrdNetDllXNetGetTitleXnAddr, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: XNetGetTitleXnAddr(ptr={:#x}) -> {:#x} [{}]", addr_ptr, ctx.r3.u32,
                addr_ptr >= 0x10000 ? HexDump(base, addr_ptr, 0x24) : "");
  }
}

REX_HOOK_RAW(__imp__NetDll_XNetXnAddrToInAddr) {
  const u32 xn_addr = ctx.r4.u32;
  const u32 xid = ctx.r5.u32;
  const u32 in_addr = ctx.r6.u32;
  ForwardToSdk(kOrdNetDllXNetXnAddrToInAddr, ctx, base);
  if (NetTraceEnabled()) {
    static u32 count = 0;
    if (count++ < 40) {
      REXLOG_INFO("ONLINE NET: XNetXnAddrToInAddr(xn=[{}], in={:#x}) -> {} in={:#x}",
                  xn_addr >= 0x10000 ? HexDump(base, xn_addr, 0x24) : "", in_addr,
                  static_cast<i32>(ctx.r3.u32), in_addr >= 0x10000 ? ReadBe32(base, in_addr) : 0);
    }
  }
}

REX_HOOK_RAW(__imp__NetDll_XNetCreateKey) {
  const u32 kid = ctx.r4.u32;
  const u32 key = ctx.r5.u32;
  ForwardToSdk(kOrdNetDllXNetCreateKey, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: XNetCreateKey -> {:#x} kid=[{}] key=[{}]", ctx.r3.u32,
                kid >= 0x10000 ? HexDump(base, kid, 8) : "",
                key >= 0x10000 ? HexDump(base, key, 16) : "");
  }
}

REX_HOOK_RAW(__imp__NetDll_XNetRegisterKey) {
  const u32 kid = ctx.r4.u32;
  const u32 key = ctx.r5.u32;
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: XNetRegisterKey kid=[{}] key=[{}]",
                kid >= 0x10000 ? HexDump(base, kid, 8) : "",
                key >= 0x10000 ? HexDump(base, key, 16) : "");
  }
  ForwardToSdk(kOrdNetDllXNetRegisterKey, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET:   XNetRegisterKey -> {}", static_cast<i32>(ctx.r3.u32));
  }
}

REX_HOOK_RAW(__imp__NetDll_XNetUnregisterKey) {
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: XNetUnregisterKey kid=[{}]",
                ctx.r4.u32 >= 0x10000 ? HexDump(base, ctx.r4.u32, 8) : "");
  }
  ForwardToSdk(kOrdNetDllXNetUnregisterKey, ctx, base);
}

REX_HOOK_RAW(__imp__NetDll_XNetQosListen) {
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: XNetQosListen(id={:#x}, data={:#x}, size={}, a5={:#x}, flags={:#x})",
                ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32);
  }
  ForwardToSdk(kOrdNetDllXNetQosListen, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET:   XNetQosListen -> {:#x}", ctx.r3.u32);
  }
}

REX_HOOK_RAW(__imp__NetDll_XNetQosServiceLookup) {
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET: XNetQosServiceLookup(r4={:#x}, r5={:#x}, r6={:#x})", ctx.r4.u32,
                ctx.r5.u32, ctx.r6.u32);
  }
  ForwardToSdk(kOrdNetDllXNetQosServiceLookup, ctx, base);
  if (NetTraceEnabled()) {
    REXLOG_INFO("ONLINE NET:   XNetQosServiceLookup -> {:#x}", ctx.r3.u32);
  }
}

REX_DETOUR(sub_822BD190, u32, (PPCContext& ctx, u32 player)) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    u8* base = REX_RUNTIME()->GetMembase().GetBase();
    REXLOG_INFO("ONLINE SM: sub_822BD190 player={:#x} xuid={:#x} lr={:#x}", player,
                player >= 0x10000 ? ReadBe64(base, player) : 0, static_cast<u32>(ctx.lr));
  }
  return original(ctx, player);
}

REX_DETOUR(sub_822BEDC0, u32, (PPCContext& ctx, u32 a, u32 b)) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM: sub_822BEDC0 a={:#x} b={:#x} lr={:#x}", a, b,
                static_cast<u32>(ctx.lr));
  }
  return original(ctx, a, b);
}

REX_DETOUR(sub_822BECE0, u32, (PPCContext& ctx, u32 a)) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM: sub_822BECE0 a={:#x} lr={:#x}", a, static_cast<u32>(ctx.lr));
  }
  return original(ctx, a);
}

REX_DETOUR(sub_82212100, void, (PPCContext& ctx, u32 dst, u32 a, u32 payload, u32 slot, u32 flag)) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM: sub_82212100 dst={:#x} a={:#x} payload={:#x} slot={} flag={} lr={:#x}",
                dst, a, payload, slot, flag, static_cast<u32>(ctx.lr));
  }
  original(ctx, dst, a, payload, slot, flag);
}

// Adds a player to the selected session object (gsel): calls JoinLocal/JoinRemote.
REX_DETOUR(sub_822194B0, u32, (PPCContext& ctx, u32 desc)) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    u8* base = REX_RUNTIME()->GetMembase().GetBase();
    REXLOG_INFO("ONLINE SM: sub_822194B0 entry desc={:#x} xuid={:#x} slot={} lr={:#x}", desc,
                desc >= 0x10000 ? ReadBe64(base, desc + 168) : 0,
                desc >= 0x10000 ? ReadBe32(base, desc + 160) : 0, static_cast<u32>(ctx.lr));
  }
  u32 ret = original(ctx, desc);
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM: sub_822194B0 ret={:#x} desc[{}]", ret,
                desc >= 0x10000 ? HexDump(REX_RUNTIME()->GetMembase().GetBase(), desc, 0x30) : std::string());
  }
  return ret;
}

constexpr u32 kOrdinalXamSessionCreateHandle = 0x316;
constexpr u32 kOrdinalXamSessionRefObjByHandle = 0x317;

REX_HOOK_RAW(__imp__XamSessionCreateHandle) {
  const u32 out_ptr = ctx.r3.u32;
  ForwardToSdk(kOrdinalXamSessionCreateHandle, ctx, base);
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM: XamSessionCreateHandle(out={:#x}) -> {:#x} handle={:#x} lr={:#x}",
                out_ptr, ctx.r3.u32, out_ptr >= 0x10000 ? ReadBe32(base, out_ptr) : 0,
                static_cast<u32>(ctx.lr));
  }
}

REX_HOOK_RAW(__imp__XamSessionRefObjByHandle) {
  const u32 handle = ctx.r3.u32;
  const u32 out_ptr = ctx.r4.u32;
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM: XamSessionRefObjByHandle(handle={:#x}, out={:#x}) lr={:#x}", handle,
                out_ptr, static_cast<u32>(ctx.lr));
  }
  ForwardToSdk(kOrdinalXamSessionRefObjByHandle, ctx, base);
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM:   -> {:#x} obj={:#x}", ctx.r3.u32,
                out_ptr >= 0x10000 ? ReadBe32(base, out_ptr) : 0);
  }
}

REX_DETOUR(sub_8262ED90, void, (PPCContext& ctx, u32 a, u32 b, u32 c, u32 d, u32 e, u32 f)) {
  if (ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE")) {
    REXLOG_INFO("ONLINE SM: sub_8262ED90 r3={:#x} r4={:#x} r5={:#x} r6={:#x} r7={:#x} lr={:#x}", a,
                b, c, d, e, static_cast<u32>(ctx.lr));
  }
  original(ctx, a, b, c, d, e, f);
}

// Online match dart result path: received T9 -> sub_8232D8D8 -> sub_82336A00(&xy, out).
REX_DETOUR(sub_8232D8D8, u32, (PPCContext& ctx, u32 obj, u32 out)) {
  const bool trace = ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE") != nullptr;
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  if (trace) {
    const u32 vt = obj >= 0x10000 ? ReadBe32(base, obj) : 0;
    REXLOG_INFO("ONLINE SM: sub_8232D8D8 obj={:#x} out={:#x} lr={:#x} obj20={} obj24={:#x} "
                "vt={:#x} vt12={:#x} vt16={:#x}",
                obj, out, static_cast<u32>(ctx.lr), obj >= 0x10000 ? ReadBe32(base, obj + 20) : 0,
                obj >= 0x10000 ? ReadBe32(base, obj + 24) : 0, vt,
                vt >= 0x10000 ? ReadBe32(base, vt + 12) : 0, vt >= 0x10000 ? ReadBe32(base, vt + 16) : 0);
  }
  u32 ret = original(ctx, obj, out);
  if (trace) {
    REXLOG_INFO("ONLINE SM:   ret={:#x} out[{}]", ret,
                out >= 0x10000 ? HexDump(base, out, 0x30) : std::string());
  }
  return ret;
}

REX_DETOUR(sub_82336A00, void, (PPCContext& ctx, u32 xy, u32 out)) {
  const bool trace = ExperimentEnabled() && std::getenv("PDC_ONLINE_TRACE") != nullptr;
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  if (trace) {
    REXLOG_INFO("ONLINE SM: sub_82336A00 xy={:#x}({:#x},{:#x}) out={:#x} lr={:#x}", xy,
                xy >= 0x10000 ? ReadBe32(base, xy) : 0, xy >= 0x10000 ? ReadBe32(base, xy + 4) : 0,
                out, static_cast<u32>(ctx.lr));
  }
  original(ctx, xy, out);
  if (trace) {
    REXLOG_INFO("ONLINE SM:   out[{}]", out >= 0x10000 ? HexDump(base, out, 0x30) : std::string());
  }
}

// Online match scoring path: the tick calls sub_8237E6C0(match, result) per dart and then
// decodes the hit byte at result+36 ((sector << 2) | ring bits) for stats/scoring.
REX_DETOUR(sub_8237E6C0, void, (PPCContext& ctx, u32 obj, u32 res)) {
  const bool exp = ExperimentEnabled();
  const bool trace = exp && std::getenv("PDC_ONLINE_TRACE") != nullptr;
  if (exp) {
    g_match_dart_scored = true;
  }
  if (trace) {
    u8* base = REX_RUNTIME()->GetMembase().GetBase();
    REXLOG_INFO("ONLINE SCORE: sub_8237E6C0 obj={:#x} res={:#x} lr={:#x} hit={:#x} res[{}] obj[{}]",
                obj, res, static_cast<u32>(ctx.lr), res >= 0x10000 ? base[res + 0x24] : 0,
                res >= 0x10000 ? HexDump(base, res, 0x30) : std::string(),
                obj >= 0x10000 ? HexDump(base, obj, 0x60) : std::string());
  }
  original(ctx, obj, res);
}

// ---------------------------------------------------------------------------
// Between-sets song (asset-free feature mod).
//
// PDC_SET_BREAK_SONG=<pcm16/float wav> plays a host-side stereo WAV during the break after
// a set is won, while another set remains. The title itself plays no music between sets
// (just the walk-off/return cutscene and crowd/commentary), so we mix into its own audio:
// its render driver submits 6-channel float frames (FL, FR, C, LFE, SL, SR; 256 samples per
// channel at 48 kHz, big-endian floats) through __imp__XAudioSubmitRenderDriverFrame; we add
// our FL/FR samples over those channels before forwarding to the SDK HLE.
// The set/match evaluator (sub_82379E08) tells us when a set was just won: if the match is
// not over we start the song, and the next set's first scored dart (sub_82382AD0) stops it.
// This means a custom WAV plays once per set break for as long as the break lasts, with no
// XMA2 encoder needed for new music.
// ---------------------------------------------------------------------------

std::mutex g_song_mutex;
std::mutex g_song_load_mutex;
std::vector<float> g_song_pcm;  // interleaved stereo, 48 kHz
std::atomic<size_t> g_song_pos{0};
std::atomic<bool> g_song_ready{false};
std::atomic<bool> g_set_break_active{false};
std::atomic<bool> g_song_is_match_end{false};
std::atomic<bool> g_match_end_announced{false};
std::atomic<bool> g_in_stats_music_transition{false};
std::string g_song_loaded_path;

std::filesystem::path HookExecutableDir() {
  wchar_t buf[MAX_PATH] = {};
  const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  std::error_code ec;
  if (n == 0 || n >= MAX_PATH) {
    return std::filesystem::current_path(ec);
  }
  return std::filesystem::path(buf).parent_path();
}

// Resolution order: explicit env override (also used by mod manifests via main.cpp), then the
// bundled/installed "Chase the Sun" between-sets track next to the game executable or in the
// install/development tree. This makes the song a built-in feature instead of requiring a mod.
const char* SetBreakSongPath() {
  const char* path = std::getenv("PDC_SET_BREAK_SONG");
  if (path == nullptr || *path == '\0') {
    path = std::getenv("PDC_180_SONG");  // compatibility with older mods/tests
  }
  if (path != nullptr && *path != '\0') {
    return path;
  }

  static std::once_flag once;
  static std::string builtin_path;
  std::call_once(once, [] {
    std::error_code ec;
    const std::filesystem::path exe_dir = HookExecutableDir();
    const std::filesystem::path cwd = std::filesystem::current_path(ec);
    std::vector<std::filesystem::path> candidates;
    auto add = [&](const std::filesystem::path& p) {
      if (!p.empty()) candidates.push_back(p);
    };
    auto add_dir = [&](const std::filesystem::path& dir) {
      if (dir.empty()) return;
      add(dir / "chasethesun.wav");
      add(dir / "audio" / "chasethesun.wav");
      add(dir / "assets" / "chasethesun.wav");
    };
    add_dir(exe_dir);
    add_dir(cwd);
    std::filesystem::path up = exe_dir;
    for (int i = 0; i < 6 && !up.empty(); ++i) {
      up = up.parent_path();
      add_dir(up);
    }
    up = cwd;
    for (int i = 0; i < 3 && !up.empty(); ++i) {
      up = up.parent_path();
      add_dir(up);
    }
    for (const auto& candidate : candidates) {
      if (std::filesystem::is_regular_file(candidate, ec)) {
        builtin_path = candidate.string();
        REXLOG_INFO("MOD SETBREAK: using built-in between-sets song -> {}", builtin_path);
        break;
      }
    }
  });
  return builtin_path.empty() ? nullptr : builtin_path.c_str();
}

float ReadBeF32(const u8* p) {
  u32 v = 0;
  std::memcpy(&v, p, 4);
  v = __builtin_bswap32(v);
  return std::bit_cast<float>(v);
}

void WriteBeF32(u8* p, float f) {
  u32 v = std::bit_cast<u32>(f);
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}

u16 ReadLe16(const u8* p) { return static_cast<u16>(p[0] | (p[1] << 8)); }
u32 ReadLe32(const u8* p) {
  return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
         (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

bool LoadWav48kStereo(const char* path, std::vector<float>& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return false;
  }
  std::vector<u8> d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (d.size() < 44 || std::memcmp(d.data(), "RIFF", 4) != 0 ||
      std::memcmp(d.data() + 8, "WAVE", 4) != 0) {
    return false;
  }
  u16 format = 0, channels = 0, bits = 0;
  u32 sample_rate = 0;
  const u8* data = nullptr;
  size_t data_size = 0;
  size_t p = 12;
  while (p + 8 <= d.size()) {
    const u8* id = d.data() + p;
    u32 sz = ReadLe32(d.data() + p + 4);
    const size_t body = p + 8;
    if (body + sz > d.size()) {
      sz = static_cast<u32>(d.size() - body);
    }
    if (std::memcmp(id, "fmt ", 4) == 0 && sz >= 16) {
      format = ReadLe16(d.data() + body);
      channels = ReadLe16(d.data() + body + 2);
      sample_rate = ReadLe32(d.data() + body + 4);
      bits = ReadLe16(d.data() + body + 14);
    } else if (std::memcmp(id, "data", 4) == 0) {
      data = d.data() + body;
      data_size = sz;
    }
    p = body + sz + (sz & 1);
  }
  if (!data || !channels || !sample_rate ||
      !((format == 1 && (bits == 16 || bits == 8)) || (format == 3 && bits == 32))) {
    return false;
  }
  const size_t bytes_per_sample = bits / 8;
  const size_t frame_bytes = bytes_per_sample * channels;
  const size_t in_frames = data_size / frame_bytes;
  if (!in_frames) {
    return false;
  }
  auto sample_at = [&](size_t frame, size_t channel) -> float {
    const size_t c = channel < channels ? channel : channels - 1;
    const u8* s = data + frame * frame_bytes + c * bytes_per_sample;
    if (format == 3) {
      const float f = std::bit_cast<float>(ReadLe32(s));
      return f;
    }
    if (bits == 8) {
      return (static_cast<float>(s[0]) - 128.0f) / 128.0f;
    }
    const std::int16_t v = static_cast<std::int16_t>(ReadLe16(s));
    return static_cast<float>(v) / 32768.0f;
  };
  const size_t out_frames =
      static_cast<size_t>((static_cast<double>(in_frames) * 48000.0 / sample_rate) + 0.5);
  out.assign(out_frames * 2, 0.0f);
  for (size_t i = 0; i < out_frames; ++i) {
    const double src = static_cast<double>(i) * sample_rate / 48000.0;
    const size_t i0 = src >= static_cast<double>(in_frames - 1)
                          ? in_frames - 1
                          : static_cast<size_t>(src);
    const size_t i1 = i0 + 1 < in_frames ? i0 + 1 : i0;
    const float t = static_cast<float>(src - static_cast<double>(i0));
    for (size_t c = 0; c < 2; ++c) {
      const float a = sample_at(i0, c);
      const float b = sample_at(i1, c);
      out[i * 2 + c] = a + (b - a) * t;
    }
  }
  return true;
}

void StartSetBreakSong(const char* context = "set break", bool match_end = false) {
  const char* path = SetBreakSongPath();
  if (!path) {
    return;
  }
  std::lock_guard<std::mutex> load_lock(g_song_load_mutex);
  if (g_song_loaded_path != path || g_song_pcm.empty()) {
    std::vector<float> pcm;
    if (!LoadWav48kStereo(path, pcm)) {
      REXLOG_WARN("MOD SETBREAK: cannot load PCM WAV '{}'", path);
      return;
    }
    {
      std::lock_guard<std::mutex> lock(g_song_mutex);
      g_song_pcm = std::move(pcm);
      g_song_pos.store(0);
      g_song_is_match_end.store(match_end);
      g_song_ready.store(true);
      g_set_break_active.store(true);
    }
    g_song_loaded_path = path;
    REXLOG_INFO("MOD SETBREAK: loaded '{}' ({} stereo frames)", path, g_song_pcm.size() / 2);
  } else {
    {
      std::lock_guard<std::mutex> lock(g_song_mutex);
      g_song_pos.store(0);
      g_song_is_match_end.store(match_end);
      g_song_ready.store(true);
      g_set_break_active.store(true);
    }
  }
  REXLOG_INFO("MOD SETBREAK: playing '{}' ({})", path, context);
}

void StopSetBreakSong(const char* reason) {
  if (!g_set_break_active.exchange(false, std::memory_order_acq_rel)) {
    g_song_is_match_end.store(false, std::memory_order_release);
    return;
  }
  g_song_ready.store(false, std::memory_order_release);
  g_song_is_match_end.store(false, std::memory_order_release);
  REXLOG_INFO("MOD SETBREAK: stopped after {} frames ({})", g_song_pos.load(), reason);
}

bool MatchEndSongActive() {
  return g_set_break_active.load(std::memory_order_acquire) &&
         g_song_is_match_end.load(std::memory_order_acquire);
}

void MixSetBreakIntoFrame(u8* base, u32 samples_ptr) {
  if (!g_song_ready.load(std::memory_order_acquire) || samples_ptr < 0x10000) {
    return;
  }
  std::lock_guard<std::mutex> lock(g_song_mutex);
  if (!g_song_ready.load(std::memory_order_relaxed)) {
    return;
  }
  constexpr size_t kSamples = 256;
  const size_t frames = g_song_pcm.size() / 2;
  const bool loop = g_song_is_match_end.load(std::memory_order_acquire);
  size_t pos = g_song_pos.load(std::memory_order_relaxed);
  if (pos >= frames) {
    if (loop) {
      pos = 0;
    } else {
      g_song_ready.store(false, std::memory_order_release);
      if (g_set_break_active.exchange(false, std::memory_order_acq_rel)) {
        REXLOG_INFO("MOD SETBREAK: finished after {} frames", frames);
      }
      return;
    }
  }
  const size_t n = (frames - pos) < kSamples ? (frames - pos) : kSamples;
  u8* p = base + samples_ptr;
  for (size_t i = 0; i < n; ++i) {
    const float l = g_song_pcm[(pos + i) * 2] * 0.85f;
    const float r = g_song_pcm[(pos + i) * 2 + 1] * 0.85f;
    u8* pl = p + i * 4;                        // FL
    u8* pr = p + (kSamples + i) * 4;           // FR
    float vl = ReadBeF32(pl) + l;
    float vr = ReadBeF32(pr) + r;
    if (vl > 1.0f) vl = 1.0f;
    if (vl < -1.0f) vl = -1.0f;
    if (vr > 1.0f) vr = 1.0f;
    if (vr < -1.0f) vr = -1.0f;
    WriteBeF32(pl, vl);
    WriteBeF32(pr, vr);
  }
  if (pos + n >= frames) {
    if (loop) {
      g_song_pos.store(0, std::memory_order_relaxed);
    } else {
      g_song_ready.store(false, std::memory_order_release);
      if (g_set_break_active.exchange(false, std::memory_order_acq_rel)) {
        REXLOG_INFO("MOD SETBREAK: finished after {} frames", frames);
      }
    }
  } else {
    g_song_pos.store(pos + n, std::memory_order_relaxed);
  }
}

// ---------------------------------------------------------------------------
// New roster characters (dplr entries injected at runtime) + walkout songs.
//
// Active mod folders (PDC_MOD_DIRS, from main.cpp) may contain characters.json:
//   {"characters":[{id,prefix,first,last,nickname,rank,average,weight,nationality,
//                   body,skin_asset,hair_asset,eyeball_asset,glasses_asset,walkout_song}]}
// The hook clones a pro dplr record for every entry and appends it before the 8 save-backed
// custom slots, so new characters are ordinary roster entries (same list/select flow, online
// sync, career/tournament code) without overwriting any existing character or touching saves.
//
// Each new character keeps a valid stock body/shirt appearance index and uses a unique
// 11-character asset prefix. The toolkit writes <prefix>.asrBE (body), <prefix>_Walkin.asrBE
// and <prefix>_Shirt_01.asrBE (stock shirt with an optional custom diffuse texture) as normal
// raw Asura overlays in the mod folder. The name-lookup hook resolves the reserved stock shirt
// slot to <prefix>_Shirt_01, and the resource-lookup hook redirects the stock shirt/body/walkin
// keys to the loaded <prefix>* archives. The injected dplr records, their cloned subobjects
// and name nodes are allocated through the game's guest heap allocator (sub_825DAE10).
// ---------------------------------------------------------------------------

struct NCJson {
  enum Type { kNull, kBool, kNumber, kString, kArray, kObject } type = kNull;
  bool boolean = false;
  double number = 0.0;
  std::string str;
  std::vector<NCJson> items;
  std::vector<std::pair<std::string, NCJson>> fields;

  const NCJson* Find(const char* key) const {
    for (const auto& kv : fields) {
      if (kv.first == key) {
        return &kv.second;
      }
    }
    return nullptr;
  }
  std::string AsString(const std::string& def = "") const {
    if (type == kString) return str;
    if (type == kNumber) {
      char buf[64];
      std::snprintf(buf, sizeof(buf), "%.15g", number);
      return buf;
    }
    return def;
  }
  double AsNumber(double def = 0.0) const {
    if (type == kNumber) return number;
    if (type == kString) {
      char* end = nullptr;
      const double v = std::strtod(str.c_str(), &end);
      return end != str.c_str() ? v : def;
    }
    return def;
  }
  int AsInt(int def = 0) const { return static_cast<int>(AsNumber(def)); }
};

class NCJsonParser {
 public:
  explicit NCJsonParser(const std::string& text) : s_(text) {}

  bool Parse(NCJson& out) {
    SkipWs();
    if (!ParseValue(out)) return false;
    SkipWs();
    return p_ == s_.size();
  }

 private:
  const std::string& s_;
  size_t p_ = 0;

  void SkipWs() {
    while (p_ < s_.size() &&
           (s_[p_] == ' ' || s_[p_] == '\t' || s_[p_] == '\r' || s_[p_] == '\n')) {
      ++p_;
    }
  }
  bool Eat(char c) {
    SkipWs();
    if (p_ < s_.size() && s_[p_] == c) {
      ++p_;
      return true;
    }
    return false;
  }
  bool ParseString(std::string& out) {
    SkipWs();
    if (p_ >= s_.size() || s_[p_] != '"') return false;
    ++p_;
    out.clear();
    while (p_ < s_.size()) {
      char c = s_[p_++];
      if (c == '"') return true;
      if (c == '\\') {
        if (p_ >= s_.size()) return false;
        char e = s_[p_++];
        switch (e) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u': {
            if (p_ + 4 > s_.size()) return false;
            u32 cp = 0;
            for (int i = 0; i < 4; ++i) {
              char h = s_[p_++];
              cp <<= 4;
              if (h >= '0' && h <= '9') cp |= static_cast<u32>(h - '0');
              else if (h >= 'a' && h <= 'f') cp |= static_cast<u32>(h - 'a' + 10);
              else if (h >= 'A' && h <= 'F') cp |= static_cast<u32>(h - 'A' + 10);
              else return false;
            }
            if (cp < 0x80) {
              out.push_back(static_cast<char>(cp));
            } else if (cp < 0x800) {
              out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
              out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
              out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
              out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
              out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            break;
          }
          default: return false;
        }
      } else {
        out.push_back(c);
      }
    }
    return false;
  }
  bool ParseValue(NCJson& out) {
    SkipWs();
    if (p_ >= s_.size()) return false;
    char c = s_[p_];
    if (c == '{') {
      ++p_;
      out.type = NCJson::kObject;
      SkipWs();
      if (p_ < s_.size() && s_[p_] == '}') {
        ++p_;
        return true;
      }
      while (true) {
        std::string key;
        if (!ParseString(key)) return false;
        if (!Eat(':')) return false;
        NCJson value;
        if (!ParseValue(value)) return false;
        out.fields.emplace_back(std::move(key), std::move(value));
        SkipWs();
        if (p_ < s_.size() && s_[p_] == ',') {
          ++p_;
          continue;
        }
        return Eat('}');
      }
    }
    if (c == '[') {
      ++p_;
      out.type = NCJson::kArray;
      SkipWs();
      if (p_ < s_.size() && s_[p_] == ']') {
        ++p_;
        return true;
      }
      while (true) {
        NCJson value;
        if (!ParseValue(value)) return false;
        out.items.push_back(std::move(value));
        SkipWs();
        if (p_ < s_.size() && s_[p_] == ',') {
          ++p_;
          continue;
        }
        return Eat(']');
      }
    }
    if (c == '"') {
      out.type = NCJson::kString;
      return ParseString(out.str);
    }
    if (p_ + 4 <= s_.size() && s_.compare(p_, 4, "true") == 0) {
      p_ += 4;
      out.type = NCJson::kBool;
      out.boolean = true;
      return true;
    }
    if (p_ + 5 <= s_.size() && s_.compare(p_, 5, "false") == 0) {
      p_ += 5;
      out.type = NCJson::kBool;
      out.boolean = false;
      return true;
    }
    if (p_ + 4 <= s_.size() && s_.compare(p_, 4, "null") == 0) {
      p_ += 4;
      out.type = NCJson::kNull;
      return true;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      const char* begin = s_.c_str() + p_;
      char* end = nullptr;
      out.number = std::strtod(begin, &end);
      if (end == begin) return false;
      p_ = static_cast<size_t>(end - s_.c_str());
      out.type = NCJson::kNumber;
      return true;
    }
    return false;
  }
};

u32 Hash31Name(const std::string& text) {
  u32 h = 0;
  for (unsigned char c : text) {
    if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
    if (c == '\\') c = '/';
    h = h * 31u + c;
  }
  return h;
}

// UTF-8 -> fixed-width UTF-16BE NUL-padded character buffer.
void WriteGuestWideFixed(u8* base, u32 guest_addr, size_t units, const std::string& text) {
  std::vector<u16> cps;
  size_t i = 0;
  while (i < text.size() && cps.size() + 1 < units) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    u32 cp = 0;
    size_t n = 1;
    if (c < 0x80) {
      cp = c;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < text.size()) {
      cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3F);
      n = 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < text.size()) {
      cp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 6) |
           (static_cast<unsigned char>(text[i + 2]) & 0x3F);
      n = 3;
    } else {
      cp = '?';
    }
    if (cp > 0xFFFF) cp = '?';
    cps.push_back(static_cast<u16>(cp));
    i += n;
  }
  std::memset(base + guest_addr, 0, units * 2);
  for (size_t k = 0; k < cps.size(); ++k) {
    base[guest_addr + k * 2] = static_cast<u8>(cps[k] >> 8);
    base[guest_addr + k * 2 + 1] = static_cast<u8>(cps[k] & 0xFF);
  }
}

struct NewCharacterDef {
  std::string id;
  std::string prefix;
  std::string first;
  std::string last;
  std::string nickname;
  std::string body;       // custom body asset family, e.g. Cust_Man_00
  std::string skin_asset;    // base skin archive, e.g. Cust_Man_00_Skin_02
  std::string hair_asset;    // stock hair asset, e.g. Hair_Male_11 / Fem_Hair_03
  std::string eyeball_asset; // stock eyeball asset, e.g. Cust_Man_eyeball_01
  std::string walkout_song;
  std::string base_pro;
  int body_index = 0;     // 0..5 Cust_Man_00..05, 6..7 Cust_Fem_00..01
  int shirt_index = 0;    // desired built-in shirt variant index 0..16
  int lookup_shirt_index = 0;  // actual stock shirt variant used for hash mapping
  int skin_index = 0;          // desired skin tone variant index 0..2
  int lookup_skin_index = 0;   // actual stock skin variant used for hash mapping
  int hair_index = 0;          // appearance bitfield hair / eyeball / glasses indices
  int eyeball_index = 0;
  int glasses_index = 0;
  int portrait_cell = -1;      // PlayerSelect portrait atlas cell (flat 0..31, col+row*8)
  bool use_custom_skin = false;
  u32 stock_shirt_key = 0;
  u32 custom_shirt_key = 0;
  u32 stock_body_key = 0;
  u32 custom_body_key = 0;
  u32 stock_walkin_key = 0;
  u32 custom_walkin_key = 0;
  u32 stock_skin_key = 0;
  u32 custom_skin_key = 0;
  u32 shirt_name_node = 0;
  u32 skin_name_node = 0;
  int rank = 50;
  int weight = 24;
  int nationality = 0;
  float average = 90.0f;
  u32 guest_obj = 0;
};

struct NewCharacterState {
  std::vector<NewCharacterDef> defs;
  u32 injected_array = 0;
  u32 injected_count = 0;
};

NewCharacterState& NCState() {
  static NewCharacterState state;
  return state;
}

constexpr int kNcMaxCharacters = 16;
constexpr u32 kNcBlockSize = 0x8000;  // guest-heap scratch block (dplr array + records/names)
constexpr u32 kNcArrayEntries = 96;   // game limit for dplr roster entries

struct NCScratchAlloc {
  u32 next = 0;
  u32 end = 0;
  u32 Alloc(u32 size, u32 align = 4) {
    u32 p = (next + align - 1) & ~(align - 1);
    if (p + size > end) return 0;
    next = p + size;
    return p;
  }
};

int CustomBodyIndex(const std::string& body) {
  if (body == "Cust_Man_00") return 0;
  if (body == "Cust_Man_01") return 1;
  if (body == "Cust_Man_02") return 2;
  if (body == "Cust_Man_03") return 3;
  if (body == "Cust_Man_04") return 4;
  if (body == "Cust_Man_05") return 5;
  if (body == "Cust_Fem_00") return 6;
  if (body == "Cust_Fem_01") return 7;
  return -1;
}

int ParseShirtVariantIndex(const std::string& shirt, const std::string& shirt_asset) {
  int value = 0;
  if (std::sscanf(shirt.c_str(), "%d", &value) == 1 && value >= 1 && value <= 17) {
    return value - 1;
  }
  const size_t pos = shirt_asset.rfind("Shirt_");
  if (pos != std::string::npos &&
      std::sscanf(shirt_asset.c_str() + pos + 6, "%d", &value) == 1 &&
      value >= 1 && value <= 17) {
    return value - 1;
  }
  return 4;  // default built-in shirt variant 05
}

// Extract the decimal suffix after a known asset-name prefix (e.g. "Hair_Male_11" -> 11).
int AssetNameSuffix(const std::string& asset, const char* prefix) {
  const std::string p(prefix);
  if (asset.size() <= p.size() || asset.compare(0, p.size(), p) != 0) return -1;
  int value = 0;
  if (std::sscanf(asset.c_str() + p.size(), "%d", &value) != 1) return -1;
  return value;
}

int ParseSkinToneIndex(const std::string& skin_asset) {
  const size_t pos = skin_asset.rfind("Skin_");
  if (pos != std::string::npos) {
    int value = 0;
    if (std::sscanf(skin_asset.c_str() + pos + 5, "%d", &value) == 1 && value >= 1 &&
        value <= 3) {
      return value - 1;
    }
  }
  return 0;
}

int ParseHairIndex(const std::string& hair_asset, bool female) {
  if (hair_asset.empty()) return 0;
  if (female) {
    const int v = AssetNameSuffix(hair_asset, "Fem_Hair_");
    return (v >= 1 && v <= 15) ? v - 1 : 0;
  }
  const int v = AssetNameSuffix(hair_asset, "Hair_Male_");
  return (v >= 0 && v <= 16) ? v : 0;
}

int ParseEyeballIndex(const std::string& eyeball_asset, bool female) {
  const int v = AssetNameSuffix(eyeball_asset, female ? "Cust_Fem_eyeball_" : "Cust_Man_eyeball_");
  return (v >= 1 && v <= 4) ? v - 1 : 0;
}

u32 GuestAlloc(u8* base, const PPCContext& caller_ctx, u32 size) {
  PPCContext call = caller_ctx;
  call.r3.u64 = size;
  sub_825DAE10(call, base);
  return static_cast<u32>(call.r3.u32);
}

std::string TrimCopy(const std::string& in) {
  size_t a = 0;
  size_t b = in.size();
  while (a < b && std::isspace(static_cast<unsigned char>(in[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(in[b - 1]))) --b;
  return in.substr(a, b - a);
}

void LoadNewCharacterDefsOnce() {
  static bool loaded = false;
  if (loaded) return;
  loaded = true;
  NewCharacterState& st = NCState();
  const char* dirs_env = std::getenv("PDC_MOD_DIRS");
  if (!dirs_env || !*dirs_env) return;
  std::string dirs(dirs_env);
  size_t start = 0;
  while (start <= dirs.size()) {
    size_t end = dirs.find(';', start);
    if (end == std::string::npos) end = dirs.size();
    std::string dir = TrimCopy(dirs.substr(start, end - start));
    start = end + 1;
    if (dir.empty()) continue;
    const std::filesystem::path manifest = std::filesystem::path(dir) / "characters.json";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(manifest, ec)) continue;
    std::ifstream in(manifest, std::ios::binary);
    if (!in) continue;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    NCJson root;
    NCJsonParser parser(text);
    if (!parser.Parse(root) || root.type != NCJson::kObject) {
      REXLOG_WARN("MOD CHAR: cannot parse '{}'", manifest.string());
      continue;
    }
    const NCJson* arr = root.Find("characters");
    if (!arr || arr->type != NCJson::kArray) continue;
    for (const NCJson& item : arr->items) {
      if (item.type != NCJson::kObject) continue;
      auto field = [&](const char* key, const std::string& def = "") {
        const NCJson* v = item.Find(key);
        return v ? v->AsString(def) : def;
      };
      auto num = [&](const char* key, double def) {
        const NCJson* v = item.Find(key);
        return v ? v->AsNumber(def) : def;
      };
      NewCharacterDef def;
      def.id = field("id");
      def.prefix = field("prefix");
      def.first = field("first");
      def.last = field("last");
      def.nickname = field("nickname");
      def.body = field("body", "Cust_Man_00");
      def.shirt_index = ParseShirtVariantIndex(field("shirt", "05"), field("shirt_asset"));
      def.body_index = CustomBodyIndex(def.body);
      if (def.body_index < 0) {
        REXLOG_WARN("MOD CHAR: unknown body model '{}' for '{}'; using Cust_Man_00",
                    def.body, field("id"));
        def.body = "Cust_Man_00";
        def.body_index = 0;
      }
      def.walkout_song = field("walkout_song");
      def.base_pro = field("base_pro", "Taylor");
      def.rank = static_cast<int>(num("rank", 50));
      def.weight = static_cast<int>(num("weight", 24));
      def.nationality = static_cast<int>(num("nationality", 0));
      def.average = static_cast<float>(num("average", 90.0));
      const bool female = def.body_index >= 6;
      def.skin_asset = field("skin_asset", def.body + "_Skin_01");
      def.skin_index = ParseSkinToneIndex(def.skin_asset);
      def.hair_asset =
          field("hair_asset", female ? "Fem_Hair_01" : "Hair_Male_00");
      def.hair_index = ParseHairIndex(def.hair_asset, female);
      def.eyeball_asset =
          field("eyeball_asset", female ? "Cust_Fem_eyeball_01" : "Cust_Man_eyeball_01");
      def.eyeball_index = ParseEyeballIndex(def.eyeball_asset, female);
      def.glasses_index = 0;  // the custom appearance table has no glasses entries
      def.portrait_cell = static_cast<int>(num("portrait_cell", -1));
      if (def.portrait_cell < 0 || def.portrait_cell >= 32) def.portrait_cell = -1;
      if (def.prefix.empty()) {
        def.prefix = "ModChar0000";
      }
      if (def.prefix.size() < 11) {
        def.prefix.append(11 - def.prefix.size(), '0');
      }
      if (def.prefix.size() > 11) {
        def.prefix.resize(11);
      }
      {
        std::error_code skin_ec;
        const std::filesystem::path skin_file =
            std::filesystem::path(dir) / "Chars" / (def.prefix + "_Skin_01.asrBE");
        def.use_custom_skin = std::filesystem::is_regular_file(skin_file, skin_ec);
      }
      if (def.id.empty()) def.id = def.prefix;
      if (def.first.empty()) def.first = "Mod";
      if (def.last.empty()) def.last = def.prefix;
      if (def.walkout_song.empty()) {
        // keep empty: generic walk-in music is used
      } else {
        std::filesystem::path song(def.walkout_song);
        if (song.is_relative()) song = std::filesystem::path(dir) / song;
        def.walkout_song = song.string();
      }
      if (def.rank < 0) def.rank = 0;
      if (def.rank > 255) def.rank = 255;
      if (def.weight < 14) def.weight = 14;
      if (def.weight > 29) def.weight = 29;
      if (static_cast<int>(st.defs.size()) >= kNcMaxCharacters) {
        REXLOG_WARN("MOD CHAR: too many new characters; skipping '{}'", def.id);
        break;
      }
      st.defs.push_back(std::move(def));
    }
  }
  if (!st.defs.empty()) {
    REXLOG_INFO("MOD CHAR: {} new character definition(s) loaded", st.defs.size());
  }
}

void InjectNewCharacters(u8* base, const PPCContext& caller_ctx) {
  LoadNewCharacterDefsOnce();
  NewCharacterState& st = NCState();
  if (st.defs.empty()) return;
  const u32 old_count = ReadBe32(base, 0x828562B4);
  const u32 old_array = ReadBe32(base, 0x828562B8);
  if (old_count < 8 || old_count > kNcArrayEntries || old_array < 0x10000) return;
  if (st.injected_array && old_array == st.injected_array && old_count == st.injected_count) {
    // already injected in this process (array pointer still ours)
    return;
  }
  const u32 base_pro_count = old_count - 8;
  const int n = static_cast<int>(st.defs.size());
  const u32 new_count = old_count + static_cast<u32>(n);
  if (new_count > kNcArrayEntries) {
    REXLOG_WARN("MOD CHAR: dplr count limit reached; skipping injection");
    return;
  }

  // Clone the first pro dplr record (Taylor) for every new character.
  const u32 tmpl_obj = ReadBe32(base, old_array);
  if (tmpl_obj < 0x10000) {
    REXLOG_WARN("MOD CHAR: dplr template object missing");
    return;
  }

  // The title resolves custom appearance parts through stock variant tables. Custom
  // characters keep a valid stock shirt variant slot, and the name/resource hooks redirect
  // that slot's hash key to the character's unique <prefix>_Shirt_01 assets. Reserve slots
  // used by saved custom characters (and other new characters) so nothing gets overwritten.
  bool used_shirt[8][17] = {};
  bool used_skin[8][3] = {};
  for (u32 j = 0; j < 8; ++j) {
    const u32 obj = ReadBe32(base, old_array + (base_pro_count + j) * 4);
    if (obj < 0x10000) continue;
    const u32 sub = ReadBe32(base, obj + 136);
    if (sub < 0x10000) continue;
    if (ReadBe32(base, sub + 12) != 0) continue;  // pro-style appearance
    const u32 b = ReadBe32(base, sub + 0);
    const u32 sh = ReadBe32(base, sub + 8);
    const u32 sk = ReadBe32(base, sub + 4);
    if (b < 8 && sh < 17) used_shirt[b][sh] = true;
    if (b < 8 && sk < 3) used_skin[b][sk] = true;
  }
  for (int k = 0; k < n; ++k) {
    NewCharacterDef& def = st.defs[k];
    if (def.body_index < 0 || def.body_index > 7) def.body_index = 0;
    if (def.shirt_index < 0 || def.shirt_index > 16) def.shirt_index = 4;
    if (def.skin_index < 0 || def.skin_index > 2) def.skin_index = 0;
  }
  // Skin lookup slots are limited to the 3 stock tones per body. Characters without a custom
  // skin archive keep their exact stock skin tone, so reserve those slots first, then place
  // custom-skin characters (preferring their requested tone) into the remaining slots.
  for (int k = 0; k < n; ++k) {
    const NewCharacterDef& def = st.defs[k];
    if (!def.use_custom_skin) used_skin[def.body_index][def.skin_index] = true;
  }
  std::vector<char> skin_placed(static_cast<size_t>(n), 0);
  bool custom_skin_owner[8][3] = {};
  for (int pass = 0; pass < 2; ++pass) {
    for (int k = 0; k < n; ++k) {
      NewCharacterDef& def = st.defs[k];
      if (!def.use_custom_skin || skin_placed[static_cast<size_t>(k)]) continue;
      const int b = def.body_index;
      if (pass == 0) {
        if (used_skin[b][def.skin_index]) continue;
        used_skin[b][def.skin_index] = true;
        custom_skin_owner[b][def.skin_index] = true;
        def.lookup_skin_index = def.skin_index;
        skin_placed[static_cast<size_t>(k)] = 1;
      } else {
        for (int idx = 0; idx < 3; ++idx) {
          if (!used_skin[b][idx]) {
            used_skin[b][idx] = true;
            custom_skin_owner[b][idx] = true;
            def.lookup_skin_index = idx;
            skin_placed[static_cast<size_t>(k)] = 1;
            break;
          }
        }
      }
    }
  }
  for (int k = 0; k < n; ++k) {
    NewCharacterDef& def = st.defs[k];
    const int b = def.body_index;
    if (def.use_custom_skin && skin_placed[static_cast<size_t>(k)]) {
      char skin_name[64];
      std::snprintf(skin_name, sizeof(skin_name), "%s_Skin_%02d", def.body.c_str(),
                    def.lookup_skin_index + 1);
      def.stock_skin_key = Hash31Name(skin_name);
      def.custom_skin_key = Hash31Name(def.prefix + "_Skin_01");
      continue;
    }
    if (def.use_custom_skin) {
      // No free slot: fall back to a stock tone that is not redirected to another custom
      // skin archive when one exists.
      int fb = def.skin_index;
      if (custom_skin_owner[b][fb]) {
        for (int idx = 0; idx < 3; ++idx) {
          if (!custom_skin_owner[b][idx]) {
            fb = idx;
            break;
          }
        }
      }
      REXLOG_WARN("MOD CHAR: '{}' no free skin slot on body {}; custom skin texture skipped "
                  "(stock tone {})", def.id, b, fb + 1);
      def.use_custom_skin = false;
      def.lookup_skin_index = fb;
    } else {
      def.lookup_skin_index = def.skin_index;
    }
  }
  for (int k = 0; k < n; ++k) {
    NewCharacterDef& def = st.defs[k];
    const int b = def.body_index;
    const int desired = def.shirt_index;
    int chosen = -1;
    if (!used_shirt[b][desired]) {
      chosen = desired;
    } else {
      for (int idx = 0; idx < 17; ++idx) {
        if (!used_shirt[b][idx]) {
          chosen = idx;
          break;
        }
      }
    }
    if (chosen < 0) {
      REXLOG_WARN("MOD CHAR: no free shirt lookup slot for body {}; reusing variant {}",
                  b, desired + 1);
      chosen = desired;
    }
    used_shirt[b][chosen] = true;
    def.lookup_shirt_index = chosen;
    char stock_name[64];
    std::snprintf(stock_name, sizeof(stock_name), "%s_Shirt_%02d", def.body.c_str(), chosen + 1);
    def.stock_shirt_key = Hash31Name(stock_name);
    def.custom_shirt_key = Hash31Name(def.prefix + "_Shirt_01");
    def.stock_body_key = Hash31Name(def.body);
    def.custom_body_key = Hash31Name(def.prefix);
    def.stock_walkin_key = Hash31Name(def.body + "_Walkin");
    def.custom_walkin_key = Hash31Name(def.prefix + "_Walkin");
    if (chosen != desired) {
      REXLOG_INFO("MOD CHAR: '{}' stock shirt slot {} busy; using body {} shirt {} slot",
                  def.id, desired + 1, b, chosen + 1);
    }
  }

  const u32 block = GuestAlloc(base, caller_ctx, kNcBlockSize);
  if (block < 0x10000) {
    REXLOG_WARN("MOD CHAR: guest heap allocation failed");
    return;
  }
  NCScratchAlloc alloc{block, block + kNcBlockSize};
  const u32 array_addr = alloc.Alloc(kNcArrayEntries * 4, 4);
  if (!array_addr) {
    REXLOG_WARN("MOD CHAR: scratch allocation failed (array)");
    return;
  }

  // Pointer array: original pros, new characters, then the 8 save custom slots shifted.
  for (u32 i = 0; i < base_pro_count; ++i) {
    WriteBe32(base, array_addr + i * 4, ReadBe32(base, old_array + i * 4));
  }

  std::vector<u32> new_objs(n, 0);
  for (int k = 0; k < n; ++k) {
    NewCharacterDef& def = st.defs[k];
    const u32 obj = alloc.Alloc(188, 4);
    if (!obj) {
      REXLOG_WARN("MOD CHAR: scratch space exhausted");
      return;
    }
    std::memcpy(base + obj, base + tmpl_obj, 188);
    auto clone_sub = [&](u32 off, u32 size) -> u32 {
      const u32 src = ReadBe32(base, obj + off);
      if (src < 0x10000) return 0;
      const u32 dst = alloc.Alloc(size, 4);
      if (!dst) return 0;
      std::memcpy(base + dst, base + src, size);
      WriteBe32(base, obj + off, dst);
      return dst;
    };
    const u32 sub136 = clone_sub(136, 20);
    const u32 sub140 = clone_sub(140, 12);
    clone_sub(144, 2);
    clone_sub(148, 112);
    if (!sub136 || !sub140) {
      REXLOG_WARN("MOD CHAR: scratch space exhausted (subobjects)");
      return;
    }
    // Names: fixed 16/16/24 UTF-16BE units.
    WriteGuestWideFixed(base, obj + 8, 16, def.first);
    WriteGuestWideFixed(base, obj + 40, 16, def.last);
    WriteGuestWideFixed(base, obj + 72, 24, def.nickname);
    // Basic player record fields.
    WriteBe32(base, obj + 4, 1);  // pro-style record (+4 != 2 -> stats shown in PlayerSelect)
    base[obj + 121] = static_cast<u8>(100 + k);  // unique selectable category
    base[obj + 123] = static_cast<u8>(def.nationality & 0xFF);
    const u32 average_bits = std::bit_cast<u32>(def.average);
    WriteBe32(base, obj + 128, average_bits);
    base[obj + 160] = static_cast<u8>(def.rank & 0xFF);
    WriteBe32(base, obj + 152, base_pro_count + static_cast<u32>(k));
    // Dart weight lives in the high nibble of sub+140 byte 8 as (weight - 14).
    base[sub140 + 8] = static_cast<u8>((base[sub140 + 8] & 0x0F) | (((def.weight - 14) & 0x0F) << 4));

    // Custom-style appearance fields; stock tables supply body/skin/hair/eye/glasses
    // keys, and the shirt/skin keys are redirected to our per-character prefix assets.
    WriteBe32(base, sub136 + 0, static_cast<u32>(def.body_index));
    WriteBe32(base, sub136 + 4, static_cast<u32>(def.lookup_skin_index));
    WriteBe32(base, sub136 + 8, static_cast<u32>(def.lookup_shirt_index));
    WriteBe32(base, sub136 + 12, 0); // custom asset branch (not pro roster table)
    u32 look = 0x00020003u;
    look = (look & ~(0x1Fu << 23)) | ((static_cast<u32>(def.hair_index) & 0x1Fu) << 23);
    look = (look & ~(0xFu << 19)) | ((static_cast<u32>(def.eyeball_index) & 0xFu) << 19);
    look = (look & ~(0xFu << 28)) | ((static_cast<u32>(def.glasses_index) & 0xFu) << 28);
    WriteBe32(base, sub136 + 16, look);

    // Name nodes for <prefix>_Shirt_01 and (when present) <prefix>_Skin_01;
    // sub_82329D58 returns them when the title resolves our redirected stock keys.
    auto alloc_name_node = [&](const std::string& name, u32* out_node) -> bool {
      const u32 str_addr = alloc.Alloc(static_cast<u32>(name.size()) + 1, 1);
      if (!str_addr) return false;
      std::memcpy(base + str_addr, name.c_str(), name.size() + 1);
      const u32 node_addr = alloc.Alloc(4, 4);
      if (!node_addr) return false;
      WriteBe32(base, node_addr, str_addr);
      *out_node = node_addr;
      return true;
    };
    if (!alloc_name_node(def.prefix + "_Shirt_01", &def.shirt_name_node) ||
        (def.use_custom_skin &&
         !alloc_name_node(def.prefix + "_Skin_01", &def.skin_name_node))) {
      REXLOG_WARN("MOD CHAR: scratch space exhausted (name)");
      return;
    }

    def.guest_obj = obj;
    new_objs[k] = obj;
  }

  for (int k = 0; k < n; ++k) {
    WriteBe32(base, array_addr + (base_pro_count + static_cast<u32>(k)) * 4, new_objs[k]);
  }
  for (u32 j = 0; j < 8; ++j) {
    const u32 old_slot = base_pro_count + j;
    const u32 new_slot = base_pro_count + static_cast<u32>(n) + j;
    WriteBe32(base, array_addr + new_slot * 4, ReadBe32(base, old_array + old_slot * 4));
  }
  WriteBe32(base, 0x828562B8, array_addr);
  WriteBe32(base, 0x828562B4, new_count);
  st.injected_array = array_addr;
  st.injected_count = new_count;
  REXLOG_INFO("MOD CHAR: injected {} new roster character(s) (dplr count {} -> {}), array {:#x}",
              n, old_count, new_count, array_addr);
  for (const auto& def : st.defs) {
    REXLOG_INFO("MOD CHAR:   '{} {}' id={} obj={:#x} body={} skin={} hair={} eyes={} shirt_slot=v{:02d} skin_slot=v{:02d}{} portrait_cell={} song={}",
                def.first, def.last, def.id, def.guest_obj, def.body, def.skin_asset,
                def.hair_asset, def.eyeball_asset, def.lookup_shirt_index + 1,
                def.lookup_skin_index + 1, def.use_custom_skin ? " (custom skin)" : "",
                def.portrait_cell, def.walkout_song.empty() ? "(generic)" : def.walkout_song);
  }
}

// Generic world/menu reset also used when Common.asrBE is (re)loaded.
REX_DETOUR(sub_8232DC40, void, (PPCContext& ctx)) {
  if (ExperimentEnabled() && ServerMode()) PumpOnlineUiAction(ctx);
  original(ctx);
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  InjectNewCharacters(base, ctx);
  if (ExperimentEnabled() && ServerMode()) PumpOnlineUiAction(ctx);
}

// Name lookup for custom asset names (sub_82329D58 is a key -> node+4 BST lookup; the node
// stores a pointer to the NUL-terminated asset name string at +0). For each new character,
// both its reserved stock shirt key and its unique <prefix>_Shirt_01 key resolve to the
// character's own shirt asset name so the loader pulls the modded Asura archive.
REX_DETOUR(sub_82329D58, u32, (PPCContext& ctx, u32 tree, u32 key)) {
  if (ExperimentEnabled() && ServerMode()) PumpOnlineUiAction(ctx);
  const u32 ret = original(ctx, tree, key);
  for (const auto& def : NCState().defs) {
    if (def.shirt_name_node &&
        (key == def.stock_shirt_key || key == def.custom_shirt_key)) {
      return def.shirt_name_node;
    }
    if (def.use_custom_skin && def.skin_name_node &&
        (key == def.stock_skin_key || key == def.custom_skin_key)) {
      return def.skin_name_node;
    }
  }
  return ret;
}

// Resource lookup by name hash (sub_8213DFF0). The asset database registers each loaded
// archive under the hash of its own basename, while the character's stock appearance tables
// still yield stock keys for the reserved shirt variant, the body and the walk-in archive.
// Redirect those stock keys to the character's <prefix>* archives so preloading, model
// assembly and the walkout find the modded resources. Several new characters can share a
// stock body model, so every matching definition is tried before falling back to the stock
// lookup (which also covers saved custom characters when no new character archive is loaded).
REX_DETOUR(sub_8213DFF0, u32, (PPCContext& ctx, u32 key)) {
  if (ExperimentEnabled() && ServerMode()) PumpOnlineUiAction(ctx);
  const auto& defs = NCState().defs;
  for (const auto& def : defs) {
    if (!def.shirt_name_node) continue;
    if (def.stock_shirt_key && key == def.stock_shirt_key) {
      const u32 hit = original(ctx, def.custom_shirt_key);
      if (hit) {
        return hit;
      }
    }
    if (def.use_custom_skin && def.skin_name_node && def.stock_skin_key &&
        key == def.stock_skin_key) {
      const u32 hit = original(ctx, def.custom_skin_key);
      if (hit) {
        return hit;
      }
    }
  }
  for (const auto& def : defs) {
    if (!def.shirt_name_node) continue;
    if (def.stock_body_key && key == def.stock_body_key) {
      const u32 hit = original(ctx, def.custom_body_key);
      if (hit) {
        return hit;
      }
    } else if (def.stock_walkin_key && key == def.stock_walkin_key) {
      const u32 hit = original(ctx, def.custom_walkin_key);
      if (hit) {
        return hit;
      }
    }
  }
  return original(ctx, key);
}

// PlayerSelect / Results / InGame portrait lookup (sub_8232E6C0(obj, out1, out2)).
// The stock routine maps the dplr category byte at obj+121 to a 256x256 cell of the
// player_select_texture_nextgen atlas and writes four floats (u0,v0,u1,v1) to out2.
// New characters get a blank atlas cell patched with their generated portrait by the
// toolkit mod GUI overlays; return that cell's UV rectangle for them.
REX_DETOUR(sub_8232E6C0, void, (PPCContext& ctx, u32 obj, u32 out1, u32 out2)) {
  if (ExperimentEnabled() && ServerMode()) PumpOnlineUiAction(ctx);
  original(ctx, obj, out1, out2);
  if (obj < 0x10000 || out2 < 0x10000) return;
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  if (!base) return;
  const int category = base[obj + 121];
  const auto& defs = NCState().defs;
  for (size_t k = 0; k < defs.size(); ++k) {
    const auto& def = defs[k];
    if (def.portrait_cell < 0) continue;
    if (obj != def.guest_obj && category != 100 + static_cast<int>(k)) continue;
    const int col = def.portrait_cell % 8;
    const int row = def.portrait_cell / 8;
    const float u0 = static_cast<float>(col * 128) / 1024.0f;
    const float v0 = static_cast<float>(row * 128) / 512.0f;
    const float u1 = static_cast<float>(col * 128 + 127) / 1024.0f;
    const float v1 = static_cast<float>(row * 128 + 127) / 512.0f;
    WriteBe32(base, out2 + 0, std::bit_cast<u32>(u0));
    WriteBe32(base, out2 + 4, std::bit_cast<u32>(v0));
    WriteBe32(base, out2 + 8, std::bit_cast<u32>(u1));
    WriteBe32(base, out2 + 12, std::bit_cast<u32>(v1));
    return;
  }
}

// Walk-out music / DMT selection for new roster characters.
void StartWalkoutSong(const std::string& path, const std::string& who);

REX_DETOUR(sub_82342228, void, (PPCContext& ctx, u32 slot)) {
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  u32 match_slot = 0xFFFFFFFF;
  if (slot == 5) {
    match_slot = ReadBe32(base, 0x828534E8);
  } else if (slot == 6) {
    match_slot = ReadBe32(base, 0x828534EC);
  }
  if (match_slot != 0xFFFFFFFF) {
    const u32 count = ReadBe32(base, 0x828562A8);
    if (match_slot < count) {
      const u32 array = ReadBe32(base, 0x828562A4);
      const u32 player = array >= 0x10000 ? ReadBe32(base, array + match_slot * 4) : 0;
      const u32 dplr = player >= 0x10000 ? ReadBe32(base, player + 8) : 0;
      const auto& defs = NCState().defs;
      for (size_t k = 0; k < defs.size(); ++k) {
        if (defs[k].guest_obj == dplr && dplr != 0) {
          if (!defs[k].walkout_song.empty()) {
            StopWalkoutSong("next walkout");
            StartWalkoutSong(defs[k].walkout_song, defs[k].first + " " + defs[k].last);
            return;  // suppress the default DMT walk-in track
          }
          // No custom song: let the title play its generic custom walk-in track.
          break;
        }
      }
    }
  }
  original(ctx, slot);
}

std::mutex g_walkout_mutex;
std::mutex g_walkout_load_mutex;
std::vector<float> g_walkout_pcm;
std::atomic<size_t> g_walkout_pos{0};
std::atomic<bool> g_walkout_ready{false};
std::atomic<bool> g_walkout_active{false};
std::string g_walkout_loaded_path;

void StartWalkoutSong(const std::string& path, const std::string& who) {
  if (path.empty()) return;
  std::lock_guard<std::mutex> load_lock(g_walkout_load_mutex);
  if (g_walkout_loaded_path != path || g_walkout_pcm.empty()) {
    std::vector<float> pcm;
    if (!LoadWav48kStereo(path.c_str(), pcm)) {
      REXLOG_WARN("MOD CHAR: cannot load walkout WAV '{}'", path);
      return;
    }
    {
      std::lock_guard<std::mutex> lock(g_walkout_mutex);
      g_walkout_pcm = std::move(pcm);
      g_walkout_pos.store(0);
      g_walkout_ready.store(true);
      g_walkout_active.store(true);
    }
    g_walkout_loaded_path = path;
    REXLOG_INFO("MOD CHAR: loaded walkout song '{}' for {} ({} stereo frames)", path, who,
                g_walkout_pcm.size() / 2);
  } else {
    std::lock_guard<std::mutex> lock(g_walkout_mutex);
    g_walkout_pos.store(0);
    g_walkout_ready.store(true);
    g_walkout_active.store(true);
  }
  REXLOG_INFO("MOD CHAR: playing walkout song for {} ('{}')", who, path);
}

void StopWalkoutSong(const char* reason) {
  if (!g_walkout_active.exchange(false, std::memory_order_acq_rel)) {
    return;
  }
  g_walkout_ready.store(false, std::memory_order_release);
  REXLOG_INFO("MOD CHAR: stopped walkout song after {} frames ({})", g_walkout_pos.load(), reason);
}

void MixWalkoutIntoFrame(u8* base, u32 samples_ptr) {
  if (!g_walkout_ready.load(std::memory_order_acquire) || samples_ptr < 0x10000) {
    return;
  }
  std::lock_guard<std::mutex> lock(g_walkout_mutex);
  if (!g_walkout_ready.load(std::memory_order_relaxed)) return;
  constexpr size_t kSamples = 256;
  const size_t frames = g_walkout_pcm.size() / 2;
  const size_t pos = g_walkout_pos.load(std::memory_order_relaxed);
  if (pos >= frames) {
    g_walkout_ready.store(false, std::memory_order_release);
    if (g_walkout_active.exchange(false, std::memory_order_acq_rel)) {
      REXLOG_INFO("MOD CHAR: walkout song finished after {} frames", frames);
    }
    return;
  }
  const size_t n = (frames - pos) < kSamples ? (frames - pos) : kSamples;
  u8* p = base + samples_ptr;
  for (size_t i = 0; i < n; ++i) {
    const float l = g_walkout_pcm[(pos + i) * 2] * 0.85f;
    const float r = g_walkout_pcm[(pos + i) * 2 + 1] * 0.85f;
    u8* pl = p + i * 4;                // FL
    u8* pr = p + (kSamples + i) * 4;   // FR
    float vl = ReadBeF32(pl) + l;
    float vr = ReadBeF32(pr) + r;
    if (vl > 1.0f) vl = 1.0f;
    if (vl < -1.0f) vl = -1.0f;
    if (vr > 1.0f) vr = 1.0f;
    if (vr < -1.0f) vr = -1.0f;
    WriteBeF32(pl, vl);
    WriteBeF32(pr, vr);
  }
  if (pos + n >= frames) {
    g_walkout_ready.store(false, std::memory_order_release);
    if (g_walkout_active.exchange(false, std::memory_order_acq_rel)) {
      REXLOG_INFO("MOD CHAR: walkout song finished after {} frames", frames);
    }
  } else {
    g_walkout_pos.store(pos + n, std::memory_order_relaxed);
  }
}

REX_HOOK_RAW(__imp__XAudioSubmitRenderDriverFrame) {
  MixSetBreakIntoFrame(base, ctx.r4.u32);
  MixWalkoutIntoFrame(base, ctx.r4.u32);
  static PPCFunc* s_submit = nullptr;
  if (!s_submit) {
    for (const auto& entry : rex::kernel::GetExports(rex::kernel::ExportModule::kXboxkrnl)) {
      if (entry.name == "XAudioSubmitRenderDriverFrame") {
        s_submit = entry.fn;
        break;
      }
    }
  }
  if (SetBreakSongPath() != nullptr) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      REXLOG_INFO("MOD SETBREAK: audio submit hook active (forward={})", s_submit != nullptr);
    }
  }
  if (s_submit) {
    s_submit(ctx, base);
  } else {
    ctx.r3.u64 = 0;
  }
}

// Online match per-dart scoring handler (match object vtable[+36], vtable 0x82107324): the
// tick's sub_8237E6C0 decodes the result and calls this to subtract points, enforce double-in
// (entry flag at match+160+12*player) and double-out checkout, handle busts and leg wins.
// PDC_ONLINE_TEST_PLAY=1 overrides the dart's hit byte to a deterministic checkout-aware target
// so an automated two-window run can finish legs/matches with scripted input.
REX_DETOUR(sub_82382AD0, void, (PPCContext& ctx, u32 obj, u32 res)) {
  TvLogoSetActive(true);
  if (g_set_break_active.load(std::memory_order_acquire)) {
    StopSetBreakSong("next set");
  }
  StopWalkoutSong("match play");
  const bool exp = ExperimentEnabled();
  const bool trace = exp && std::getenv("PDC_ONLINE_TRACE") != nullptr;
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  u32 player = 0, rem0 = 0, flag0 = 0;
  const u8 orig_hit = (res >= 0x10000) ? base[res + 36] : 0;
  if (exp && obj >= 0x10000 && res >= 0x10000 && ReadBe32(base, obj) == 0x82107324u) {
    player = ReadBe32(base, obj + 24);
    if (player < 4) {
      rem0 = ReadBe32(base, obj + 152 + 12 * player);
      flag0 = base[obj + 160 + 12 * player];
      const char* play = std::getenv("PDC_ONLINE_TEST_PLAY");
      bool host0_mode =
          play != nullptr && (std::strcmp(play, "host0") == 0 || std::strcmp(play, "host0fast") == 0);
      if (play != nullptr && std::strcmp(play, "host0sets") == 0) {
        host0_mode = true;
      }
      if (play != nullptr && std::strcmp(play, "host0fast") == 0) {
        // Test-only: shorten the match to 1 set of best-of-3 legs (first to 2) so an automated
        // run reaches the set/match-end flow quickly. [0x828534BC]=sets, [0x828534B4]=legs/set.
        WriteBe32(base, 0x828534BC, 1);
        WriteBe32(base, 0x828534B4, 3);
      } else if (play != nullptr && std::strcmp(play, "host0sets") == 0) {
        // Test-only: 2 sets of best-of-1 leg to exercise the between-sets flow quickly.
        WriteBe32(base, 0x828534BC, 2);
        WriteBe32(base, 0x828534B4, 1);
      }
      if (play != nullptr && rem0 > 0 && rem0 <= 1000) {
        u32 hit = orig_hit;
        if (host0_mode && player != 0) {
          hit = 0;  // player 1 never scores, host wins every leg
        } else if (rem0 <= 40 && (rem0 & 1) == 0) {
          const u32 v = rem0 / 2;  // checkout: double v
          if (v >= 1 && v <= 20) hit = (v << 2) | 2;
        } else if (flag0 != 0) {
          hit = (rem0 > 40) ? ((20u << 2) | 2) : (1u << 2);  // double 20 opens double-in
        } else if (rem0 == 121) {
          hit = (20u << 2);  // treble 20 -> 61
        } else if (rem0 == 61) {
          hit = (7u << 2) | 1;  // treble 7 (21) -> 40
        } else if (rem0 & 1) {
          hit = (rem0 > 121) ? ((20u << 2) | 1) : (1u << 2);  // T20 while high, else single 1
        } else if (rem0 > 60) {
          hit = (20u << 2) | 1;  // treble 20 = 60
        } else {
          hit = (20u << 2);  // single 20 = 20
        }
        base[res + 36] = static_cast<u8>(hit);
      }
      if (ServerMode() && (player == 0 || player == 1)) {
        const u32 hit = base[res + 36];
        const u32 sector = hit >> 2;
        const u32 mult = (hit & 2) ? 2u : ((hit & 1) ? 3u : 1u);
        const u32 score = sector * mult;
        const u32 local_index = g_local_is_host ? 0u : 1u;
        std::lock_guard<std::mutex> lk(g_match_stats.mutex);
        if (g_match_stats.awaiting_new_leg) {
          g_match_stats.awaiting_new_leg = false;
          g_match_stats.leg_starter = static_cast<int>(player);
        }
        if (player == local_index) {
          ++g_match_stats.darts;
          g_match_stats.points += score;
        }
      }
    }
  }
  if (trace) {
    REXLOG_INFO("ONLINE DART: obj={:#x} res={:#x} player={} rem={} flag={} hit={:#x}->{:#x}", obj, res,
                player, rem0, flag0, orig_hit, res >= 0x10000 ? base[res + 36] : 0);
  }
  original(ctx, obj, res);
  if (trace && obj >= 0x10000 && player < 4) {
    REXLOG_INFO("ONLINE DART:   after rem={} flag={} obj32={} obj44={} obj46={}",
                ReadBe32(base, obj + 152 + 12 * player), base[obj + 160 + 12 * player],
                ReadBe32(base, obj + 32), base[obj + 44], base[obj + 46]);
  }
}

// Leg-win bookkeeping: called from the match tick when a leg is checked out (byte +46 set).
// Logs the winner and the per-player leg/set counters (globals 0x82853494..) after the update.
REX_DETOUR(sub_8237A100, void, (PPCContext& ctx, u32 winner)) {
  original(ctx, winner);
  if (!ExperimentEnabled()) {
    return;
  }
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  if (ServerMode() && (winner == 0 || winner == 1)) {
    const u32 local_index = g_local_is_host ? 0u : 1u;
    std::lock_guard<std::mutex> lk(g_match_stats.mutex);
    ++g_match_stats.legs_played;
    if (winner == local_index) {
      ++g_match_stats.legs_won;
      if (g_match_stats.leg_starter >= 0 &&
          g_match_stats.leg_starter != static_cast<int>(local_index)) {
        ++g_match_stats.lwat;
      }
    }
    g_match_stats.awaiting_new_leg = true;
    g_match_stats.leg_starter = -1;
  }
  // W/L bookkeeping: when the match-over flag (0x82853241) is set, this leg was the match
  // winner. Player index 0 = session host, 1 = guest.
  static bool match_result_recorded = false;
  const bool match_over = base[0x82853241] != 0;
  if (match_over && !match_result_recorded) {
    match_result_recorded = true;
    if (winner == 0 || winner == 1) {
      const u32 local_index = g_local_is_host ? 0u : 1u;
      RecordMatchResult(winner == local_index);
    } else {
      REXLOG_INFO("ONLINE RESULT: winner={} (team/unknown) — not recorded", winner);
    }
  } else if (!match_over) {
    match_result_recorded = false;
  }
  if (std::getenv("PDC_ONLINE_TRACE") != nullptr) {
    REXLOG_INFO("ONLINE LEG: winner={} legs=[{},{}] sets=[{},{}] sets4={} leg#={} target={} end={}",
                winner, ReadBe32(base, 0x82853494), ReadBe32(base, 0x82853498),
                ReadBe32(base, 0x828534A4), ReadBe32(base, 0x828534A8), ReadBe32(base, 0x8285348C),
                ReadBe32(base, 0x828534C0), ReadBe32(base, 0x828534BC), base[0x82853241]);
  }
}

void BeginMatchEndSong() {
  if (g_match_end_announced.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  StopWalkoutSong("match end");
  StartSetBreakSong("match end", true);
}

// The title's dynamic-music reset (called on level/menu transitions) also ends a set-break
// or match-end song, so leaving the match/results doesn't leave it playing over the menu.
// The one exception is the results-screen music setup below, where the match-end song is
// intentionally kept alive over the final score screen.
REX_DETOUR(sub_8224C960, void, (PPCContext& ctx)) {
  if (ExperimentEnabled() && ServerMode()) PumpOnlineUiAction(ctx);
  const bool preserve_match_end =
      g_in_stats_music_transition.load(std::memory_order_acquire) && MatchEndSongActive();
  StopWalkoutSong("music reset");
  if (preserve_match_end) {
    REXLOG_INFO("MOD SETBREAK: keeping match-end song across results music transition");
  } else {
    StopSetBreakSong("music reset");
    g_match_end_announced.store(false, std::memory_order_release);
  }
  TvLogoSetActive(false);
  original(ctx);
}

// Results screen music setup (sub_8235D750) checks for the game's PDCDarts_Stats track,
// resets dynamic music and starts it. While the match-end song is active we let the reset
// run but keep our song playing and skip starting PDCDarts_Stats so the two don't overlap.
REX_DETOUR(sub_8235D750, void, (PPCContext& ctx, u32 flag)) {
  const bool preserve = MatchEndSongActive();
  if (preserve) g_in_stats_music_transition.store(true, std::memory_order_release);
  original(ctx, flag);
  if (preserve) g_in_stats_music_transition.store(false, std::memory_order_release);
}

REX_DETOUR(sub_8224CA18, void, (PPCContext& ctx, u32 music_id)) {
  constexpr u32 kResultsMusicId = 0x33A8ED25u;  // hash31("PDCDarts_Stats")
  if (music_id == kResultsMusicId &&
      g_in_stats_music_transition.load(std::memory_order_acquire) && MatchEndSongActive()) {
    REXLOG_INFO("MOD SETBREAK: skipping results music while match-end song plays");
    return;
  }
  original(ctx, music_id);
}

// Set/match evaluator: called from the leg-win handler after updating the score counters.
// When the per-player set counts increase (a set was just won), start the between-sets song,
// or the match-end song if this set ended the match. leg counters (0x82853494/98) are reset
// here as well; sets (0x828534A4/A8), match-over flag 0x82853241.
REX_DETOUR(sub_82379E08, void, (PPCContext& ctx)) {
  TvLogoSetActive(true);
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  const u32 sets_before = ReadBe32(base, 0x828534A4) + ReadBe32(base, 0x828534A8);
  original(ctx);
  const u32 sets_after = ReadBe32(base, 0x828534A4) + ReadBe32(base, 0x828534A8);
  if (sets_after > sets_before) {
    if (base[0x82853241] != 0) {
      BeginMatchEndSong();
    } else {
      StopWalkoutSong("set break");
      StartSetBreakSong("set break", false);
    }
  }
}

// Alternate match-over path used by party/other game modes: watch the match-over flag
// transition 0 -> 1 and start the same match-end song (guard avoids double starts).
REX_DETOUR(sub_82329908, void, (PPCContext& ctx, u32 a, u32 b, u32 c)) {
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  const u8 was_over = base[0x82853241];
  original(ctx, a, b, c);
  if (was_over == 0 && base[0x82853241] != 0) {
    BeginMatchEndSong();
  }
}

// Intro logo FMVs are scheduled by sub_822AA268 (r3 = filename; the call blocks until the
// video finishes). With PDC_SKIP_INTRO set by the launcher's "Skip intro to main menu"
// option, skip the three boot logos so the frontend loads right away; in-game/menu FMVs are
// left untouched.
REX_HOOK_RAW(sub_822AA268) {
  if (std::getenv("PDC_SKIP_INTRO") != nullptr) {
    const std::string name = ReadGuestCString(base, ctx.r3.u32);
    if (name == "OG_logo" || name == "PDC_logo" || name == "redoubt") {
      REXLOG_INFO("PDC: skipping intro FMV '{}'", name);
      ctx.r3.u64 = 0;
      return;
    }
  }
  __imp__sub_822AA268(ctx, base);
}

// ---------------------------------------------------------------------------
// Leaderboard server bridge: sub_823BCF70 starts an async Xam stats enumeration for
// board index r7 (0..5); sub_823BD730 fills the caller's buffer on the pending enumerate
// call. We bypass the SDK enumerator and feed rows fetched from the PDC server.
// ---------------------------------------------------------------------------
REX_DETOUR(sub_823BCF70, u32,
           (PPCContext& ctx, u32 a, u32 b, u32 c, u32 d, u32 board_idx, u32 bufsize_ptr,
            u32 handle_ptr)) {
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  if (!ExperimentEnabled() || !ServerMode() || bufsize_ptr < 0x10000 || handle_ptr < 0x10000) {
    return original(ctx, a, b, c, d, board_idx, bufsize_ptr, handle_ptr);
  }
  const u32 board = board_idx <= 5 ? board_idx : 0;
  std::vector<LbRow> rows;
  std::string resp;
  char extra[32];
  std::snprintf(extra, sizeof(extra), "\"board\":%u", board);
  if (ServerRequest("leaderboard", extra, resp, 2500)) {
    ParseLeaderboardRows(resp, rows);
  } else {
    REXLOG_INFO("ONLINE LB: leaderboard request failed (board {})", board);
  }
  const u32 ncols = LbColumnsForBoard(board);
  u32 n = static_cast<u32>(rows.size());
  if (n > 100) n = 100;
  const u32 needed = 8 + 16 + n * (48 + ncols * 24);
  WriteBe32(base, bufsize_ptr, needed);
  u32 handle = 0;
  {
    std::lock_guard<std::mutex> lk(g_lb_mutex);
    handle = g_lb_next_handle++;
    g_lb_requests[handle] = LbRequestState{board, std::move(rows)};
  }
  WriteBe32(base, handle_ptr, handle);
  REXLOG_INFO("ONLINE LB: start board={} rows={} size={} handle={:#x}", board, n, needed, handle);
  ctx.r3.u64 = 0;
  return 0;
}

REX_DETOUR(sub_823BD730, u32,
           (PPCContext& ctx, u32 handle, u32 buffer_ptr, u32 buffer_size, u32 arg4, u32 overlapped_ptr)) {
  if (!ExperimentEnabled() || !ServerMode()) {
    return original(ctx, handle, buffer_ptr, buffer_size, arg4, overlapped_ptr);
  }
  LbRequestState state;
  bool found = false;
  {
    std::lock_guard<std::mutex> lk(g_lb_mutex);
    auto it = g_lb_requests.find(handle);
    if (it != g_lb_requests.end()) {
      state = it->second;
      found = true;
    }
  }
  if (!found) {
    return original(ctx, handle, buffer_ptr, buffer_size, arg4, overlapped_ptr);
  }
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  const u32 bytes = FillLeaderboardBuffer(base, buffer_ptr, buffer_size, state.board, state.rows);
  if (overlapped_ptr >= 0x10000) {
    WriteBe32(base, overlapped_ptr + 0, 0);       // Internal: completed (not ERROR_IO_PENDING)
    WriteBe32(base, overlapped_ptr + 4, bytes);   // InternalHigh: bytes written
    WriteBe32(base, overlapped_ptr + 20, 0);
    WriteBe32(base, overlapped_ptr + 24, bytes ? 0u : 0x80004005u);  // result checked by caller
  }
  REXLOG_INFO("ONLINE LB: enumerate handle={:#x} board={} rows={} bytes={} -> pending/complete",
              handle, state.board, state.rows.size(), bytes);
  ctx.r3.u64 = 997;  // ERROR_IO_PENDING: caller polls the completed overlapped block
  return 997;
}

REX_DETOUR(sub_823BC290, u32, (PPCContext& ctx, u32 handle)) {
  if (ExperimentEnabled() && ServerMode()) {
    std::lock_guard<std::mutex> lk(g_lb_mutex);
    auto it = g_lb_requests.find(handle);
    if (it != g_lb_requests.end()) {
      g_lb_requests.erase(it);
      ctx.r3.u64 = 1;
      return 1;
    }
  }
  return original(ctx, handle);
}

// Match initialization: reset per-match stats and apply party/tournament config overrides.
REX_DETOUR(sub_82379228, void, (PPCContext& ctx, u32 config)) {
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  g_match_end_announced.store(false, std::memory_order_release);
  if (ExperimentEnabled() && ServerMode()) {
    ResetMatchStats();
    ApplyOnlineConfigOverrides(base);
  }
  original(ctx, config);
  ApplyOnlineOverridesToGlobals(base);
}

REX_DETOUR(sub_823794A0, void, (PPCContext& ctx, u32 obj)) {
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  g_match_end_announced.store(false, std::memory_order_release);
  if (ExperimentEnabled() && ServerMode()) {
    ResetMatchStats();
  }
  original(ctx, obj);
  ApplyOnlineOverridesToGlobals(base);
}

// ---------------------------------------------------------------------------
// In-game online hub bridge (party games + tournaments) and Quit Game menu.
// ---------------------------------------------------------------------------
namespace {

std::atomic<int> g_ui_pending_action{0};  // 1=CreateGame, 2=BeginAutomatch, 3=CancelAutomatch

void PumpOnlineUiAction(PPCContext& ctx) {
  const int action = g_ui_pending_action.exchange(0, std::memory_order_acq_rel);
  if (action == 0) {
    return;
  }
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  u32 addr = 0;
  const char* what = "";
  if (action == 1) {
    addr = 0x823617A0;  // Frontend.Lobby.CreateGame
    what = "CreateGame";
  } else if (action == 2) {
    addr = 0x8221CFE0;  // Asura.Matchmaking.BeginAutomatch
    what = "BeginAutomatch";
  } else if (action == 3) {
    addr = 0x8221D010;  // Asura.Matchmaking.CancelAutomatch
    what = "CancelAutomatch";
  } else {
    return;
  }
  auto fn = REX_RUNTIME()->FindFunction(addr);
  if (!fn) {
    REXLOG_WARN("ONLINE UI: guest function {:#x} ({}) not found", addr, what);
    return;
  }
  REXLOG_INFO("ONLINE UI: running guest action {} ({:#x})", what, addr);
  rex::ppc::Call<void>(ctx, base, **fn, 0u);
}

void QuitGameThunk(PPCContext& ctx, u8* base) {
  (void)ctx;
  (void)base;
  REXLOG_INFO("ONLINE UI: Quit Game selected - shutting down");
  rex::app::RequestShutdown(0);
}

void RegisterQuitCallback(PPCContext& ctx) {
  static u32 name_guest = 0;
  static u32 fnptr_guest = 0;
  static u32 thunk_guest = 0;
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  if (!base) return;
  if (name_guest == 0) {
    const char* kQuitCallback = "PdcProtour.MainMenu.OnQuitGamePressedX";
    const size_t chars = std::strlen(kQuitCallback) + 1;
    const u32 name_size = static_cast<u32>((chars * 2 + 15) & ~15u);
    auto& heap = REX_RUNTIME()->GetGuestHeap();
    const u32 nm = heap.SystemHeapAlloc(name_size, 0x10, 0);
    const u32 fn = heap.SystemHeapAlloc(0x10, 0x10, 0);
    if (nm == 0 || fn == 0) {
      REXLOG_WARN("ONLINE UI: could not allocate guest memory for quit callback");
      return;
    }
    for (size_t i = 0; i < chars; ++i) {
      base[nm + i * 2 + 0] = 0;
      base[nm + i * 2 + 1] = static_cast<u8>(kQuitCallback[i]);
    }
    auto thunk = REX_RUNTIME()->AllocateThunk(
        reinterpret_cast<::PPCFunc*>(&QuitGameThunk));
    if (!thunk) {
      REXLOG_WARN("ONLINE UI: could not allocate guest thunk for quit callback");
      return;
    }
    thunk_guest = *thunk;
    WriteBe32(base, fn, thunk_guest);
    name_guest = nm;
    fnptr_guest = fn;
    REXLOG_INFO("ONLINE UI: registered {} (name {:#x}, fn {:#x}, thunk {:#x})", kQuitCallback,
                name_guest, fnptr_guest, thunk_guest);
  }
  auto reg = REX_RUNTIME()->FindFunction(0x821FC3E0);
  if (!reg) {
    REXLOG_WARN("ONLINE UI: callback registrar 0x821FC3E0 not found");
    return;
  }
  rex::ppc::Call<void>(ctx, base, **reg, name_guest, 0u, fnptr_guest, 0u);
}

}  // namespace

// Make the online menu's "Party Games and Tournaments" row active and clickable, and use
// the same row in private-match pages to open the in-game hub.
REX_DETOUR(sub_822BE7A0, u32, (PPCContext& ctx)) {
  if (!ExperimentEnabled() || !ServerMode()) {
    return original(ctx);
  }
  PumpOnlineUiAction(ctx);
  u8* base = REX_RUNTIME()->GetMembase().GetBase();
  constexpr u32 kPlayerInPartyAddr = 0x82855ADF;
  if (base) {
    const u8 prev = base[kPlayerInPartyAddr];
    base[kPlayerInPartyAddr] = 1;
    const u32 ret = original(ctx);
    base[kPlayerInPartyAddr] = prev;
    return ret;
  }
  return original(ctx);
}

REX_DETOUR(sub_822145D8, u32, (PPCContext& ctx)) {
  if (ExperimentEnabled() && ServerMode()) {
    PumpOnlineUiAction(ctx);
  }
  return original(ctx);
}

REX_DETOUR(sub_822BE8A8, void, (PPCContext& ctx)) {
  if (ExperimentEnabled() && ServerMode()) {
    REXLOG_INFO("ONLINE UI: opening party/tournament hub from online menu");
    pdcui::OpenHub(0);
    ctx.r3.u64 = 1;
    return;
  }
  original(ctx);
}

REX_DETOUR(sub_82365C00, void, (PPCContext& ctx)) {
  original(ctx);
  RegisterQuitCallback(ctx);
}

namespace pdcui {

bool ServerReady() {
  return ExperimentEnabled() && ServerMode();
}

std::string PlayerName() {
  return ::PlayerName();
}

bool ServerRequest(const char* cmd, const std::string& extra_json, std::string& out,
                   int timeout_ms) {
  std::string resp;
  if (!::ServerRequest(cmd, extra_json, resp, timeout_ms)) {
    return false;
  }
  out = std::move(resp);
  return true;
}

void RequestHostMatch(int mode, int sets, int legs) {
  EnsureOnlineOverridesInit();
  g_online_ovr_mode.store(mode >= 0 && mode <= 18 ? mode : -1);
  g_online_ovr_sets.store(sets > 0 && sets <= 99 ? sets : -1);
  g_online_ovr_legs.store(legs > 0 && legs <= 99 ? legs : -1);
  REXLOG_INFO("ONLINE UI: host match requested (mode={}, sets={}, legs={})", mode, sets, legs);
  g_ui_pending_action.store(1, std::memory_order_release);
}

void RequestQuickMatch() {
  EnsureOnlineOverridesInit();
  g_online_ovr_mode.store(-1);
  g_online_ovr_sets.store(-1);
  g_online_ovr_legs.store(-1);
  REXLOG_INFO("ONLINE UI: quick match requested");
  g_ui_pending_action.store(2, std::memory_order_release);
}

void RequestCancelQuickMatch() {
  REXLOG_INFO("ONLINE UI: cancel quick match requested");
  g_ui_pending_action.store(3, std::memory_order_release);
}

}  // namespace pdcui
