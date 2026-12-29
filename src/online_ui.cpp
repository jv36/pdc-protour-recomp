// In-game online hub rendered as a host-side ImGui dialog over the title window.
//
// The hub lets the player pick party-game rules or create/join/start online
// tournaments entirely from inside the game. Server requests run on a worker
// thread; guest-side actions (creating a lobby / starting matchmaking) are
// queued through pdcui::RequestHostMatch / RequestQuickMatch and executed by
// the online hooks from the guest thread.

#include "online_ui.h"

#include <imgui.h>
#include <rex/logging/log_category.h>
#include <rex/ui/ui_system.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xinput.h>

namespace pdcui {
namespace {

struct GameDef {
  int id;
  const char* name;
};

constexpr GameDef kGames[] = {
    {1, "Standard 301"},
    {2, "Standard 501"},
    {3, "Standard 701"},
    {4, "301 - Double In"},
    {5, "501 - Double In"},
    {6, "701 - Double In"},
    {7, "Around The Clock"},
    {8, "Around The Clock - Doubles 'n' Trebles"},
    {9, "Black 'n' White"},
    {10, "Cricket US"},
    {11, "Cricket UK"},
    {12, "Fives"},
    {13, "Half It"},
    {14, "Killer"},
    {15, "Knockout"},
    {16, "Odd Man In"},
    {17, "Shanghai"},
    {18, "Twenty One"},
};
constexpr int kGameCount = static_cast<int>(sizeof(kGames) / sizeof(kGames[0]));

const char* GameName(int id) {
  for (const auto& g : kGames) {
    if (g.id == id) return g.name;
  }
  return "Standard 501";
}

int GameIndex(int id) {
  for (int i = 0; i < kGameCount; ++i) {
    if (kGames[i].id == id) return i;
  }
  return 1;
}

constexpr int kChoiceCounts[] = {1, 3, 5};
constexpr int kSetLegChoices = 3;

struct UiMatch {
  int round = 0;
  int slot = 0;
  std::string p1;
  std::string p2;
  std::string winner;
  std::string status;
  bool lobby_open = false;
};

struct UiTournament {
  bool valid = false;
  int id = 0;
  std::string name;
  std::string host;
  int game_mode = 1;
  int sets = 1;
  int legs = 3;
  std::string status;
  std::string champion;
  std::vector<std::string> players;
  std::vector<UiMatch> matches;
  std::string you;
  std::string role;
  std::string opponent;
  bool champion_you = false;
};

// ---------------------------------------------------------------------------
// Small JSON helpers (the server uses compact one-line JSON).
// ---------------------------------------------------------------------------

void SkipWs(const std::string& s, size_t& p) {
  while (p < s.size() &&
         (s[p] == ' ' || s[p] == '\n' || s[p] == '\r' || s[p] == '\t')) {
    ++p;
  }
}

size_t ValuePos(const std::string& s, const char* key, size_t from = 0) {
  const std::string pat = std::string("\"") + key + "\":";
  const size_t p = s.find(pat, from);
  if (p == std::string::npos) return p;
  return p + pat.size();
}

bool ParseJsonStringAt(const std::string& s, size_t& p, std::string& out) {
  out.clear();
  if (p >= s.size() || s[p] != '"') return false;
  ++p;
  while (p < s.size()) {
    const char c = s[p++];
    if (c == '"') return true;
    if (c != '\\') {
      out.push_back(c);
      continue;
    }
    if (p >= s.size()) return false;
    const char e = s[p++];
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
        if (p + 4 > s.size()) return false;
        unsigned code = 0;
        for (int i = 0; i < 4; ++i) {
          const char h = s[p++];
          code <<= 4;
          if (h >= '0' && h <= '9') code |= static_cast<unsigned>(h - '0');
          else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned>(h - 'a' + 10);
          else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned>(h - 'A' + 10);
        }
        if (code < 0x80) {
          out.push_back(static_cast<char>(code));
        } else {
          out.push_back('?');
        }
        break;
      }
      default: out.push_back(e); break;
    }
  }
  return false;
}

std::string GetStr(const std::string& s, const char* key, size_t from = 0) {
  const size_t p = ValuePos(s, key, from);
  if (p == std::string::npos) return {};
  size_t q = p;
  SkipWs(s, q);
  if (q >= s.size() || s[q] != '"') return {};
  std::string out;
  if (!ParseJsonStringAt(s, q, out)) return {};
  return out;
}

int GetInt(const std::string& s, const char* key, int def = 0, size_t from = 0) {
  const size_t p = ValuePos(s, key, from);
  if (p == std::string::npos) return def;
  return static_cast<int>(std::strtol(s.c_str() + p, nullptr, 10));
}

bool GetBool(const std::string& s, const char* key, bool def = false, size_t from = 0) {
  const size_t p = ValuePos(s, key, from);
  if (p == std::string::npos) return def;
  return s.compare(p, 4, "true") == 0;
}

size_t SkipJsonValue(const std::string& s, size_t p) {
  SkipWs(s, p);
  if (p >= s.size()) return p;
  if (s[p] == '"') {
    std::string dummy;
    if (!ParseJsonStringAt(s, p, dummy)) return s.size();
    return p;
  }
  if (s[p] == '{' || s[p] == '[') {
    const char open = s[p];
    const char close = open == '{' ? '}' : ']';
    int depth = 0;
    while (p < s.size()) {
      if (s[p] == '"') {
        std::string dummy;
        if (!ParseJsonStringAt(s, p, dummy)) return s.size();
        continue;
      }
      if (s[p] == open) ++depth;
      else if (s[p] == close) {
        --depth;
        if (depth == 0) return p + 1;
      }
      ++p;
    }
    return p;
  }
  while (p < s.size() && s[p] != ',' && s[p] != '}' && s[p] != ']' &&
         s[p] != ' ' && s[p] != '\n' && s[p] != '\r' && s[p] != '\t') {
    ++p;
  }
  return p;
}

