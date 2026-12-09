#include "implicit_layer.h"

#include <filesystem>

#include <tlhelp32.h>

#include "../log_prefix.h"
#include "explicit_layers.h"
#include "launch_plan.h"

namespace simqvfr::launcher {
namespace fs = std::filesystem;

namespace {

bool same_path(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

// The value `name` under root\subkey: whether it is there, and whether it holds DWORD 0.
bool query(HKEY root, const std::wstring& subkey, const std::wstring& name, bool& on) {
    on = false;
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey.c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS)
        return false;
    DWORD type = 0, data = 1, size = sizeof(data);
    const LSTATUS q = RegQueryValueExW(key, name.c_str(), nullptr, &type, reinterpret_cast<BYTE*>(&data), &size);
    RegCloseKey(key);
    if (q != ERROR_SUCCESS && q != ERROR_MORE_DATA)
        return false;
    on = q == ERROR_SUCCESS && type == REG_DWORD && size == sizeof(data) && data == 0;
    return true;
}

bool ledger_lists(const std::wstring& ledgerPath, const std::wstring& manifest) {
    std::string text;
    Ledger ledger;
    if (ledgerPath.empty() || !read_file(ledgerPath, text) || !parse_ledger(text, ledger))
        return false;
    for (const std::wstring& v : ledger.values)
        if (same_path(v, manifest))
            return true;
    return false;
}
bool ledger_lists(const ImplicitTarget& t) { return ledger_lists(t.ledger, t.manifest); }

// Every value under root\subkey naming a Sim-QVFR manifest (its file name) other than `skip`, with its state.
void sim_qvfr_values(HKEY root, const std::wstring& subkey, bool machine, const std::wstring& skip, ImplicitStatus& s) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey.c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS)
        return;
    const std::wstring file = widen(kLayerName) + L".json";
    std::vector<wchar_t> name(32768);
    for (DWORD i = 0;; ++i) {
        DWORD length = static_cast<DWORD>(name.size()), type = 0, data = 1, size = sizeof(data);
        const LSTATUS r = RegEnumValueW(key, i, name.data(), &length, nullptr, &type, reinterpret_cast<BYTE*>(&data), &size);
        if (r == ERROR_NO_MORE_ITEMS)
            break;
        if (r != ERROR_SUCCESS && r != ERROR_MORE_DATA)
            continue;
        const std::wstring value(name.data(), length);
        if (!same_path(fs::path(value).filename().wstring(), file) || (!skip.empty() && same_path(value, skip)))
            continue;
        ImplicitStatus::Other o;
        o.machine = machine;
        o.manifest = value;
        o.on = r == ERROR_SUCCESS && type == REG_DWORD && size == sizeof(data) && data == 0;
        std::error_code ec;
        o.manifestFound = fs::is_regular_file(value, ec);
        o.listed = ledger_lists(ledger_of_manifest(value, machine), value);
        s.others.push_back(std::wstring(machine ? L"HKLM" : L"HKCU") + L": " + value + (o.on ? L" (on)" : L" (off)"));
        s.otherList.push_back(std::move(o));
    }
    RegCloseKey(key);
}

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s)
        c = static_cast<wchar_t>(towlower(c));
    return s;
}

// The compatibility values under root\subkey naming an exe that starts Assetto Corsa with administrator rights.
void compat_values(HKEY root, const std::wstring& subkey, const wchar_t* hive, ElevationHints& h) {
    HKEY key = nullptr;
    if (!root || RegOpenKeyExW(root, subkey.c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS)
        return;
    std::vector<wchar_t> name(32768);
    std::vector<BYTE> data(4096);
    for (DWORD i = 0;; ++i) {
        DWORD length = static_cast<DWORD>(name.size()), type = 0, size = static_cast<DWORD>(data.size() - sizeof(wchar_t));
        const LSTATUS r = RegEnumValueW(key, i, name.data(), &length, nullptr, &type, data.data(), &size);
        if (r == ERROR_NO_MORE_ITEMS)
            break;
        if (r != ERROR_SUCCESS || type != REG_SZ)
            continue;
        const std::wstring exe(name.data(), length);
        std::wstring text(reinterpret_cast<const wchar_t*>(data.data()), size / sizeof(wchar_t));
        while (!text.empty() && text.back() == L'\0')
            text.pop_back();
        if (ac_starter_exe(exe) && compat_runs_as_admin(text)) {
            h.runAsAdminFlag = true;
            h.lines.push_back(std::wstring(hive) + L" compatibility setting \"Run as administrator\": " + exe);
        }
    }
    RegCloseKey(key);
}

// A process with that exe name now runs above medium integrity (a token that can't be read counts: an elevated
// process's, seen from a normal one).
bool process_elevated(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return GetLastError() == ERROR_ACCESS_DENIED;
    HANDLE token = nullptr;
    bool high = false;
    if (OpenProcessToken(process, TOKEN_QUERY, &token)) {
        TOKEN_ELEVATION e{};
        DWORD size = 0;
        high = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &size) && e.TokenIsElevated != 0;
        CloseHandle(token);
    } else {
        high = GetLastError() == ERROR_ACCESS_DENIED;
    }
    CloseHandle(process);
    return high;
}

}  // namespace

