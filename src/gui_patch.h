#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

// Generates `GUIMenu/Front_End.guiBE` in overlay_root from the user's own game asset:
// adds a native "Quit Game" row to FE_main_menu (no game data is shipped). Supports
// both raw Asura and XCTD-compressed source assets.
bool GenerateGuiOverlay(const std::filesystem::path& game_root,
                        const std::filesystem::path& overlay_root);

// Decompress an XCTD (Xbox 360 LZX) asset, or copy it unchanged when it is already raw.
bool DecompressAssetIfXctd(const std::vector<std::uint8_t>& in,
                           std::vector<std::uint8_t>& out);