bool ExtractArrayItems(const std::string& s, const char* key, std::vector<std::string>& out) {
  out.clear();
  const size_t p = ValuePos(s, key);
  if (p == std::string::npos) return false;
  size_t q = p;
  SkipWs(s, q);
  if (q >= s.size() || s[q] != '[') return false;
  ++q;
  while (q < s.size()) {
    SkipWs(s, q);
    if (q >= s.size()) break;
    if (s[q] == ']') return true;
    if (s[q] == ',') {
      ++q;
      continue;
    }
    const size_t start = q;
    q = SkipJsonValue(s, q);
    if (q <= start || q > s.size()) return false;
    out.push_back(s.substr(start, q - start));
  }
  return false;
}

std::vector<std::string> GetStringArray(const std::string& s, const char* key) {
  std::vector<std::string> out;
  std::vector<std::string> raw;
  if (!ExtractArrayItems(s, key, raw)) return out;
  for (const auto& item : raw) {
    size_t p = 0;
    SkipWs(item, p);
    std::string str;
    if (p < item.size() && item[p] == '"' && ParseJsonStringAt(item, p, str)) {
      out.push_back(std::move(str));
    }
  }
  return out;
}

std::vector<std::string> GetObjectArray(const std::string& s, const char* key) {
  std::vector<std::string> out;
  std::vector<std::string> raw;
  if (!ExtractArrayItems(s, key, raw)) return out;
  for (const auto& item : raw) {
    size_t p = 0;
    SkipWs(item, p);
    if (p < item.size() && item[p] == '{') out.push_back(item.substr(p));
  }
  return out;
}

std::string FriendlyError(const std::string& resp, const std::string& fallback) {
  std::string err = GetStr(resp, "error");
  if (err.empty()) return fallback;
  if (err == "bad_token") return "Session expired. Sign in again from the launcher.";
  if (err == "no_open_tournament")
    return "No open tournament to join. Create one first.";
  if (err == "no_such_tournament") return "That tournament no longer exists.";
  if (err == "tournament_not_open") return "That tournament has already started or finished.";
  if (err == "tournament_full") return "That tournament is full (8 players max).";
  if (err == "need_two_players") return "At least two players are needed to start.";
  if (err == "not_tournament_host") return "Only the tournament host can start it.";
  if (err == "relay_full") return "Server has no free relay slots right now.";
  return err;
}

bool ParseTournamentObject(const std::string& obj, UiTournament& t) {
  // Handles both full tournament_status responses and compact list entries.
  t = UiTournament{};
  if (ValuePos(obj, "tournament_id") != std::string::npos) {
    t.id = GetInt(obj, "tournament_id");
  } else {
    t.id = GetInt(obj, "id");
  }
  t.name = GetStr(obj, "name");
  t.host = GetStr(obj, "host");
  t.game_mode = GetInt(obj, "game_mode", 1);
  t.sets = GetInt(obj, "sets", 1);
  t.legs = GetInt(obj, "legs", 3);
  t.status = GetStr(obj, "status");
  if (ValuePos(obj, "champion") != std::string::npos) t.champion = GetStr(obj, "champion");
  t.you = GetStr(obj, "you");
  t.role = GetStr(obj, "role");
  t.opponent = GetStr(obj, "opponent");
  t.champion_you = GetBool(obj, "champion_you", false);
  t.players = GetStringArray(obj, "players");
  for (const auto& mo : GetObjectArray(obj, "matches")) {
    UiMatch m;
    m.round = GetInt(mo, "round");
    m.slot = GetInt(mo, "slot");
    m.p1 = GetStr(mo, "p1");
    m.p2 = GetStr(mo, "p2");
    m.winner = GetStr(mo, "winner");
    m.status = GetStr(mo, "status");
    m.lobby_open = GetBool(mo, "lobby_open", false);
    t.matches.push_back(std::move(m));
  }
  t.valid = t.id > 0;
  return t.valid;
}

// Returns false when the JSON is not a tournament_status object.
bool ParseTournamentStatus(const std::string& resp, UiTournament& t) {
  if (ValuePos(resp, "tournament") == std::string::npos) return false;
  const size_t tp = ValuePos(resp, "tournament");
  size_t q = tp;
  SkipWs(resp, q);
  if (q >= resp.size() || resp[q] == 'n') return false;  // null
  return ParseTournamentObject(resp, t);
}

std::vector<UiTournament> ParseTournamentList(const std::string& resp) {
  std::vector<UiTournament> out;
  for (const auto& obj : GetObjectArray(resp, "tournaments")) {
    UiTournament t;
    if (ParseTournamentObject(obj, t)) out.push_back(std::move(t));
  }
  return out;
}

// ---------------------------------------------------------------------------
// Shared UI state (allocated once; worker thread reads/writes under mu).
// ---------------------------------------------------------------------------

struct UiState {
  std::mutex mu;
  std::condition_variable cv;
  std::deque<std::function<void()>> tasks;
  bool worker_started = false;

  bool has_tour = false;
  int focus_tid = 0;
  UiTournament tour;
  std::vector<UiTournament> open_tours;
  std::string status_msg;
  bool busy = false;
  std::string busy_label;
  std::chrono::steady_clock::time_point last_poll{};
  bool poll_requested = true;

  // Presentation choices (UI thread only, plus captured values when queueing tasks).
  int party_mode_idx = 0;       // Standard 301
  int tour_mode_idx = 1;        // Standard 501
  int tour_sets_idx = 1;        // 3 sets
  int tour_legs_idx = 1;        // 3 legs
  bool searching = false;
  int search_origin = 0;        // 0 party, 1 tournament
  std::chrono::steady_clock::time_point search_since{};
};

