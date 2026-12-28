// pdc_protour - ReXGlue Recompiled Project
//
// PDC World Championship Darts: Pro Tour (4F4707D1, Rebellion / Redoubt, Asura engine).

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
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
