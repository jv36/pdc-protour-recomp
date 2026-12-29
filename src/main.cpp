// pdc_protour - ReXGlue Recompiled Project
//
// PDC World Championship Darts: Pro Tour (4F4707D1, Rebellion / Redoubt, Asura engine).

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <rex/app/title_app.h>
#include <rex/filesystem/file_system.h>
#include <rex/filesystem/mount.h>
#include <rex/kernel/title_paths.h>
#include <rex/logging/log_category.h>
#include <rex/result.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/types.h>

#include "generated/default/pdc_protour_init.h"
#include "gui_patch.h"
#include "online_ui.h"
#include "walkout_patch.h"

namespace {

std::filesystem::path ExecutableDir() {
  wchar_t buf[MAX_PATH] = {};
  const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) {
    return std::filesystem::current_path();
  }
  return std::filesystem::path(buf).parent_path();
}

std::string Trim(std::string s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
    s.erase(s.begin());
  }
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
    s.pop_back();
  }
  return s;
}

// Minimal string-value lookup for a flat key in a mod.json file ("set_break_song").
std::string JsonStringValue(const std::string& text, const std::string& key) {
  const std::string needle = "\"" + key + "\"";
  size_t pos = text.find(needle);
  if (pos == std::string::npos) {
    return {};
  }
  pos += needle.size();
  while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) {
    ++pos;
  }
  if (pos >= text.size() || text[pos] != ':') {
    return {};
  }
  ++pos;
  while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) {
    ++pos;
  }
  if (pos >= text.size() || text[pos] != '"') {
    return {};
  }
  ++pos;
  std::string out;
  while (pos < text.size() && text[pos] != '"') {
    if (text[pos] == '\\' && pos + 1 < text.size()) {
      ++pos;
    }
    out.push_back(text[pos++]);
  }
  return out;
}

// Mods live in a "mods" folder next to the game data (the install folder, or the repo root when
// launched with --title.game_root=assets). PDC_MODS_DIR overrides the location.
//   mods/active.txt  optional load order: one mod folder per line, first line wins.
//                    Without it, every subfolder of mods/ is loaded in alphabetical order.
// Each mod folder mirrors the game data tree (e.g. Text/Menu/Menu_En.asrBE).
std::vector<std::filesystem::path> DiscoverMods(const std::filesystem::path& game_root) {
  std::filesystem::path mods_root;
  if (const char* env = std::getenv("PDC_MODS_DIR"); env && *env) {
    mods_root = std::filesystem::absolute(env);
  } else {
    std::error_code ec;
    const std::filesystem::path abs_root = std::filesystem::absolute(game_root, ec);
    if (!ec && std::filesystem::is_directory(abs_root, ec)) {
      mods_root = abs_root.parent_path() / "mods";
    } else {
      mods_root = ExecutableDir() / "mods";
    }
  }

  std::error_code ec;
  if (!std::filesystem::is_directory(mods_root, ec)) {
    return {};
  }

  std::vector<std::filesystem::path> mods;
  const std::filesystem::path active_file = mods_root / "active.txt";
  if (std::filesystem::is_regular_file(active_file, ec)) {
    std::ifstream in(active_file);
    std::string line;
    while (std::getline(in, line)) {
      const size_t hash = line.find('#');
      if (hash != std::string::npos) {
        line.resize(hash);
      }
      line = Trim(line);
      if (line.empty()) {
        continue;
      }
      const std::filesystem::path dir = mods_root / line;
      if (std::filesystem::is_directory(dir, ec)) {
        mods.push_back(dir);
      } else {
        REXLOG_WARN("mods: active.txt entry '{}' is not a folder under '{}'", line,
                    mods_root.string());
      }
    }
  } else {
    std::vector<std::filesystem::path> dirs;
    for (const auto& entry : std::filesystem::directory_iterator(mods_root, ec)) {
      if (entry.is_directory(ec)) {
        const std::string name = entry.path().filename().string();
        if (name.empty() || name[0] == '.' || name[0] == '_') {
          continue;
        }
        dirs.push_back(entry.path());
      }
    }
    std::sort(dirs.begin(), dirs.end());
    mods = std::move(dirs);
  }
  return mods;
}

// ---------------------------------------------------------------------------
// Runtime menu text overrides (no game data shipped): patch the user's own
// Text/Menu/Menu_En.asrBE HText asset into a generated VFS overlay. The online menu in
// this project has no friend-invite flow, and the leaderboards are fed by the PDC server,
// so the wording is updated to match the real behaviour.
// ---------------------------------------------------------------------------
u32 ReadBe32At(const std::vector<u8>& d, size_t off) {
  return (static_cast<u32>(d[off]) << 24) | (static_cast<u32>(d[off + 1]) << 16) |
         (static_cast<u32>(d[off + 2]) << 8) | static_cast<u32>(d[off + 3]);
}