UiState& State() {
  static UiState* state = new UiState();
  return *state;
}

std::atomic<bool> g_open{false};
std::atomic<int> g_tab{0};
std::atomic<bool> g_just_opened{false};
bool g_dialog_registered = false;
rex::ui::IUISystem* g_ui = nullptr;

bool IsVisible() { return g_open.load(std::memory_order_acquire); }
int ActiveTab() { return g_tab.load(std::memory_order_relaxed); }

void SetMessage(const std::string& msg) {
  UiState& st = State();
  std::lock_guard<std::mutex> lk(st.mu);
  st.status_msg = msg;
}

void HideOverlay() {
  UiState& st = State();
  bool was_searching = false;
  {
    std::lock_guard<std::mutex> lk(st.mu);
    was_searching = st.searching;
    st.searching = false;
  }
  if (was_searching) {
    RequestCancelQuickMatch();
  }
  g_open.store(false, std::memory_order_release);
}

void RefreshTournamentNow(bool also_list) {
  UiState& st = State();
  if (!ServerReady()) {
    std::lock_guard<std::mutex> lk(st.mu);
    st.has_tour = false;
    st.open_tours.clear();
    st.status_msg = "Not signed in for online play.";
    return;
  }
  int focus = 0;
  {
    std::lock_guard<std::mutex> lk(st.mu);
    focus = st.focus_tid;
  }
  std::string extra;
  if (focus > 0) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "\"tournament_id\":%d", focus);
    extra = buf;
  }
  std::string resp;
  UiTournament tour;
  bool has_tour = false;
  if (ServerRequest("tournament_status", extra, resp, 2500)) {
    if (ValuePos(resp, "tournament") != std::string::npos) {
      if (ParseTournamentStatus(resp, tour)) {
        has_tour = true;
      } else {
        has_tour = false;
      }
    }
  } else {
    std::lock_guard<std::mutex> lk(st.mu);
    st.status_msg = "Server unreachable.";
    st.last_poll = std::chrono::steady_clock::now();
    return;
  }
  std::vector<UiTournament> open;
  if (also_list) {
    std::string lresp;
    if (ServerRequest("list_tournaments", "", lresp, 2500)) {
      open = ParseTournamentList(lresp);
    }
  }
  {
    std::lock_guard<std::mutex> lk(st.mu);
    if (has_tour) {
      st.tour = std::move(tour);
      st.has_tour = true;
      st.focus_tid = st.tour.id;
    } else if (focus == 0) {
      st.has_tour = false;
      st.tour = UiTournament{};
    }
    if (also_list) {
      st.open_tours = std::move(open);
    }
    st.last_poll = std::chrono::steady_clock::now();
  }
}

void WorkerLoop() {
  UiState& st = State();
  while (true) {
    std::function<void()> task;
    bool do_poll = false;
    {
      std::unique_lock<std::mutex> lk(st.mu);
      st.cv.wait_for(lk, std::chrono::milliseconds(200), [&] {
        return !st.tasks.empty() || st.poll_requested;
      });
      if (!st.tasks.empty()) {
        task = std::move(st.tasks.front());
        st.tasks.pop_front();
      } else {
        const auto now = std::chrono::steady_clock::now();
        if (IsVisible() && ActiveTab() == 1 && ServerReady()) {
          if (st.poll_requested ||
              std::chrono::duration_cast<std::chrono::milliseconds>(now - st.last_poll).count() >=
                  1200) {
            do_poll = true;
            st.poll_requested = false;
          }
        }
      }
    }
    if (task) {
      task();
      continue;
    }
    if (do_poll) {
      RefreshTournamentNow(true);
    }
  }
}

void EnsureWorker() {
  UiState& st = State();
  std::lock_guard<std::mutex> lk(st.mu);
  if (st.worker_started) return;
  st.worker_started = true;
  std::thread(WorkerLoop).detach();
}

void QueueTask(std::function<void()> fn) {
  EnsureWorker();
  UiState& st = State();
  {
    std::lock_guard<std::mutex> lk(st.mu);
    st.tasks.push_back(std::move(fn));
  }
  st.cv.notify_one();
}

void RequestPoll(bool list) {
  {
    UiState& st = State();
    std::lock_guard<std::mutex> lk(st.mu);
    st.poll_requested = true;
  }
  if (list) {
    QueueTask([] { RefreshTournamentNow(true); });
  }
  State().cv.notify_one();
}

// ---------------------------------------------------------------------------
// UI actions
// ---------------------------------------------------------------------------

void BeginSearching(int origin) {
  UiState& st = State();
  {
    std::lock_guard<std::mutex> lk(st.mu);
    st.searching = true;
    st.search_origin = origin;
    st.search_since = std::chrono::steady_clock::now();
  }
  RequestQuickMatch();
}

void ActionCreateTournament(int game_mode, int sets, int legs) {
  EnsureWorker();
  {
    UiState& st = State();
    std::lock_guard<std::mutex> lk(st.mu);
    st.busy = true;
    st.busy_label = "Creating tournament...";
  }
  QueueTask([game_mode, sets, legs] {
    char extra[160];
    std::snprintf(extra, sizeof(extra),
                  "\"game_mode\":%d,\"sets\":%d,\"legs\":%d", game_mode, sets, legs);
    std::string resp;
    std::string msg;
    UiTournament t;
    bool ok = ServerRequest("create_tournament", extra, resp, 3500);
    bool good = ok && ParseTournamentStatus(resp, t);
    if (good) {
      UiState& st = State();
      {
        std::lock_guard<std::mutex> lk(st.mu);
        st.tour = t;
        st.has_tour = true;
        st.focus_tid = t.id;
      }
      msg = "Tournament created: " + t.name +
            ". Waiting for players to join; press Start Tournament when ready.";
      RefreshTournamentNow(true);
    } else {
      msg = ok ? FriendlyError(resp, "Could not create tournament.")
               : "Server unreachable.";
    }
    UiState& st = State();
    {
      std::lock_guard<std::mutex> lk(st.mu);
      st.busy = false;
      st.busy_label.clear();
      st.status_msg = msg;
    }
  });
}

