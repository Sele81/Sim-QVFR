// A game's logs folder kept to the newest of each kind (launcher/log_retention.h says what and why): the launcher at
// each launch (main.cpp), and the layer's implicit start in a game another program starts (layer/implicit_start.cpp:
// Assetto Corsa from Content Manager, where no launch of the launcher's ever prunes), with the same rules. Header-only,
// so the launcher and the layer each compile it without sharing an object.
//
// It never touches anything it can't be sure is Sim-QVFR's own:
//   - only the exact names below (<stamp> = 8 digits, '-', 6 digits; <time> = 6 digits), directly in the logs folder,
//     and nothing at all when the logs folder is a link or junction;
//   - only plain files, never a link or junction; a minidump only if it starts "MDMP", a zip only if it starts "PK";
//   - a run folder is never removed recursively: the files a launch writes into it go (launch.txt, the ini copy,
//     openxr-loader.log, openxr-explicit-before.reg, game-settings.txt, the layer manifests *.json), then the folder only
//     if that left it empty; a subfolder or any other file keeps it.
// Never touched either: openxr-registrations\ and the diagnostics' own output (captures*, pix, shaders, image dumps),
// which the user asked for. Nothing here throws.
#pragma once

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace simqvfr {

inline constexpr int kKeepSessions = 30;  // session-<stamp>.log and run-<stamp>\, each
inline constexpr int kKeepHangDumps = 5;
inline constexpr int kKeepRegistryBackups = 10;
inline constexpr int kKeepReports = 5;
inline constexpr int kKeepCpuProfiles = 10;

struct PruneResult {
    int removed = 0;     // files and folders
    uint64_t bytes = 0;  // their size
    bool cut = false;    // stopped at the most removals asked for: more is left for the next time
};

namespace log_prune {

// `name` is exactly `pattern`, each '#' a digit ("session-########-######.log").
inline bool named(const std::wstring& name, const wchar_t* pattern) {
    const size_t n = std::wcslen(pattern);
    if (name.size() != n)
        return false;
    for (size_t i = 0; i < n; ++i)
        if (pattern[i] == L'#' ? !(name[i] >= L'0' && name[i] <= L'9') : name[i] != pattern[i])
            return false;
    return true;
}

// A link, junction or other reparse point: never followed, never removed.
inline bool reparse_point(const std::filesystem::path& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

// A plain file (not a link) that starts with `magic` (nullptr: any content).
inline bool plain_file(const std::filesystem::path& p, const char* magic = nullptr) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(p, ec)) || ec || reparse_point(p))
        return false;
    if (!magic)
        return true;
    char head[8] = {};
    std::ifstream in(p, std::ios::binary);
    const size_t n = std::strlen(magic);
    return in.read(head, static_cast<std::streamsize>(n)) && std::memcmp(head, magic, n) == 0;
}

struct Entry {
    std::filesystem::path path;
    std::wstring name;
    std::filesystem::file_time_type time;
    bool folder = false;
};

// What a launch writes into its run folder (launcher main.cpp, launch_plan.cpp; the implicit start's launch.txt and
// ini copy): the only files a pruned one may lose.
inline bool run_file(const std::filesystem::path& p) {
    const std::wstring name = p.filename().wstring();
    const bool json = name.size() > 5 && _wcsicmp(name.c_str() + name.size() - 5, L".json") == 0;
    return plain_file(p) && (name == L"launch.txt" || name == L"sim-qvfr.ini" || name == L"ace-quadview.ini" ||
                             name == L"openxr-loader.log" || name == L"openxr-explicit-before.reg" ||
                             name == L"game-settings.txt" || json);
}

// Removals left: below 0, no limit.
struct Budget {
    int left = -1;
    bool take(PruneResult& r) {
        if (left == 0) {
            r.cut = true;
            return false;
        }
        if (left > 0)
            --left;
        return true;
    }
};

