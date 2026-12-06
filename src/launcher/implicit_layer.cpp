#include "implicit_layer.h"

#include <filesystem>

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

bool ledger_lists(const ImplicitTarget& t) {
    std::string text;
    Ledger ledger;
    if (!read_file(t.ledger, text) || !parse_ledger(text, ledger))
        return false;
    for (const std::wstring& v : ledger.values)
        if (same_path(v, t.manifest))
            return true;
    return false;
}

// Every value under root\subkey naming a Sim-QVFR manifest (its file name) other than `skip`, with its state.
void sim_qvfr_values(HKEY root, const std::wstring& subkey, const wchar_t* hive, const std::wstring& skip,
                     std::vector<std::wstring>& out) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey.c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS)
        return;
    const std::wstring file = widen(kLayerName) + L".json";
    std::vector<wchar_t> name(32768);
    for (DWORD i = 0;; ++i) {
        DWORD length = static_cast<DWORD>(name.size()), type = 0, data = 1, size = sizeof(data);
        const LSTATUS s = RegEnumValueW(key, i, name.data(), &length, nullptr, &type, reinterpret_cast<BYTE*>(&data), &size);
        if (s == ERROR_NO_MORE_ITEMS)
            break;
        if (s != ERROR_SUCCESS && s != ERROR_MORE_DATA)
            continue;
        const std::wstring value(name.data(), length);
        if (!same_path(fs::path(value).filename().wstring(), file) || (!skip.empty() && same_path(value, skip)))
            continue;
        const bool on = s == ERROR_SUCCESS && type == REG_DWORD && size == sizeof(data) && data == 0;
        out.push_back(std::wstring(hive) + L": " + value + (on ? L" (on)" : L" (off)"));
    }
    RegCloseKey(key);
}

}  // namespace

ImplicitTarget implicit_target(const std::wstring& launcherFolder, const std::wstring& layerFolder) {
    ImplicitTarget t;
    t.manifest = (fs::path(layerFolder) / (widen(kLayerName) + L".json")).lexically_normal().wstring();
    t.ledger = (fs::path(launcherFolder) / L"logs" / L"openxr-implicit" / L"HKCU.txt").wstring();
    return t;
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
    const std::wstring backup = (folder / (L"HKCU-" + file_stamp(now) + L".reg")).wstring();
    return register_layers(t.root, t.subkey.c_str(), false, {t.manifest}, t.ledger, backup, notes, error);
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
    sim_qvfr_values(t.root, t.subkey, L"HKCU", t.manifest, s.others);
    if (t.machineRoot)
        sim_qvfr_values(t.machineRoot, t.subkey, L"HKLM", {}, s.others);
    return s;
}

std::vector<std::wstring> implicit_status_lines(const ImplicitTarget& t, const ImplicitStatus& s) {
    std::vector<std::wstring> out;
    out.push_back(L"Sim-QVFR implicit OpenXR layer (HKCU\\" + t.subkey + L")");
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

std::wstring external_start_refusal(const games::GameInfo& game) {
    if (!game.externalStart)
        return {};
    return std::wstring(game.name) + L" is started from Content Manager; Sim-QVFR loads by itself once registered "
                                     L"(sim-qvfr-launcher --register-implicit), not from this launcher.";
}

}  // namespace simqvfr::launcher