void ActionJoinTournament(int tid) {
  EnsureWorker();
  {
    UiState& st = State();
    std::lock_guard<std::mutex> lk(st.mu);
    st.busy = true;
    st.busy_label = "Joining tournament...";
  }
  QueueTask([tid] {
    char extra[64];
    std::snprintf(extra, sizeof(extra), "\"tournament_id\":%d", tid);
    std::string resp;
    std::string msg;
    UiTournament t;
    bool ok = ServerRequest("join_tournament", extra, resp, 3500);
    bool good = ok && ParseTournamentStatus(resp, t);
    if (good) {
      UiState& st = State();
      {
        std::lock_guard<std::mutex> lk(st.mu);
        st.tour = t;
        st.has_tour = true;
        st.focus_tid = t.id;
      }
      msg = "Joined " + t.name + ". Waiting for the host to start.";
      RefreshTournamentNow(true);
    } else {
      msg = ok ? FriendlyError(resp, "Could not join tournament.")
               : "Server unreachable.";
    }
    UiState& st = State();
    {
      std::lock_guard<std::mutex> lk(st.mu);
      st.busy = false;
      st.busy_label.clear();
      st.status_msg = msg;
    }
  });
}

void ActionStartTournament(int tid) {
  EnsureWorker();
  {
    UiState& st = State();
    std::lock_guard<std::mutex> lk(st.mu);
    st.busy = true;
    st.busy_label = "Starting tournament...";
  }
  QueueTask([tid] {
    char extra[64];
    std::snprintf(extra, sizeof(extra), "\"tournament_id\":%d", tid);
    std::string resp;
    std::string msg;
    UiTournament t;
    bool ok = ServerRequest("start_tournament", extra, resp, 3500);
    bool good = ok && ParseTournamentStatus(resp, t);
    if (good) {
      UiState& st = State();
      {
        std::lock_guard<std::mutex> lk(st.mu);
        st.tour = t;
        st.has_tour = true;
        st.focus_tid = t.id;
      }
      msg = "Tournament started!";
      RefreshTournamentNow(true);
    } else {
      msg = ok ? FriendlyError(resp, "Could not start tournament.")
               : "Server unreachable.";
    }
    UiState& st = State();
    {
      std::lock_guard<std::mutex> lk(st.mu);
      st.busy = false;
      st.busy_label.clear();
      st.status_msg = msg;
    }
  });
}

void ActionLeaveTournament(int tid) {
  EnsureWorker();
  {
    UiState& st = State();
    std::lock_guard<std::mutex> lk(st.mu);
    st.busy = true;
    st.busy_label = "Leaving tournament...";
  }
  QueueTask([tid] {
    char extra[64];
    std::snprintf(extra, sizeof(extra), "\"tournament_id\":%d", tid);
    std::string resp;
    bool ok = ServerRequest("leave_tournament", extra, resp, 3500);
    std::string msg;
    if (ok && GetBool(resp, "ok", false)) {
      UiState& st = State();
      {
        std::lock_guard<std::mutex> lk(st.mu);
        st.has_tour = false;
        st.tour = UiTournament{};
        st.focus_tid = 0;
        st.open_tours = {};
      }
      msg = "Left tournament.";
      RefreshTournamentNow(true);
    } else {
      msg = ok ? FriendlyError(resp, "Could not leave tournament.")
               : "Server unreachable.";
    }
    UiState& st = State();
    {
      std::lock_guard<std::mutex> lk(st.mu);
      st.busy = false;
      st.busy_label.clear();
      st.status_msg = msg;
    }
  });
}

// ---------------------------------------------------------------------------
// Gamepad polling -> ImGui navigation keys
// ---------------------------------------------------------------------------

struct PadState {
  bool prev_valid = false;
  WORD prev_buttons = 0;
};

void FeedGamepad(ImGuiIO& io, PadState& pad, bool& pad_back_pressed) {
  pad_back_pressed = false;
  XINPUT_STATE xs{};
  const DWORD res = XInputGetState(0, &xs);
  WORD buttons = 0;
  if (res == ERROR_SUCCESS) {
    buttons = xs.Gamepad.wButtons;
    const SHORT lx = xs.Gamepad.sThumbLX;
    const SHORT ly = xs.Gamepad.sThumbLY;
    if (ly > 16000) buttons |= XINPUT_GAMEPAD_DPAD_UP;
    if (ly < -16000) buttons |= XINPUT_GAMEPAD_DPAD_DOWN;
    if (lx < -16000) buttons |= XINPUT_GAMEPAD_DPAD_LEFT;
    if (lx > 16000) buttons |= XINPUT_GAMEPAD_DPAD_RIGHT;
  }
  const WORD prev = pad.prev_valid ? pad.prev_buttons : 0;
  auto set_key = [&](WORD mask, ImGuiKey key) {
    const bool down = (buttons & mask) != 0;
    const bool was = (prev & mask) != 0;
    if (down != was) {
      io.AddKeyEvent(key, down);
    }
  };
  // Always release keys on the first frame with XInput absent.
  set_key(XINPUT_GAMEPAD_DPAD_UP, ImGuiKey_GamepadDpadUp);
  set_key(XINPUT_GAMEPAD_DPAD_DOWN, ImGuiKey_GamepadDpadDown);
  set_key(XINPUT_GAMEPAD_DPAD_LEFT, ImGuiKey_GamepadDpadLeft);
  set_key(XINPUT_GAMEPAD_DPAD_RIGHT, ImGuiKey_GamepadDpadRight);
  set_key(XINPUT_GAMEPAD_A, ImGuiKey_GamepadFaceDown);
  set_key(XINPUT_GAMEPAD_B, ImGuiKey_GamepadFaceRight);
  set_key(XINPUT_GAMEPAD_START, ImGuiKey_GamepadStart);
  set_key(XINPUT_GAMEPAD_BACK, ImGuiKey_GamepadBack);
  pad_back_pressed = res == ERROR_SUCCESS && (buttons & XINPUT_GAMEPAD_B) != 0 &&
                     (prev & XINPUT_GAMEPAD_B) == 0;
  pad.prev_valid = res == ERROR_SUCCESS;
  pad.prev_buttons = buttons;
}