void PutBe32(std::vector<u8>& d, u32 v) {
  d.push_back(static_cast<u8>(v >> 24));
  d.push_back(static_cast<u8>(v >> 16));
  d.push_back(static_cast<u8>(v >> 8));
  d.push_back(static_cast<u8>(v));
}

std::string LowerAscii(std::string s) {
  for (char& c : s) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return s;
}

bool PatchMenuTextHText(const std::vector<u8>& in, std::vector<u8>& out) {
  if (in.size() < 24 || std::memcmp(in.data(), "Asura   ", 8) != 0 ||
      std::memcmp(in.data() + 8, "TXTH", 4) != 0) {
    return false;
  }
  const u32 chunk_size = ReadBe32At(in, 12);
  const u32 major = ReadBe32At(in, 16);
  const u32 minor = ReadBe32At(in, 20);
  if (chunk_size < 16 || static_cast<size_t>(8) + chunk_size > in.size()) {
    return false;
  }
  const size_t body_off = 24;
  const size_t body_end = 8 + chunk_size;
  const std::vector<u8> body(in.begin() + body_off, in.begin() + body_end);
  if (body.size() < 12) {
    return false;
  }
  const u32 count = ReadBe32At(body, 0);
  const u32 dummy1 = ReadBe32At(body, 4);
  struct Entry {
    u32 eid = 0;
    u32 chars = 0;
    std::vector<u8> raw;
  };
  std::vector<Entry> entries;
  entries.reserve(count);
  size_t pos = 12;
  for (u32 i = 0; i < count; ++i) {
    if (pos + 8 > body.size()) return false;
    Entry e;
    e.eid = ReadBe32At(body, pos);
    e.chars = ReadBe32At(body, pos + 4);
    pos += 8;
    const size_t raw_bytes = static_cast<size_t>(e.chars) * 2;
    if (pos + raw_bytes > body.size()) return false;
    e.raw.assign(body.begin() + pos, body.begin() + pos + raw_bytes);
    entries.push_back(std::move(e));
    pos += raw_bytes;
    if (pos % 4) pos += 4 - (pos % 4);
  }
  const std::vector<u8> trailer(body.begin() + pos, body.end());
  if (trailer.empty()) return false;
  // AString4 table name (NUL terminated, 4-byte aligned), then u32 key byte length + keys.
  size_t tpos = 0;
  while (tpos < trailer.size() && trailer[tpos] != 0) ++tpos;
  if (tpos >= trailer.size()) return false;
  ++tpos;
  while (tpos % 4) ++tpos;
  if (tpos + 4 > trailer.size()) return false;
  const u32 key_bytes = ReadBe32At(trailer, tpos);
  tpos += 4;
  if (tpos + key_bytes > trailer.size()) return false;
  std::vector<std::string> keys;
  {
    std::string cur;
    for (size_t i = 0; i < key_bytes; ++i) {
      const char c = static_cast<char>(trailer[tpos + i]);
      if (c == 0) {
        if (!cur.empty()) keys.push_back(cur);
        cur.clear();
      } else {
        cur.push_back(c);
      }
    }
    if (!cur.empty()) keys.push_back(cur);
  }
  if (keys.size() != entries.size()) {
    return false;
  }
  const std::unordered_map<std::string, std::string> overrides = {
      {"S_ONLINE_1_ON_1", "Online Play"},
      {"S_ONLINE_1_ON_1_INF", "Play online matches, party games and tournaments"},
      {"MP_ONLINE_MENU", "Online Menu"},
      {"MP_CREATE_PRIVATE_MATCH", "Create Match"},
      {"MP_CREATE_PRIVATE_MATCH_INF", "Open a match and wait for another player to join"},
      {"MP_PRIVATE_MATCH_SETUP", "Match Lobby"},
      {"MP_INVITE_FRIEND", "Waiting for Opponent"},
      {"MP_INVITE_FRIEND_TEXT",
       "Your match is open. Another player can join from Quick Match while you wait here. "
       "Leave this screen to cancel."},
      {"MP_INVITE_FRIEND_INF", "Wait for another player to join your match"},
      {"MP_INVITE_XBOX_LIVE_PARTY", "Waiting for Players"},
      {"MP_INVITE_XBOX_LIVE_PARTY_INF", "Wait for an opponent to join your match"},
      {"MP_VIEW_XBOX_LIVE_PARTY", "Party Games and Tournaments"},
      {"MP_VIEW_XBOX_LIVE_PARTY_INF", "Play party games or online tournaments"},
      {"S_LEADERBOARD_TITLE1", "Online - 3 Dart Average"},
      {"S_LEADERBOARD_TITLE2", "Online - Matches Won"},
      {"S_LEADERBOARD_TITLE3", "Online - Legs Won"},
      {"S_LEADERBOARD_TITLE4", "Online - Legs Won Against Throw"},
      {"S_LEADERBOARD_TITLE5", "Online - All Matches"},
      {"S_LEADERBOARD_TITLE6", "Online - Legs Won Against Throw"},
      {"S_LEADERBOARD_SHOWFRIENDS", "Show Global"},
  };
  std::unordered_map<std::string, std::string> overrides_lower;
  for (const auto& kv : overrides) {
    overrides_lower[LowerAscii(kv.first)] = kv.second;
  }
  u32 text_bytes = 0;
  std::vector<Entry> patched;
  patched.reserve(entries.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    Entry e = entries[i];
    auto it = overrides_lower.find(LowerAscii(keys[i]));
    if (it != overrides_lower.end()) {
      const std::string& text = it->second;
      u32 chars = static_cast<u32>(text.size()) + 1;
      if (chars & 1) chars += 1;
      e.chars = chars;
      e.raw.assign(static_cast<size_t>(chars) * 2, 0);
      for (size_t c = 0; c < text.size(); ++c) {
        e.raw[c * 2] = 0;
        e.raw[c * 2 + 1] = static_cast<u8>(text[c]);
      }
    }
    text_bytes += e.chars * 2;
    patched.push_back(std::move(e));
  }
  std::vector<u8> out_body;
  PutBe32(out_body, count);
  PutBe32(out_body, dummy1);
  PutBe32(out_body, text_bytes);
  for (const Entry& e : patched) {
    PutBe32(out_body, e.eid);
    PutBe32(out_body, e.chars);
    out_body.insert(out_body.end(), e.raw.begin(), e.raw.end());
  }
  out_body.insert(out_body.end(), trailer.begin(), trailer.end());
  out.clear();
  const char magic[8] = {'A', 's', 'u', 'r', 'a', ' ', ' ', ' '};
  out.insert(out.end(), magic, magic + 8);
  const char id[4] = {'T', 'X', 'T', 'H'};
  out.insert(out.end(), id, id + 4);
  PutBe32(out, static_cast<u32>(16 + out_body.size()));
  PutBe32(out, major);
  PutBe32(out, minor);
  out.insert(out.end(), out_body.begin(), out_body.end());
  out.insert(out.end(), in.begin() + body_end, in.end());
  return true;
}

