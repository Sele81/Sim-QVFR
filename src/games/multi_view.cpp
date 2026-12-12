// Multi-view rendering for this run (multi_view.h).
#include "multi_view.h"

#include <windows.h>

#include "../dev_build.h"
#include "../engine/nvapi_gpus.h"

namespace simqvfr::games {

bool multi_view_on(const GameInfo* game, const wchar_t* ini, std::string* why) {
    const auto say = [&](const std::string& text, bool on) {
        if (why)
            *why = text;
        return on;
    };
    if (!game || !game->features.multiView)
        return say("off: not for this game", false);
    const bool software = ini && GetPrivateProfileIntW(L"experiment", L"multi_view_software", 0, ini) != 0;
    if (const nvapi::Gpu* gpu = nvapi::two_views_gpu())
        return say((gpu->name.empty() ? std::string("an NVIDIA GPU") : gpu->name) +
                       (software ? ": Sim-QVFR's own (instancing; multi_view_software=1)"
                                 : ": NVIDIA's multi-view rendering"),
                   true);
    std::string names;
    for (const nvapi::Gpu& gpu : nvapi::gpus())
        names += (names.empty() ? "" : ", ") + (gpu.name.empty() ? std::string("unnamed") : gpu.name);
    // [experiment] multi_view_force_nvidia=1 (development builds only): the service tries NVIDIA's on a card without RTX
    // where the driver has the two views (engine/mvr_backend_rule.h).
    const bool forceNvidia =
        kDevBuild && ini && GetPrivateProfileIntW(L"experiment", L"multi_view_force_nvidia", 0, ini) != 0;
    if (forceNvidia && !software && !names.empty())
        return say(names + ": NVIDIA's multi-view rendering where the driver has it (multi_view_force_nvidia=1; "
                           "it needs an RTX 20 series or newer)",
                   true);
    return say(std::string("Sim-QVFR's own (instancing)") +
                   (names.empty() ? ""
                                  : "; NVIDIA's multi-view rendering needs an RTX 20 series or newer, not " + names),
               true);
}

}  // namespace simqvfr::games