// ---------------------------------------------------------------------------
// Widgets
// ---------------------------------------------------------------------------

bool SelectorCombo(const char* label, int* index, const char* const* names, int count) {
  bool changed = false;
  ImGui::PushID(label);
  ImGui::TextUnformatted(label);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.62f);
  if (ImGui::BeginCombo("##combo", names[*index])) {
    for (int i = 0; i < count; ++i) {
      const bool selected = (i == *index);
      if (ImGui::Selectable(names[i], selected)) {
        *index = i;
        changed = true;
      }
      if (selected) ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  ImGui::PopID();
  return changed;
}

bool AccentButton(const char* label, const ImVec2& size = ImVec2(0, 0)) {
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.56f, 0.10f, 0.11f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.74f, 0.14f, 0.15f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.86f, 0.20f, 0.18f, 1.0f));
  const bool clicked = ImGui::Button(label, size);
  ImGui::PopStyleColor(3);
  return clicked;
}

bool TabButton(const char* label, bool active, const ImVec2& size) {
  if (active) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.11f, 0.12f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.68f, 0.13f, 0.14f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.72f, 0.15f, 0.15f, 1.0f));
  } else {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.10f, 0.10f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.30f, 0.12f, 0.12f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.42f, 0.12f, 0.12f, 1.0f));
  }
  const bool clicked = ImGui::Button(label, size);
  ImGui::PopStyleColor(3);
  return clicked;
}

void DrawPartyTab(UiState& st, bool focus_primary) {
  bool searching = false;
  int mode_idx = 0;
  {
    std::lock_guard<std::mutex> lk(st.mu);
    searching = st.searching;
    mode_idx = st.party_mode_idx;
  }
  if (searching) {
    int origin = 0;
    {
      std::lock_guard<std::mutex> lk(st.mu);
      origin = st.search_origin;
    }
    ImGui::Dummy(ImVec2(0, 18));
    const char* title = origin == 1 ? "Waiting for Tournament Match" : "Finding an Opponent";
    ImGui::TextColored(ImVec4(1.0f, 0.86f, 0.55f, 1.0f), "%s...", title);
    ImGui::TextWrapped(
        origin == 1
            ? "Searching for your tournament opponent's match. When they open the lobby, "
              "the game will join automatically."
            : "Your game is searching the server for an open match. The host's party "
              "rules will be applied when you connect.");
    ImGui::Dummy(ImVec2(0, 12));
    if (ImGui::Button("Cancel Search", ImVec2(220, 0))) {
      RequestCancelQuickMatch();
      std::lock_guard<std::mutex> lk(st.mu);
      st.searching = false;
      st.status_msg = "Match search cancelled.";
    }
    return;
  }

  ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.68f, 1.0f), "PARTY GAMES ONLINE");
  ImGui::Separator();
  ImGui::Dummy(ImVec2(0, 4));
  ImGui::TextWrapped(
      "Play a full party game against another player online. The host's game and rules "
      "are sent to the opponent when the match starts.");
  ImGui::Dummy(ImVec2(0, 10));

  const char* names[kGameCount];
  for (int i = 0; i < kGameCount; ++i) names[i] = kGames[i].name;
  SelectorCombo("Game", &mode_idx, names, kGameCount);
  {
    std::lock_guard<std::mutex> lk(st.mu);
    st.party_mode_idx = mode_idx;
  }

  ImGui::Dummy(ImVec2(0, 16));
  if (AccentButton("Host Party Game", ImVec2(250, 0))) {
    const int mode_id = kGames[mode_idx].id;
    RequestHostMatch(mode_id, -1, -1);
    HideOverlay();
    return;
  }
  if (focus_primary) ImGui::SetItemDefaultFocus();
  ImGui::SameLine();
  if (ImGui::Button("Find Party Game", ImVec2(250, 0))) {
    std::lock_guard<std::mutex> lk(st.mu);
    st.searching = true;
    st.search_origin = 0;
    st.search_since = std::chrono::steady_clock::now();
    st.status_msg = "Searching for a party game...";
    RequestQuickMatch();
  }
  ImGui::Dummy(ImVec2(0, 8));
  ImGui::TextDisabled(
      "Host opens a lobby with the selected game. Find joins the next open lobby and "
      "receives its rules automatically.");
}