bool GenerateMenuTextOverlay(const std::filesystem::path& game_root,
                             const std::filesystem::path& overlay_root) {
  std::error_code ec;
  std::vector<std::filesystem::path> candidates = {
      game_root / "Text" / "Menu" / "Menu_En.asrBE",
      game_root / "assets" / "Text" / "Menu" / "Menu_En.asrBE",
  };
  for (const auto& src : candidates) {
    if (!std::filesystem::is_regular_file(src, ec)) continue;
    std::ifstream in(src, std::ios::binary);
    if (!in) continue;
    std::vector<u8> data((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
    std::vector<u8> patched;
    if (!PatchMenuTextHText(data, patched)) {
      REXLOG_WARN("mods: could not patch menu text from '{}'", src.string());
      return false;
    }
    const std::filesystem::path dst_dir = overlay_root / "Text" / "Menu";
    std::filesystem::create_directories(dst_dir, ec);
    const std::filesystem::path dst = dst_dir / "Menu_En.asrBE";
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out) {
      REXLOG_WARN("mods: could not write menu text overlay '{}'", dst.string());
      return false;
    }
    out.write(reinterpret_cast<const char*>(patched.data()),
              static_cast<std::streamsize>(patched.size()));
    REXLOG_INFO("mods: generated online menu text overlay from '{}'", src.string());
    return true;
  }
  return false;
}

}  // namespace

class PdcProtourApp : public rex::app::TitleApp {
 public:
  PdcProtourApp() : TitleApp("pdc_protour", GetRecompiledModule()) {}

