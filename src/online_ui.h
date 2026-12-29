#pragma once

#include <string>

namespace rex::ui {
class IUISystem;
}

// Host-drawn in-game online hub (party games / online tournaments) and helpers shared
// with the guest-side online hooks.
namespace pdcui {

// Registers the persistent ImGui dialog with the app's UI system (call once from App::OnInit).
void Init(rex::ui::IUISystem& ui);

// Guest-thread safe: show the hub on the requested tab (0 = party games, 1 = tournaments).
void OpenHub(int tab);
void OpenParty();
void OpenTournament();
bool IsOpen();

// Called from the online hooks once the title has matched with a relay lobby; hides the
// searching overlay so the game's own lobby/match screen is visible.
void OnMatchFound();

// Implemented in pdc_protour_hooks.cpp (server mode / server request bridge).
bool ServerReady();
std::string PlayerName();
bool ServerRequest(const char* cmd, const std::string& extra_json, std::string& out,
                   int timeout_ms);
void RequestHostMatch(int mode, int sets, int legs);
void RequestQuickMatch();
void RequestCancelQuickMatch();

}  // namespace pdcui