void DrawTournamentTab(UiState& st, bool focus_primary) {
  bool has_tour = false;
  bool busy = false;
  int focus_tid = 0;
  UiTournament tour;
  std::vector<UiTournament> open_tours;
  std::string status_msg;
  std::string busy_label;
  bool searching = false;
  int mode_idx = 0, sets_idx = 0, legs_idx = 0;
  {
    std::lock_guard<std::mutex> lk(st.mu);
    has_tour = st.has_tour;
    tour = st.tour;
    open_tours = st.open_tours;
    status_msg = st.status_msg;
    busy = st.busy;
    busy_label = st.busy_label;
    searching = st.searching;
    focus_tid = st.focus_tid;
    mode_idx = st.tour_mode_idx;
    sets_idx = st.tour_sets_idx;
    legs_idx = st.tour_legs_idx;
  }
  if (searching) {
    ImGui::Dummy(ImVec2(0, 18));
    ImGui::TextColored(ImVec4(1.0f, 0.86f, 0.55f, 1.0f), "Waiting for Tournament Match...");
    ImGui::TextWrapped(
        "Searching for the match your tournament opponent opened. When the lobby is "
        "available your game will join it automatically.");
    ImGui::Dummy(ImVec2(0, 12));
    if (ImGui::Button("Cancel Search", ImVec2(220, 0))) {
      RequestCancelQuickMatch();
      std::lock_guard<std::mutex> lk(st.mu);
      st.searching = false;
      st.status_msg = "Match search cancelled.";
    }
    return;
  }

  ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.68f, 1.0f), "ONLINE TOURNAMENTS");
  ImGui::Separator();
  ImGui::Dummy(ImVec2(0, 4));

  if (!has_tour) {
    const int mode_id = kGames[mode_idx].id;
    const int sets = kChoiceCounts[sets_idx];
    const int legs = kChoiceCounts[legs_idx];
    ImGui::TextWrapped(
        "Create a single-elimination tournament (2 to 8 players) or join an open one. "
        "The server pairs opponents each round; the winner advances automatically.");
    ImGui::Dummy(ImVec2(0, 8));

    const char* names[kGameCount];
    for (int i = 0; i < kGameCount; ++i) names[i] = kGames[i].name;
    SelectorCombo("Game", &mode_idx, names, kGameCount);
    static const char* kSetNames[3] = {"1 Set", "3 Sets", "5 Sets"};
    static const char* kLegNames[3] = {"1 Leg", "3 Legs", "5 Legs"};
    SelectorCombo("Sets", &sets_idx, kSetNames, kSetLegChoices);
    SelectorCombo("Legs", &legs_idx, kLegNames, kSetLegChoices);
    {
      std::lock_guard<std::mutex> lk(st.mu);
      st.tour_mode_idx = mode_idx;
      st.tour_sets_idx = sets_idx;
      st.tour_legs_idx = legs_idx;
    }
    ImGui::Dummy(ImVec2(0, 10));
    if (AccentButton(busy ? "Creating..." : "Create Tournament", ImVec2(250, 0)) && !busy) {
      ActionCreateTournament(mode_id, sets, legs);
    }
    if (focus_primary) ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    if (ImGui::Button("Refresh", ImVec2(120, 0))) {
      RequestPoll(true);
    }
    ImGui::Dummy(ImVec2(0, 14));
    ImGui::Separator();
    ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.75f, 1.0f), "Open Tournaments");
    bool any_open = false;
    for (const auto& t : open_tours) {
      if (t.status != "open") continue;
      any_open = true;
      const std::string line = t.name + "  -  " + t.host + "  (" +
                               std::to_string(t.players.size()) + "/8)  " +
                               GameName(t.game_mode) + ", " +
                               std::to_string(t.sets) + " set(s), " +
                               std::to_string(t.legs) + " leg(s)";
      ImGui::TextUnformatted(line.c_str());
      ImGui::SameLine();
      ImGui::PushID(t.id);
      if (ImGui::Button(busy ? "Joining..." : "Join", ImVec2(110, 0)) && !busy) {
        ActionJoinTournament(t.id);
      }
      ImGui::PopID();
    }
    if (!any_open) {
      ImGui::TextDisabled("No open tournaments. Create one above, then invite players to join.");
    }
  } else {
    // Current tournament view.
    const char* status = tour.status.c_str();
    ImVec4 status_col = ImVec4(1.0f, 0.78f, 0.45f, 1.0f);
    if (tour.status == "active") status_col = ImVec4(0.60f, 0.95f, 0.55f, 1.0f);
    if (tour.status == "completed") status_col = ImVec4(1.0f, 0.86f, 0.40f, 1.0f);
    ImGui::Text("%s", tour.name.c_str());
    ImGui::SameLine();
    ImGui::TextColored(status_col, "[%s]", status);
    ImGui::Text("Host: %s   Rules: %s, %d set(s), %d leg(s)", tour.host.c_str(),
                GameName(tour.game_mode), tour.sets, tour.legs);
    {
      std::string players;
      for (size_t i = 0; i < tour.players.size(); ++i) {
        if (i) players += ", ";
        players += tour.players[i];
      }
      if (players.empty()) players = "(none yet)";
      ImGui::TextWrapped("Players (%d/8): %s", static_cast<int>(tour.players.size()),
                         players.c_str());
    }
    ImGui::Dummy(ImVec2(0, 6));

    const bool is_host = !tour.host.empty() && !tour.you.empty() &&
                         _stricmp(tour.host.c_str(), tour.you.c_str()) == 0;
    if (tour.status == "open") {
      if (is_host) {
        ImGui::TextWrapped(
            "You are hosting this tournament. Share the server so friends can join; "
            "press Start Tournament when at least two players are listed.");
        ImGui::Dummy(ImVec2(0, 6));
        const bool can_start = tour.players.size() >= 2 && !busy;
        if (can_start) {
          if (AccentButton("Start Tournament", ImVec2(230, 0))) {
            ActionStartTournament(tour.id);
          }
        } else {
          ImGui::BeginDisabled();
          AccentButton("Start Tournament", ImVec2(230, 0));
          ImGui::EndDisabled();
        }
        ImGui::SameLine();
        if (ImGui::Button(busy ? "Working..." : "Cancel Tournament", ImVec2(200, 0)) &&
            !busy) {
          ActionLeaveTournament(tour.id);
        }
      } else {
        ImGui::TextWrapped("Waiting for the host to start the tournament.");
        if (ImGui::Button(busy ? "Working..." : "Leave Tournament", ImVec2(200, 0)) &&
            !busy) {
          ActionLeaveTournament(tour.id);
        }
      }
      ImGui::SameLine();
      if (ImGui::Button("Refresh", ImVec2(110, 0))) RequestPoll(true);
    } else if (tour.status == "active") {
      if (tour.role == "host" && !tour.opponent.empty()) {
        ImGui::TextColored(ImVec4(0.65f, 1.0f, 0.65f, 1.0f), "You are HOME vs %s",
                           tour.opponent.c_str());
        ImGui::TextWrapped(
            "Create the match and wait on the match screen. Your opponent will find "
            "the reserved tournament lobby from their game.");
        ImGui::Dummy(ImVec2(0, 6));
        if (AccentButton("Host Tournament Match", ImVec2(270, 0))) {
          RequestHostMatch(tour.game_mode, tour.sets, tour.legs);
          HideOverlay();
          return;
        }
      } else if (tour.role == "guest" && !tour.opponent.empty()) {
        ImGui::TextColored(ImVec4(0.65f, 0.85f, 1.0f, 1.0f), "You are AWAY from %s",
                           tour.opponent.c_str());
        ImGui::TextWrapped(
            "Wait for your opponent to open the match, then press Find Match. If the "
            "lobby is not open yet, the game keeps searching until it appears.");
        ImGui::Dummy(ImVec2(0, 6));
        if (AccentButton("Find Tournament Match", ImVec2(270, 0))) {
          {
            std::lock_guard<std::mutex> lk(st.mu);
            st.searching = true;
            st.search_origin = 1;
            st.search_since = std::chrono::steady_clock::now();
            st.status_msg = "Searching for tournament match...";
          }
          RequestQuickMatch();
          return;
        }
      } else {
        ImGui::TextWrapped(
            "You have no match in the current round. You may have been eliminated or "
            "are waiting for another result to finish. Refresh to check again.");
      }
      ImGui::SameLine();
      if (ImGui::Button("Refresh", ImVec2(110, 0))) RequestPoll(true);
      // Bracket summary
      if (!tour.matches.empty()) {
        ImGui::Dummy(ImVec2(0, 8));
        ImGui::Separator();
        ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.75f, 1.0f), "Bracket");
        for (const auto& m : tour.matches) {
          const std::string a = m.p1.empty() ? "Bye" : m.p1;
          const std::string b = m.p2.empty() ? "Bye" : m.p2;
          std::string result;
          if (!m.winner.empty()) result = "  ->  " + m.winner;
          else if (m.lobby_open) result = "  [lobby open]";
          else result = "  [pending]";
          ImGui::BulletText("Round %d: %s vs %s%s", m.round, a.c_str(), b.c_str(),
                            result.c_str());
        }
      }
    } else if (tour.status == "completed") {
      if (tour.champion_you) {
        ImGui::TextColored(ImVec4(1.0f, 0.88f, 0.35f, 1.0f),
                           "You are the champion of %s!", tour.name.c_str());
      } else {
        ImGui::TextWrapped("%s is complete. Champion: %s", tour.name.c_str(),
                           tour.champion.empty() ? "unknown" : tour.champion.c_str());
      }
      if (!tour.matches.empty()) {
        ImGui::Dummy(ImVec2(0, 6));
        for (const auto& m : tour.matches) {
          if (m.winner.empty()) continue;
          const std::string a = m.p1.empty() ? "Bye" : m.p1;
          const std::string b = m.p2.empty() ? "Bye" : m.p2;
          ImGui::BulletText("Round %d: %s vs %s -> %s", m.round, a.c_str(), b.c_str(),
                            m.winner.c_str());
        }
      }
      ImGui::Dummy(ImVec2(0, 8));
      if (AccentButton("New Tournament", ImVec2(220, 0))) {
        std::lock_guard<std::mutex> lk(st.mu);
        st.has_tour = false;
        st.tour = UiTournament{};
        st.focus_tid = 0;
        st.poll_requested = true;
        st.status_msg.clear();
      }
      st.cv.notify_one();
      ImGui::SameLine();
      if (ImGui::Button("Refresh", ImVec2(110, 0))) RequestPoll(true);
    } else {
      ImGui::Text("Status: %s", tour.status.c_str());
      if (focus_tid > 0 && ImGui::Button("Back", ImVec2(140, 0))) {
        std::lock_guard<std::mutex> lk(st.mu);
        st.has_tour = false;
        st.tour = UiTournament{};
        st.focus_tid = 0;
      }
    }
  }

  if (busy) {
    ImGui::Dummy(ImVec2(0, 6));
    ImGui::TextColored(ImVec4(1.0f, 0.84f, 0.55f, 1.0f), "%s",
                       busy_label.empty() ? "Working..." : busy_label.c_str());
  }
  if (!status_msg.empty()) {
    ImGui::Dummy(ImVec2(0, 8));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.86f, 0.62f, 1.0f));
    ImGui::TextWrapped("%s", status_msg.c_str());
    ImGui::PopStyleColor();
  }
}