 protected:
  rex::Result<void> OnConfigure(rex::SettingsRegistry& settings) override {
    // Asura engine titles only light correctly on the EDRAM-accurate render target path.
    // The default host render target path (rtv on Direct3D 12, fbo on Vulkan) loses most of
    // the dynamic lighting: characters and crowds render nearly black. Xenia Canary tracks
    // the same family of titles with the "requires_render_target_rov_fsi" label.
    REX_TRY_VOID(
        settings.SetText(rex::SettingLayer::kTitle, "gpu.d3d12.render_target_path", "rov"));
    REX_TRY_VOID(
        settings.SetText(rex::SettingLayer::kTitle, "gpu.vulkan.render_target_path", "fsi"));
    return rex::app::TitleApp::OnConfigure(settings);
  }

  rex::Result<void> OnInit() override {
    REX_TRY_VOID(rex::app::TitleApp::OnInit());
    pdcui::Init(GetUI());
    return {};
  }

  rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
    // Debug helper: dump the loaded XEX image (0x82000000..0x828E0000) for offline table/string
    // analysis. Enabled only when PDC_DUMP_IMAGE names an output file.
    if (const char* dump_path = std::getenv("PDC_DUMP_IMAGE"); dump_path && *dump_path) {
      if (u8* mem = title.GetMembase().GetBase()) {
        std::ofstream out(std::filesystem::path(dump_path), std::ios::binary);
        if (out) {
          constexpr u32 kImageBase = 0x82000000;
          constexpr u32 kImageSize = 0x8E0000;
          out.write(reinterpret_cast<const char*>(mem + kImageBase), kImageSize);
          REXLOG_INFO("mods: dumped XEX image at {:#x} ({} bytes) to '{}'", kImageBase, kImageSize,
                      dump_path);
        }
      }
    }

    // Asset mods: stack each active mod folder as a VFS overlay on the game partition. The game
    // accepts raw uncompressed Asura resources as well as XCTD-compressed ones, so mod files can
    // be plain unpacked assets. Overlays added last win, so add from lowest to highest priority
    // (active.txt lists the highest priority mod first).
    const std::filesystem::path game_root = title.GetTitlePaths().game_root.Get();
    const std::vector<std::filesystem::path> mods = DiscoverMods(game_root);

    // Extended walk-in cutscenes: lazily patches each arena's Walkon_1 cutscene (longer
    // duration + extra camera cuts) when opened. Added before the mods so explicit mod
    // environment overrides still win; disable with PDC_WALKOUT_EXTEND=0.
    int walkout_extra = 12;
    if (const char* env = std::getenv("PDC_WALKOUT_EXTEND"); env && *env) {
      walkout_extra = std::atoi(env);
    }
    if (walkout_extra < 0) walkout_extra = 0;
    if (walkout_extra > 30) walkout_extra = 30;
    if (walkout_extra > 0) {
      auto walkout_provider = std::make_shared<WalkoutEnvProvider>(game_root, walkout_extra);
      if (walkout_provider->env_count() > 0) {
        auto added = title.GetFileSystem().AddVFSOverlay(
            "\\Device\\Harddisk0\\Partition1",
            rex::filesystem::MountSource{{}, std::move(walkout_provider)});
        if (added) {
          REXLOG_INFO("mods: walkout cutscene extension enabled (+{}s per player)",
                      walkout_extra);
        } else {
          REXLOG_WARN("mods: failed to enable walkout cutscene extension: {}",
                      added.error().message);
        }
      }
    }

    for (auto it = mods.rbegin(); it != mods.rend(); ++it) {
      auto added = title.GetFileSystem().AddVFSOverlay(
          "\\Device\\Harddisk0\\Partition1", rex::filesystem::MountSource{*it, {}});
      if (added) {
        REXLOG_INFO("mods: enabled '{}' ({})", it->filename().string(), it->string());
      } else {
        REXLOG_WARN("mods: failed to mount '{}': {}", it->string(), added.error().message);
      }
    }

    // Export the ordered active mod folders so runtime gameplay hooks (new roster characters,
    // walkout songs, ...) can find each mod's manifest/assets next to the VFS overlays.
    if (!mods.empty()) {
      std::string mod_dirs;
      for (const auto& mod : mods) {
        if (!mod_dirs.empty()) {
          mod_dirs.push_back(';');
        }
        mod_dirs += mod.string();
      }
      _putenv_s("PDC_MOD_DIRS", mod_dirs.c_str());
    } else {
      _putenv_s("PDC_MOD_DIRS", "");
    }