ImplicitTarget implicit_target(const std::wstring& launcherFolder, const std::wstring& layerFolder) {
    ImplicitTarget t;
    t.manifest = (fs::path(layerFolder) / (widen(kLayerName) + L".json")).lexically_normal().wstring();
    t.ledger = (fs::path(launcherFolder) / L"logs" / L"openxr-implicit" / L"HKCU.txt").wstring();
    return t;
}

ImplicitTarget implicit_machine_target(const std::wstring& launcherFolder, const std::wstring& layerFolder) {
    ImplicitTarget t = implicit_target(launcherFolder, layerFolder);
    t.root = HKEY_LOCAL_MACHINE;
    t.machineRoot = nullptr;  // its others: HKLM's own
    t.machine = true;
    t.ledger = (fs::path(launcherFolder) / L"logs" / L"openxr-implicit" / L"HKLM.txt").wstring();
    return t;
}

std::wstring install_of_manifest(const std::wstring& manifest) {
    const fs::path folder = fs::path(manifest).parent_path();
    return (_wcsicmp(folder.filename().c_str(), L"layer") == 0 ? folder.parent_path() : folder).wstring();
}

std::wstring ledger_of_manifest(const std::wstring& manifest, bool machine) {
    if (manifest.empty())
        return {};
    return (fs::path(install_of_manifest(manifest)) / L"logs" / L"openxr-implicit" / (machine ? L"HKLM.txt" : L"HKCU.txt"))
        .wstring();
}