// A file: removed. A run folder: the launch's own files in it removed, then the folder if that left it empty; anything
// else in it (a subfolder, a file a launch doesn't write) keeps the folder and itself. Nothing recursive.
inline void remove(const Entry& e, PruneResult& r) {
    std::error_code ec;
    if (!e.folder) {
        const uintmax_t bytes = std::filesystem::file_size(e.path, ec);
        const uint64_t size = ec ? 0 : bytes;
        if (std::filesystem::remove(e.path, ec) && !ec) {
            ++r.removed;
            r.bytes += size;
        }
        return;
    }
    std::vector<std::filesystem::path> files;
    for (auto it = std::filesystem::directory_iterator(e.path, ec); !ec && it != std::filesystem::directory_iterator();
         it.increment(ec))
        if (run_file(it->path()))
            files.push_back(it->path());
    for (const std::filesystem::path& f : files) {
        std::error_code fe;
        const uintmax_t n = std::filesystem::file_size(f, fe);
        if (!fe && std::filesystem::remove(f, fe) && !fe)
            r.bytes += n;
    }
    if (RemoveDirectoryW(e.path.c_str()))  // only when empty
        ++r.removed;
}

// All but the newest `keep` of `list`, newest by name (their names hold a sortable stamp) or by file time; the oldest
// go first, as many as `budget` allows.
inline void keep_newest(std::vector<Entry> list, size_t keep, bool byName, Budget& budget, PruneResult& r) {
    if (list.size() <= keep)
        return;
    std::sort(list.begin(), list.end(), [byName](const Entry& a, const Entry& b) {
        return byName ? a.name < b.name : a.time < b.time;
    });
    for (size_t i = 0; i + keep < list.size(); ++i)
        if (budget.take(r))
            remove(list[i], r);
}

}  // namespace log_prune

// The logs folder `logsFolder` kept to the newest of each kind (above). `maxRemovals` (above 0) bounds the work of one
// call (the implicit start runs inside the game's process at its load): the oldest go first, the rest at the next call.
inline PruneResult prune_logs_folder(const std::wstring& logsFolder, int maxRemovals = -1) {
    namespace fs = std::filesystem;
    using namespace log_prune;
    PruneResult r;
    try {
        std::error_code ec;
        if (logsFolder.empty() || !fs::is_directory(fs::symlink_status(logsFolder, ec)) || ec || reparse_point(logsFolder))
            return r;  // missing, or a link or junction: not looked into
        std::vector<Entry> sessions, runs, dumps, machineRegs, userRegs, reports, zips, profiles;
        for (auto it = fs::directory_iterator(logsFolder, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::error_code e;
            const fs::path& p = it->path();
            const std::wstring name = p.filename().wstring();
            Entry entry{p, name, it->last_write_time(e)};
            // Only the exact names Sim-QVFR writes, and a zip or minidump only with its own signature.
            if (named(name, L"run-########-######")) {
                if (fs::is_directory(fs::symlink_status(p, e)) && !reparse_point(p)) {
                    entry.folder = true;
                    runs.push_back(entry);
                }
            } else if (named(name, L"session-########-######.log") && plain_file(p)) {
                sessions.push_back(entry);
            } else if (named(name, L"hang-######.dmp") && plain_file(p, "MDMP")) {
                dumps.push_back(entry);
            } else if (named(name, L"openxr-layers-machine-########-######.reg") && plain_file(p)) {
                machineRegs.push_back(entry);
            } else if (named(name, L"openxr-layers-user-########-######.reg") && plain_file(p)) {
                userRegs.push_back(entry);
            } else if (named(name, L"sim-qvfr-report-########-######.zip") && plain_file(p, "PK")) {
                reports.push_back(entry);
            } else if (named(name, L"sim-qvfr-logs-########-######.zip") && plain_file(p, "PK")) {
                zips.push_back(entry);
            } else if (named(name, L"cpu-profile-########-######.txt") && plain_file(p)) {
                profiles.push_back(entry);
            }
        }
        Budget budget{maxRemovals > 0 ? maxRemovals : -1};
        keep_newest(sessions, kKeepSessions, true, budget, r);
        keep_newest(runs, kKeepSessions, true, budget, r);
        keep_newest(dumps, kKeepHangDumps, false, budget, r);
        keep_newest(reports, kKeepReports, true, budget, r);
        keep_newest(zips, kKeepReports, true, budget, r);
        keep_newest(profiles, kKeepCpuProfiles, true, budget, r);
        for (std::vector<Entry>* regs : {&machineRegs, &userRegs}) {
            if (regs->size() <= static_cast<size_t>(kKeepRegistryBackups) + 1)
                continue;
            std::sort(regs->begin(), regs->end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
            regs->erase(regs->begin());  // the oldest stays: Windows' layers before the first change
            keep_newest(*regs, kKeepRegistryBackups, true, budget, r);
        }
    } catch (...) {  // (a bad_alloc, a path the system can't convert): what was done stays done
    }
    return r;
}

}  // namespace simqvfr
