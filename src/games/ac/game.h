// Assetto Corsa's identity (../game.h): D3D11, VR through OpenVR and the player's own OpenComposite in system\x64.
// Players start it from Content Manager, never from the launcher (externalStart): the layer loads through its implicit
// registration and sets itself up in acs.exe alone (layer/implicit_start.h). Known by its identity only for now: the
// adapter (its mod DLL, mods\ac\sim-qvfr-ac.dll) comes later, so the layer only logs.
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
    {},       // features: none yet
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
