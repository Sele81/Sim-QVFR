// The multi-view shader service's choice between NVIDIA's multi-view rendering and Sim-QVFR's own (instancing), as a
// pure function (multi_view_shaders.cpp asks it at the game's device; games/multi_view.cpp words the layer's line from
// it; tests/mvr_backend_rule_test.cpp checks it). No D3D, no NVAPI: the facts are gathered by the callers.
//
// NVIDIA's multi-view rendering needs an RTX 20 series or newer (NVIDIA's requirement; nvapi_gpus.h two_views_gpu): a
// GTX 16 card whose driver answers the two views (XYZW) is put on instancing from the start, like any other GPU without
// it. [experiment] multi_view_software=1 puts any card on instancing (as always); [experiment] multi_view_force_nvidia=1
// (development builds only, dev_build.h) lets NVIDIA's run where the driver has the two views on a card without RTX, for
// testing on such cards. multi_view_software wins over it.
#pragma once

namespace simqvfr::mvs {

// How the eye passes draw their focus views: none (four passes), NVIDIA's multi-view rendering, or instancing.
enum class MvrBackend { none, nvapi, instanced };

struct MvrBackendFacts {
    bool attach = false;        // the service attaches twins (multi_view_shaders_install's attachTwins)
    bool nvapiTwoViews = false; // NVAPI loaded and the device has two views with an own position (XYZW)
    bool rtx20 = false;         // an RTX 20 series or newer in this PC (nvapi::two_views_gpu())
    bool instancing = false;    // a vertex shader may pick the viewport on the device (D3D11_OPTIONS3)
    bool forceSoftware = false; // [experiment] multi_view_software=1
    bool forceNvidia = false;   // [experiment] multi_view_force_nvidia=1, already gated to development builds
};

// Why NVIDIA's wasn't taken (or was).
enum class MvrBackendWhy {
    nvidia,         // NVIDIA's: the driver has the two views on an RTX 20 or newer
    nvidiaForced,   // NVIDIA's on a card without RTX: multi_view_force_nvidia=1
    softwareForced, // the driver has the two views; multi_view_software=1
    notRtx,         // the driver has the two views but no RTX 20 or newer was found: NVIDIA's requirement
    noTwoViews,     // the driver hasn't the two views (no NVAPI, another GPU vendor, under RenderDoc)
};

struct MvrBackendPick {
    bool nvapi = false;  // NVIDIA's multi-view rendering usable (the service makes its NVAPI twins)
    MvrBackend backend = MvrBackend::none;
    MvrBackendWhy why = MvrBackendWhy::noTwoViews;
};

inline MvrBackendPick mvr_backend_pick(const MvrBackendFacts& f) {
    MvrBackendPick p;
    if (!f.nvapiTwoViews)
        p.why = MvrBackendWhy::noTwoViews;
    else if (f.forceSoftware)
        p.why = MvrBackendWhy::softwareForced;
    else if (f.rtx20)
        p.why = MvrBackendWhy::nvidia;
    else if (f.forceNvidia)
        p.why = MvrBackendWhy::nvidiaForced;
    else
        p.why = MvrBackendWhy::notRtx;
    p.nvapi = p.why == MvrBackendWhy::nvidia || p.why == MvrBackendWhy::nvidiaForced;
    p.backend = !f.attach ? MvrBackend::none
                : p.nvapi ? MvrBackend::nvapi
                : f.instancing ? MvrBackend::instanced
                               : MvrBackend::none;
    return p;
}

}  // namespace simqvfr::mvs