    // Optional mod manifest feature: first active mod with "set_break_song" supplies the PCM WAV
    // played between sets (PDC_SET_BREAK_SONG / legacy PDC_180_SONG env vars still win when set).
    // Older mods using the former "180_song" manifest key are still accepted.
    if (std::getenv("PDC_SET_BREAK_SONG") == nullptr &&
        std::getenv("PDC_180_SONG") == nullptr) {
      for (const auto& mod : mods) {
        std::ifstream in(mod / "mod.json", std::ios::binary);
        if (!in) {
          continue;
        }
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        std::string rel = JsonStringValue(text, "set_break_song");
        bool legacy_key = false;
        if (rel.empty()) {
          rel = JsonStringValue(text, "180_song");
          legacy_key = !rel.empty();
        }
        if (rel.empty()) {
          continue;
        }
        const std::filesystem::path song = mod / std::filesystem::path(rel);
        std::error_code song_ec;
        if (!std::filesystem::is_regular_file(song, song_ec)) {
          REXLOG_WARN("mods: '{}' declares missing set_break_song '{}'", mod.filename().string(), rel);
          continue;
        }
        _putenv_s("PDC_SET_BREAK_SONG", song.string().c_str());
        if (legacy_key) {
          REXLOG_INFO("mods: set-break song from '{}' (legacy 180_song key) -> {}",
                      mod.filename().string(), song.string());
        } else {
          REXLOG_INFO("mods: set-break song from '{}' -> {}", mod.filename().string(),
                      song.string());
        }
        break;
      }
    }

    // Optional mod manifest feature: first active mod with "tv_logo" supplies a PNG/JPG/BMP
    // image drawn as a host-side TV-channel watermark in the top-right corner during matches.
    // An existing PDC_TV_LOGO environment variable wins.
    if (const char* existing_logo = std::getenv("PDC_TV_LOGO");
        existing_logo == nullptr || *existing_logo == '\0') {
      for (const auto& mod : mods) {
        std::ifstream in(mod / "mod.json", std::ios::binary);
        if (!in) {
          continue;
        }
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        const std::string rel = JsonStringValue(text, "tv_logo");
        if (rel.empty()) {
          continue;
        }
        const std::filesystem::path logo = mod / std::filesystem::path(rel);
        std::error_code logo_ec;
        if (!std::filesystem::is_regular_file(logo, logo_ec)) {
          REXLOG_WARN("mods: '{}' declares missing tv_logo '{}'", mod.filename().string(), rel);
          continue;
        }
        _putenv_s("PDC_TV_LOGO", logo.string().c_str());
        REXLOG_INFO("mods: tv logo from '{}' -> {}", mod.filename().string(), logo.string());
        break;
      }
    }

    // The title's statically linked XMountUtilityDrive() links cache: to \Device\cache0, but
    // the SDK has no filesystem behind that device: every cache:\$cache$\... open fails and
    // the Asura engine silently falls back to the uncompressed disc files. Put a writable
    // host folder behind \Device\cache0 and pre-create the $cache$ root the engine expects;
    // it then converts assets into cache:\$cache$ on first use and loads them from there.
    std::filesystem::path host_dir = std::filesystem::current_path() / "user" / "utility_drive";
    if (auto user_root = REX_SETTINGS().Find("app.user_root");
        user_root && (*user_root)->GetType() == rex::SettingType::kPath) {
      host_dir = static_cast<rex::Setting<std::filesystem::path>*>(*user_root)->Get() /
                 "utility_drive";
    }
    std::error_code ec;
    std::filesystem::create_directories(host_dir / "$cache$", ec);

    // Generated menu overlays (highest priority): corrected wording/labels for the online
    // screens and a native main-menu Quit Game row, patched from the player's own assets.
    const std::filesystem::path text_overlay_root =
        host_dir.parent_path() / "online_text_overlay";
    const bool text_ok = GenerateMenuTextOverlay(game_root, text_overlay_root);
    const bool gui_ok = GenerateGuiOverlay(game_root, text_overlay_root);
    if (text_ok || gui_ok) {
      auto text_added = title.GetFileSystem().AddVFSOverlay(
          "\\Device\\Harddisk0\\Partition1",
          rex::filesystem::MountSource{text_overlay_root, {}});
      if (text_added) {
        REXLOG_INFO("mods: enabled generated menu overlays ({})",
                    text_overlay_root.string());
      }
    }

    rex::filesystem::MountEntry cache_mount;
    cache_mount.path = "\\Device\\cache0";
    cache_mount.type = rex::filesystem::ProviderType::kHostDirectory;
    cache_mount.source = host_dir;
    cache_mount.flags = rex::filesystem::MountFlags::kWritable;
    REX_TRY_VOID(title.GetFileSystem().Mount(cache_mount));
    return rex::app::TitleApp::OnTitleLaunch(title);
  }
};

REX_TITLE_APP(PdcProtourApp)
