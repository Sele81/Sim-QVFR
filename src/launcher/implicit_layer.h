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
// off stays.
// An elevated game (Content Manager run as administrator, which acs.exe inherits) doesn't see it: the OpenXR loader skips
// HKCU above medium integrity ("Do not allow high integrity processes to act on data that can be controlled by medium
// integrity processes", manifest_file.cpp). For that case alone the player may register the same manifest in HKLM
// (implicit_machine_target), through an elevated copy of the launcher, with its own ledger (HKLM.txt) and backup; never
// done without the player asking (the Game tab's card).
// The manifest has disable_environment (DISABLE_XR_APILAYER_SIM_qvfr), which the loader requires of an implicit layer
// (without it the layer is dropped) and which a player can set to switch it off for any program.
// Command line: sim-qvfr-launcher --register-implicit | --unregister-implicit | --implicit-status, and as administrator
// --register-implicit-machine | --unregister-implicit-machine (main.cpp).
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
    std::wstring ledger;                    // <launcher>\logs\openxr-implicit\HKCU.txt (HKLM.txt)
    bool machine = false;                   // the HKLM registration (names, backups; `root` says where it is written)
};

// This install's target: the manifest beside the layer in `layerFolder` (a package's layer\, or the development
// build's own folder), the ledger under `launcherFolder`.
ImplicitTarget implicit_target(const std::wstring& launcherFolder, const std::wstring& layerFolder);
// The same manifest in HKLM (for an elevated game), its ledger HKLM.txt beside HKCU's. Writing it needs administrator
// rights; tests point `root` at a scratch key.
ImplicitTarget implicit_machine_target(const std::wstring& launcherFolder, const std::wstring& layerFolder);
// The launcher folder of the install a Sim-QVFR manifest belongs to: a package's (its layer\ folder's parent), or a
// development build's own folder; and that install's ledger for the hive (HKCU.txt / HKLM.txt).
std::wstring install_of_manifest(const std::wstring& manifest);
std::wstring ledger_of_manifest(const std::wstring& manifest, bool machine);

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
    // The same, one entry each: which hive, the manifest, on (DWORD 0), whether its file is there, and whether that
    // install's own ledger lists it (a Sim-QVFR launcher added it: it may be moved here).
    struct Other {
        bool machine = false;
        std::wstring manifest;
        bool on = false, manifestFound = false, listed = false;
    };
    std::vector<Other> otherList;
};
ImplicitStatus implicit_status(const ImplicitTarget& target);
// The status as the command line prints it, a line each.
std::vector<std::wstring> implicit_status_lines(const ImplicitTarget& target, const ImplicitStatus& status);

// Moves the registration here from another install's folder (`other`, in the same hive): taken out by that install's own
// ledger (only while it lists it and it holds DWORD 0, as unregister_implicit would there), then this install's added.
// Refused (nothing changed) when `other` isn't a value its ledger lists. Two Sim-QVFR layers registered at once would
// both load into the game.
bool move_implicit(const ImplicitTarget& target, const std::wstring& other, std::vector<std::wstring>& notes,
                   std::wstring& error);

// What the Game tab's card says about the registration (both hives' statuses; `machine` may be a default status).
enum class ImplicitState {
    NotEnabled,         // nothing registered for this user
    Enabled,            // this install's, on, added by this launcher
    EnabledNotOurs,     // this install's, on, but not in this launcher's ledger (Disable can't take it out)
    SwitchedOff,        // this install's, switched off (not DWORD 0) in Windows' list
    OtherFolder,        // another Sim-QVFR folder's is on, its ledger lists it: Use this folder moves it
    OtherFolderForeign, // another Sim-QVFR folder's is on, not provably a launcher's: disable it there
    ManifestMissing,    // this install's manifest file is missing (a broken install)
};
ImplicitState implicit_state(const ImplicitStatus& user);
// The other folder an OtherFolder / OtherFolderForeign state means (the first HKCU entry that is on and exists).
const ImplicitStatus::Other* implicit_other_folder(const ImplicitStatus& user);

// What says the game may run elevated (so it wouldn't see the HKCU registration): Windows' "Run as administrator"
// compatibility flag on Content Manager or acs.exe (AppCompatFlags\Layers in HKCU or HKLM, RUNASADMIN), or a Content
// Manager / acs.exe running elevated now. Read only. One line each.
struct ElevationHints {
    bool runAsAdminFlag = false;  // a compatibility flag
    bool runningElevated = false; // a process now
    std::vector<std::wstring> lines;
    bool any() const { return runAsAdminFlag || runningElevated; }
};
inline constexpr wchar_t kAppCompatLayersKey[] = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers";
// The compatibility value's data asks for administrator rights ("~ RUNASADMIN WIN8RTM": a word of it).
bool compat_runs_as_admin(const std::wstring& data);
// The exe a compatibility value names is one that starts Assetto Corsa: acs.exe, or Content Manager (its file name has
// "content manager" in it, any case; players rename it).
bool ac_starter_exe(const std::wstring& path);
// From the compatibility keys under `user` and `machine` (either may be null; tests: scratch keys) and, with
// `processes`, the running processes.
ElevationHints elevation_hints(HKEY user, HKEY machine, const std::wstring& subkey = kAppCompatLayersKey, bool processes = true);

// Why the launcher won't start `game` (empty: it may): a game another program starts (GameInfo::externalStart).
std::wstring external_start_refusal(const games::GameInfo& game);

}  // namespace simqvfr::launcher
