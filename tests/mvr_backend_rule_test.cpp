// The multi-view shader service's backend rule (src/engine/mvr_backend_rule.h), every case: the GPU (an RTX 20 or newer,
// a GTX 16 whose driver answers the two views, no two views at all) x the keys (none, multi_view_software,
// multi_view_force_nvidia, both) x the device (instancing there or not, twins attached or not). An RTX's choice is the
// one the service made before the rule (NVAPI's two views and not multi_view_software: NVIDIA's).
#include <string>

#include "engine/mvr_backend_rule.h"
#include "test_util.h"

using namespace simqvfr::mvs;

namespace {

const char* name(MvrBackend b) {
    return b == MvrBackend::nvapi ? "nvapi" : b == MvrBackend::instanced ? "instanced" : "none";
}

// The decision before the RTX rule: NVAPI's two views and not multi_view_software.
MvrBackend before(const MvrBackendFacts& f) {
    const bool nvapi = f.nvapiTwoViews && !f.forceSoftware;
    return !f.attach ? MvrBackend::none : nvapi ? MvrBackend::nvapi : f.instancing ? MvrBackend::instanced : MvrBackend::none;
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    enum Gpu { rtx, gtx16, noTwoViews };
    const char* gpuName[] = {"RTX 20+", "GTX 16 (driver has XYZW)", "no two views (AMD, Intel, older NVIDIA)"};
    int cases = 0;
    for (int gpu = rtx; gpu <= noTwoViews; ++gpu)
        for (int software = 0; software < 2; ++software)
            for (int force = 0; force < 2; ++force)
                for (int instancing = 0; instancing < 2; ++instancing)
                    for (int attach = 0; attach < 2; ++attach) {
                        MvrBackendFacts f;
                        f.attach = attach != 0;
                        f.nvapiTwoViews = gpu != noTwoViews;
                        f.rtx20 = gpu == rtx;
                        f.instancing = instancing != 0;
                        f.forceSoftware = software != 0;
                        f.forceNvidia = force != 0;
                        const MvrBackendPick p = mvr_backend_pick(f);
                        // What each case must be.
                        MvrBackend want = MvrBackend::none;
                        bool wantNvapi = false;
                        if (gpu == rtx)
                            wantNvapi = !software;
                        else if (gpu == gtx16)
                            wantNvapi = !software && force;
                        if (f.attach)
                            want = wantNvapi ? MvrBackend::nvapi : f.instancing ? MvrBackend::instanced : MvrBackend::none;
                        const std::string what = std::string(gpuName[gpu]) + ", multi_view_software " +
                                                 std::to_string(software) + ", multi_view_force_nvidia " +
                                                 std::to_string(force) + ", instancing " + std::to_string(instancing) +
                                                 ", attach " + std::to_string(attach) + " -> " + name(p.backend);
                        check(p.backend == want && p.nvapi == wantNvapi, what.c_str());
                        ++cases;
                        // An RTX's (and any card's without force_nvidia whose driver lacks the two views) is the old one.
                        if (gpu == rtx || gpu == noTwoViews)
                            check(p.backend == before(f), ("unchanged from before the rule: " + what).c_str());
                        // The reason matches.
                        const MvrBackendWhy why = gpu == noTwoViews ? MvrBackendWhy::noTwoViews
                                                  : software        ? MvrBackendWhy::softwareForced
                                                  : gpu == rtx      ? MvrBackendWhy::nvidia
                                                  : force           ? MvrBackendWhy::nvidiaForced
                                                                    : MvrBackendWhy::notRtx;
                        check(p.why == why, ("its reason: " + what).c_str());
                    }
    check(cases == 48, "48 cases");
    {  // The player's GTX 16 (no keys): instancing from the start, NVIDIA's requirement named.
        MvrBackendFacts f;
        f.attach = f.nvapiTwoViews = f.instancing = true;
        const MvrBackendPick p = mvr_backend_pick(f);
        check(p.backend == MvrBackend::instanced && !p.nvapi && p.why == MvrBackendWhy::notRtx,
              "a GTX 16 with no keys: instancing, reason notRtx");
    }
    return test_result();
}
