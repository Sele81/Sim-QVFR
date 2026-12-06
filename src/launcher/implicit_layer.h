// Sim-QVFR registered once as an implicit OpenXR layer for this Windows user (HKCU), for a game the launcher never
// starts (GameInfo::externalStart: Assetto Corsa, which Content Manager starts anew each session). The loader then
// loads the layer into every OpenXR app; the layer stays inert in each but that game's exe, where it sets itself up
// (layer/implicit_start.h). A launch from the launcher still gets only its own explicit copy: it sets
// DISABLE_XR_APILAYER_SIM_qvfr, which silences this one (launch_plan.h).
//
// The user's registry isn't ours, so this follows explicit_layers.h: one value (this install's manifest, DWORD 0) is
// added, its name written into a ledger first (<launcher>\logs\openxr-implicit\HKCU.txt, a folder the elevated
// launches' sweep never reads) and the key backed up as a .reg beside it. The key is never deleted or re-created.
// Unregistering takes out only the value the ledger lists, and only while it still holds DWORD 0: one the user switched
// off stays. No machine-wide (HKLM) registration here: an elevated game's loader doesn't read HKCU's.
// Command line: sim-qvfr-launcher --register-implicit | --unregister-implicit | --implicit-status (main.cpp).
#pragma once

#include <string>
#include <vector>

#include <windows.h>

#include "../games/game.h"
#include "layer_order.h"

namespace simqvfr::launcher {

// Where this install's registration lives (tests: a scratch key and folder).
struct ImplicitTarget {
    HKEY root = HKEY_CURRENT_USER;
    std::wstring subkey = kImplicitLayersKey;
    HKEY machineRoot = HKEY_LOCAL_MACHINE;  // only read: a machine-wide registration of the layer, for the status
    std::wstring manifest;                  // the value's name: this install's XR_APILAYER_SIM_qvfr.json, in full
    std::wstring ledger;                    // <launcher>\logs\openxr-implicit\HKCU.txt
};

// This install's target: the manifest beside the layer in `layerFolder` (a package's layer\, or the development
// build's own folder), the ledger under `launcherFolder`.
ImplicitTarget implicit_target(const std::wstring& launcherFolder, const std::wstring& layerFolder);

// Adds the value (DWORD 0) unless it is there already (registered by this launcher: nothing to do; by someone else:
// left as it is). `notes`: one line per thing done. False with `error` when nothing could be registered.
bool register_implicit(const ImplicitTarget& target, std::vector<std::wstring>& notes, std::wstring& error);
// Takes out what the ledger lists, while it still holds DWORD 0. False if it couldn't (the value stays listed).
bool unregister_implicit(const ImplicitTarget& target, std::vector<std::wstring>& notes);

struct ImplicitStatus {
    bool manifestFound = false;  // the manifest file exists
    bool registered = false;     // the value is there
    bool on = false;             // ... and holds DWORD 0
    bool listed = false;         // the ledger lists it: this launcher added it
    std::vector<std::wstring> others;  // other registrations of a Sim-QVFR manifest (another folder, or HKLM), with state
};
ImplicitStatus implicit_status(const ImplicitTarget& target);
// The status as the command line prints it, a line each.
std::vector<std::wstring> implicit_status_lines(const ImplicitTarget& target, const ImplicitStatus& status);

// Why the launcher won't start `game` (empty: it may): a game another program starts (GameInfo::externalStart).
std::wstring external_start_refusal(const games::GameInfo& game);

}  // namespace simqvfr::launcher