bool register_implicit(const ImplicitTarget& t, std::vector<std::wstring>& notes, std::wstring& error) {
    std::error_code ec;
    if (t.manifest.empty() || !fs::is_regular_file(t.manifest, ec)) {
        error = L"the layer manifest " + t.manifest + L" is missing; nothing was registered";
        return false;
    }
    bool on = false;
    if (query(t.root, t.subkey, t.manifest, on)) {
        // Twice is once: the ledger (and its value) stay as they are.
        notes.push_back(std::wstring(ledger_lists(t) ? L"already registered by this launcher" : L"already registered, not by this launcher (left as it is)") +
                        (on ? L": " : L", switched off: ") + t.manifest);
        return true;
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    const fs::path folder = fs::path(t.ledger).parent_path();
    fs::create_directories(folder, ec);  // (the backup goes there before the ledger)
    const std::wstring backup = (folder / ((t.machine ? L"HKLM-" : L"HKCU-") + file_stamp(now) + L".reg")).wstring();
    return register_layers(t.root, t.subkey.c_str(), t.machine, {t.manifest}, t.ledger, backup, notes, error);
}

bool unregister_implicit(const ImplicitTarget& t, std::vector<std::wstring>& notes) {
    std::error_code ec;
    if (!fs::exists(t.ledger, ec)) {
        notes.push_back(L"nothing registered by this launcher (no " + t.ledger + L")");
        return true;
    }
    // Only this install's own manifest: a ledger is a user-writable file, so a value it names elsewhere stays.
    return unregister_listed(t.root, t.subkey.c_str(), t.ledger,
                             [&](const std::wstring& value) { return same_path(value, t.manifest); }, notes);
}

ImplicitStatus implicit_status(const ImplicitTarget& t) {
    ImplicitStatus s;
    std::error_code ec;
    s.manifestFound = fs::is_regular_file(t.manifest, ec);
    s.registered = query(t.root, t.subkey, t.manifest, s.on);
    s.listed = ledger_lists(t);
    sim_qvfr_values(t.root, t.subkey, t.machine, t.manifest, s);
    if (t.machineRoot)
        sim_qvfr_values(t.machineRoot, t.subkey, true, {}, s);
    return s;
}

std::vector<std::wstring> implicit_status_lines(const ImplicitTarget& t, const ImplicitStatus& s) {
    std::vector<std::wstring> out;
    out.push_back(std::wstring(L"Sim-QVFR implicit OpenXR layer (") + (t.machine ? L"HKLM\\" : L"HKCU\\") + t.subkey + L")");
    out.push_back(L"  manifest:   " + t.manifest + (s.manifestFound ? L"" : L" (MISSING)"));
    out.push_back(std::wstring(L"  registered: ") +
                  (!s.registered ? L"no"
                   : s.on        ? L"yes, on (DWORD 0)"
                                 : L"yes, switched off (not DWORD 0)") +
                  (s.registered ? (s.listed ? L", added by this launcher" : L", not added by this launcher") : L""));
    out.push_back(L"  ledger:     " + t.ledger + (s.listed ? L"" : L" (lists nothing)"));
    for (const std::wstring& o : s.others)
        out.push_back(L"  also:       " + o);
    return out;
}

bool move_implicit(const ImplicitTarget& t, const std::wstring& other, std::vector<std::wstring>& notes, std::wstring& error) {
    if (same_path(other, t.manifest)) {
        error = L"that is this install's own registration";
        return false;
    }
    const std::wstring otherLedger = ledger_of_manifest(other, t.machine);
    bool on = false;
    if (!query(t.root, t.subkey, other, on)) {
        notes.push_back(L"no registration of " + other + L" any more");
    } else if (!ledger_lists(otherLedger, other)) {
        error = other + L" wasn't registered by its own launcher (" + otherLedger +
                L" doesn't list it): left as it is; switch it off from that folder's launcher";
        return false;
    } else {
        std::vector<std::wstring> taken;
        // Only that one value, by that install's own ledger (its file in that folder kept up to date).
        const bool ok = unregister_listed(t.root, t.subkey.c_str(), otherLedger,
                                          [&](const std::wstring& v) { return same_path(v, other); }, taken);
        notes.insert(notes.end(), taken.begin(), taken.end());
        if (!ok || query(t.root, t.subkey, other, on)) {
            error = L"the other folder's registration couldn't be taken out (" + other + L"); nothing else was changed";
            return false;
        }
    }
    return register_implicit(t, notes, error);
}

ImplicitState implicit_state(const ImplicitStatus& s) {
    if (s.registered)
        return !s.on ? ImplicitState::SwitchedOff : s.listed ? ImplicitState::Enabled : ImplicitState::EnabledNotOurs;
    if (!s.manifestFound)
        return ImplicitState::ManifestMissing;
    if (const ImplicitStatus::Other* o = implicit_other_folder(s))
        return o->listed ? ImplicitState::OtherFolder : ImplicitState::OtherFolderForeign;
    return ImplicitState::NotEnabled;
}

const ImplicitStatus::Other* implicit_other_folder(const ImplicitStatus& s) {
    for (const ImplicitStatus::Other& o : s.otherList)
        if (!o.machine && o.on && o.manifestFound)
            return &o;
    return nullptr;
}

bool compat_runs_as_admin(const std::wstring& data) {
    size_t i = 0;
    while (i < data.size()) {
        while (i < data.size() && (data[i] == L' ' || data[i] == L'\t'))
            ++i;
        size_t j = i;
        while (j < data.size() && data[j] != L' ' && data[j] != L'\t')
            ++j;
        if (j > i && _wcsicmp(data.substr(i, j - i).c_str(), L"RUNASADMIN") == 0)
            return true;
        i = j;
    }
    return false;
}

bool ac_starter_exe(const std::wstring& path) {
    const std::wstring file = lower(fs::path(path).filename().wstring());
    if (file.size() < 4 || file.compare(file.size() - 4, 4, L".exe") != 0)
        return false;
    return file == L"acs.exe" || file.find(L"content manager") != std::wstring::npos ||
           file.find(L"contentmanager") != std::wstring::npos;
}

ElevationHints elevation_hints(HKEY user, HKEY machine, const std::wstring& subkey, bool processes,
                               const std::wstring& policySubkey) {
    ElevationHints h;
    compat_values(user, subkey, L"HKCU", h);
    compat_values(machine, subkey, L"HKLM", h);
    // UAC off: an administrator's programs (Content Manager, acs.exe) all run elevated. Missing: on (Windows' default).
    HKEY policy = nullptr;
    if (machine && RegOpenKeyExW(machine, policySubkey.c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &policy) == ERROR_SUCCESS) {
        DWORD type = 0, data = 1, size = sizeof(data);
        if (RegQueryValueExW(policy, L"EnableLUA", nullptr, &type, reinterpret_cast<BYTE*>(&data), &size) == ERROR_SUCCESS &&
            type == REG_DWORD && data == 0) {
            h.uacOff = true;
            h.lines.push_back(L"User Account Control is off (EnableLUA=0): an administrator's programs run as administrator");
        }
        RegCloseKey(policy);
    }
    if (!processes)
        return h;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return h;
    PROCESSENTRY32W e{sizeof(e)};
    for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e))
        if (ac_starter_exe(e.szExeFile) && process_elevated(e.th32ProcessID)) {
            h.runningElevated = true;
            h.lines.push_back(std::wstring(e.szExeFile) + L" is running as administrator");
        }
    CloseHandle(snap);
    return h;
}

