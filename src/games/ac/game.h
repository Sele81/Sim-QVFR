// Assetto Corsa's identity (../game.h): D3D11, VR through OpenVR and the player's own OpenComposite in system\x64.
// Players start it from Content Manager, never from the launcher (externalStart): the layer loads through its implicit
// registration and sets itself up in acs.exe alone (layer/implicit_start.h). Its QVFR is its mod's
// (mods\ac\sim-qvfr-ac.dll, built with the SDK alone): separate views with the focus views the mod's own
// (qvfr_focus_own_targets: the layer offers the periphery's size alone); its stage W0 widens the game's multisampled
// scene buffers, no focus views yet. No features.multiView: that is the layer's room beside each eye (LMU's layout),
// which the mod's own room replaces; nor multiViewSwitch until a stage draws its focus views by multi-view.
#pragma once

#include "../game.h"

namespace ac {

inline constexpr simqvfr::games::GameInfo kGame = {
    "ac",
    L"Assetto Corsa",
    L"AC",
    L"acs.exe",
    L"assettocorsa",
    L"",
    L"244210",
    L"",
    L"system\\x64\\openvr_api.dll",
    {false, false, false, false, false},  // features: none yet (W0: no focus views; the room is the mod's own)
    nullptr,  // builds: none pinned (anyBuild)
    0,
    false,    // earlyLoad
    nullptr,  // crashReports
    nullptr,  // antiCheat
    nullptr,  // antiCheatStart
    {},       // defaults
    true,     // anyBuild: nothing of the game's code is used
    simqvfr::games::QvfrImage::SeparateViews,
    false,    // quietGameOutput (the launcher never starts it)
    false,    // fingerprinted
    nullptr,  // launchExe
    true,     // externalStart: Content Manager starts it
};

}  // namespace ac
