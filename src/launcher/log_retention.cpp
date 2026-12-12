#include "log_retention.h"

#include "../text.h"
#include "leftovers.h"

#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace simqvfr::launcher {
namespace {

using log_prune::reparse_point;

uint64_t size_of(const fs::path& p) {
    std::error_code ec;
    if (!fs::is_directory(p, ec)) {
        const uintmax_t n = fs::file_size(p, ec);
        return ec ? 0 : n;
    }
    uint64_t total = 0;
    for (auto it = fs::recursive_directory_iterator(p, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code e;
        if (it->is_regular_file(e)) {
            const uintmax_t n = it->file_size(e);
            total += e ? 0 : n;
        }
    }
    return total;
}

}  // namespace

// At each launch, no bound on the work (log_prune.h).
PruneResult prune_logs(const std::wstring& logsFolder) { return prune_logs_folder(logsFolder); }

std::vector<std::wstring> diagnostics_paths(const std::wstring& logsFolder) {
    std::vector<std::wstring> out;
    std::error_code ec;
    if (!fs::is_directory(fs::symlink_status(logsFolder, ec)) || ec || reparse_point(logsFolder))
        return out;  // missing, or a link or junction: not looked into
    for (auto it = fs::directory_iterator(logsFolder, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::error_code e;
        const std::wstring name = it->path().filename().wstring();
        if (reparse_point(it->path()))  // a link or junction: never sent to the Recycle Bin
            continue;
        const bool folder = fs::is_directory(fs::symlink_status(it->path(), e));
        if (folder ? name == L"captures" || starts_with(name, L"captures-") || name == L"pix" || name == L"shaders"
                   : is_leftover(it->path()))  // an older version's copy of a game's program, by leftovers.h's rules
            out.push_back(it->path().wstring());
    }
    std::sort(out.begin(), out.end());
    return out;
}

LogsUse logs_use(const std::wstring& logsFolder) {
    LogsUse u;
    u.bytes = size_of(logsFolder);
    for (const std::wstring& path : diagnostics_paths(logsFolder))
        u.diagnosticsBytes += size_of(path);
    return u;
}

std::wstring size_text(uint64_t bytes) {
    wchar_t s[32];
    if (bytes >= (1ull << 30))
        swprintf_s(s, L"%.1f GB", bytes / double(1ull << 30));
    else if (bytes >= (1ull << 20))
        swprintf_s(s, L"%.1f MB", bytes / double(1ull << 20));
    else
        swprintf_s(s, L"%llu KB", static_cast<unsigned long long>((bytes + 1023) / 1024));
    return s;
}

}  // namespace simqvfr::launcher
