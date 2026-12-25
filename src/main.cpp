// pdc_protour - ReXGlue Recompiled Project
//
// PDC World Championship Darts: Pro Tour (4F4707D1, Rebellion / Redoubt, Asura engine).

#include <filesystem>
#include <system_error>

#include <rex/app/title_app.h>
#include <rex/filesystem/file_system.h>
#include <rex/filesystem/mount.h>
#include <rex/result.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>

#include "generated/default/pdc_protour_init.h"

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