const ImplicitStatus::Other* implicit_other_machine_folder(const ImplicitStatus& m) {
    for (const ImplicitStatus::Other& o : m.otherList)
        if (o.machine && o.on && o.manifestFound)
            return &o;
    return nullptr;
}

MachineSection machine_section(bool launcherElevated, const ElevationHints& hints, const ImplicitStatus& machine) {
    if (launcherElevated)
        return MachineSection::Elevated;
    // Anything of Sim-QVFR's there (ours, or another folder's that is on): shown, so it can be seen and taken out.
    if (hints.any() || machine.registered || implicit_other_machine_folder(machine))
        return MachineSection::OptIn;
    return MachineSection::Hidden;
}

bool enable_implicit(const ImplicitTarget& user, const ImplicitTarget& machine, bool elevated, std::vector<std::wstring>& notes,
                     std::wstring& error, bool* machineSkipped) {
    if (machineSkipped)
        *machineSkipped = false;
    if (!register_implicit(user, notes, error))
        return false;
    if (!elevated)
        return true;
    const ImplicitStatus m = implicit_status(machine);
    if (!m.registered) {
        if (const ImplicitStatus::Other* o = implicit_other_machine_folder(m)) {
            // As for this user's: two Sim-QVFR layers would both load; the card offers the move (by that folder's ledger).
            notes.push_back(L"machine-wide: another Sim-QVFR folder's registration is on (" + o->manifest +
                            L"); this folder's not added there");
            if (machineSkipped)
                *machineSkipped = true;
            return true;
        }
    }
    std::wstring machineError;
    if (!register_implicit(machine, notes, machineError)) {
        notes.push_back(L"machine-wide: " + machineError);
        if (machineSkipped)
            *machineSkipped = true;
    }
    return true;
}

bool disable_implicit(const ImplicitTarget& user, const ImplicitTarget& machine, bool elevated, std::vector<std::wstring>& notes,
                      bool& machineNeedsAdmin) {
    machineNeedsAdmin = false;
    bool ok = unregister_implicit(user, notes);
    const ImplicitStatus m = implicit_status(machine);
    if (!m.registered || !m.listed)
        return ok;  // nothing of this launcher's there (one it didn't add stays, as in this user's hive)
    if (!elevated) {
        machineNeedsAdmin = true;
        return ok;
    }
    return unregister_implicit(machine, notes) && ok;
}

std::wstring external_start_refusal(const games::GameInfo& game) {
    if (!game.externalStart)
        return {};
    return std::wstring(game.name) + L" is started from Content Manager; Sim-QVFR loads by itself once registered "
                                     L"(the Game tab's card, Enable for Assetto Corsa), not from this launcher.";
}

}  // namespace simqvfr::launcher