// ---------------------------------------------------------------------------
// Persistent ImGui dialog
// ---------------------------------------------------------------------------

class OnlineUiDialog final : public rex::ui::IDialog {
 public:
  bool Draw(ImGuiIO& io) override {
    static PadState pad_state;
    bool pad_back = false;
    FeedGamepad(io, pad_state, pad_back);

    if (!g_open.load(std::memory_order_acquire)) {
      io.MouseDrawCursor = false;
      return true;
    }

    UiState& st = State();
    const bool just_opened = g_just_opened.exchange(false, std::memory_order_acq_rel);
    // Poll the server once when the tournament tab becomes visible.
    static int last_seen_tab = -1;
    const int tab = g_tab.load(std::memory_order_relaxed);
    if (just_opened || tab != last_seen_tab) {
      last_seen_tab = tab;
      if (tab == 1) {
        std::lock_guard<std::mutex> lk(st.mu);
        st.poll_requested = true;
      }
      st.cv.notify_one();
    }

    io.MouseDrawCursor = true;
    const ImVec2 display = io.DisplaySize;
    if (display.x <= 1.0f || display.y <= 1.0f) return true;
    const float s = std::clamp(display.y / 760.0f, 0.85f, 2.6f);
    const float win_w = std::min(display.x - 48.0f * s, 900.0f * s);
    const float win_h = std::min(display.y - 48.0f * s, 620.0f * s);

    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilled(ImVec2(0, 0), display, IM_COL32(0, 0, 0, 170));

    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_Always);
    if (just_opened) ImGui::SetNextWindowFocus();

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.075f, 0.040f, 0.040f, 0.98f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.72f, 0.10f, 0.11f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.17f, 0.10f, 0.10f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.30f, 0.13f, 0.13f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.40f, 0.14f, 0.14f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.11f, 0.11f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.48f, 0.13f, 0.13f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.66f, 0.14f, 0.14f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.94f, 0.92f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImVec4(0.66f, 0.57f, 0.55f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.13f, 0.07f, 0.07f, 0.99f));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.48f, 0.13f, 0.13f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.60f, 0.15f, 0.15f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.72f, 0.16f, 0.16f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(0.48f, 0.11f, 0.12f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0.10f, 0.06f, 0.06f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ImVec4(0.48f, 0.13f, 0.13f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ImVec4(0.62f, 0.15f, 0.15f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, ImVec4(0.74f, 0.17f, 0.17f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * s, 18.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f * s, 7.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 8.0f * s));

    const bool open = ImGui::Begin("##pdc_online_hub", nullptr,
                                   ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoScrollbar |
                                       ImGuiWindowFlags_NoScrollWithMouse);
    if (open) {
      ImGui::SetWindowFontScale(s);
      ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.74f, 1.0f), "PDC PRO TOUR  -  ONLINE");
      ImGui::SameLine(ImGui::GetContentRegionAvail().x - ImGui::GetFontSize() * 5.2f);
      if (ImGui::Button("Close", ImVec2(ImGui::GetFontSize() * 5.2f, 0))) {
        close_requested_ = true;
      }
      ImGui::Separator();
      ImGui::Dummy(ImVec2(0, 4));

      const float tab_w = (ImGui::GetContentRegionAvail().x - 8.0f * s) * 0.5f;
      if (TabButton("PARTY GAMES", tab == 0, ImVec2(tab_w, 0))) {
        if (tab != 0) {
          g_tab.store(0, std::memory_order_relaxed);
        }
      }
      ImGui::SameLine();
      if (TabButton("TOURNAMENTS", tab == 1, ImVec2(tab_w, 0))) {
        if (tab != 1) {
          g_tab.store(1, std::memory_order_relaxed);
        }
      }
      // g_tab can change above; read again next frame. Draw the current tab's content.
      ImGui::Dummy(ImVec2(0, 6));
      ImGui::Separator();
      const int draw_tab = g_tab.load(std::memory_order_relaxed);
      if (draw_tab == 0) {
        DrawPartyTab(st, just_opened);
      } else {
        DrawTournamentTab(st, just_opened);
      }

      ImGui::SetCursorPosY(ImGui::GetWindowHeight() - ImGui::GetFontSize() * 2.2f);
      ImGui::Separator();
      ImGui::TextDisabled("Esc / B: close    Arrows / D-pad: navigate    Enter / A: select");
      if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || pad_back) {
        // Close is handled after End/Pop to keep style stack balanced.
        close_requested_ = true;
      }
    }
    ImGui::End();
    ImGui::PopStyleVar(7);
    ImGui::PopStyleColor(19);

    if (close_requested_) {
      close_requested_ = false;
      HideOverlay();
    }
    if (!g_open.load(std::memory_order_acquire)) {
      io.MouseDrawCursor = false;
      REXLOG_INFO("ONLINE UI: closed in-game hub");
    }
    return true;
  }

  void OnClose() override {}
  bool NeedsContinuousPaint() const override { return true; }
  bool WantsExclusiveInput() const override { return false; }
  void OnShow() override {}
  bool OnToggle() override { return false; }

 private:
  bool close_requested_ = false;
};

}  // namespace

void Init(rex::ui::IUISystem& ui) {
  if (g_dialog_registered) return;
  g_dialog_registered = true;
  g_ui = &ui;
  EnsureWorker();
  ImGuiIO& io = ui.GetImGuiIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
  io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
  ui.AddDialog(std::make_unique<OnlineUiDialog>());
  REXLOG_INFO("ONLINE UI: in-game party/tournament hub initialized");
}

bool IsOpen() {
  return g_open.load(std::memory_order_acquire);
}

void OpenHub(int tab) {
  g_tab.store(tab == 1 ? 1 : 0, std::memory_order_relaxed);
  g_just_opened.store(true, std::memory_order_release);
  g_open.store(true, std::memory_order_release);
  UiState& st = State();
  {
    std::lock_guard<std::mutex> lk(st.mu);
    if (tab == 1) st.poll_requested = true;
  }
  st.cv.notify_one();
}

void OpenParty() { OpenHub(0); }
void OpenTournament() { OpenHub(1); }

void OnMatchFound() {
  UiState& st = State();
  {
    std::lock_guard<std::mutex> lk(st.mu);
    st.searching = false;
  }
  g_open.store(false, std::memory_order_release);
}

}  // namespace pdcui
