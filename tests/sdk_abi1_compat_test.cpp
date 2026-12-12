// ABI 1's promise to mods already built, checked with one: tests/sdk_abi1_compat_mod.cpp, compiled against the SDK's
// headers frozen as feature/mod-manager had them on 2026-12-06 (tests/sdk_abi1_snapshot_2026-12-06, 2.0.0's ABI; this
// file as sdk_abi1_compat_test) and as the v2.0.1 release shipped them (tests/sdk_abi1_snapshot_v2.0.1, as
// sdk_abi1_compat_v2_0_1_test; CMakeLists.txt names the DLL, its id and its SDK), never edited again, loaded by the
// current core as the loader loads any mod. Whatever the core appends to its tables later, such a
// mod must load, be called, find the host entries it was built with doing what its SDK said, find the multi-view
// twins under its SDK's GUIDs reading their remap where its SDK said (drawn on a WARP device), and get the core's
// defaults for every entry its table doesn't reach.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "games/scssoftware/ats/game.h"
#include "mod_api/mod_api.h"
#include "mod_api/mod_loader.h"
#include "mod_api/plugin_adapter.h"
#include "test_util.h"
#include "two_view_draw.h"

using Microsoft::WRL::ComPtr;

namespace {

using SizesFn = void (*)(uint32_t*, uint32_t*, uint32_t*);
using HostChecksFn = int32_t (*)(char*, uint32_t);
using CountsFn = void (*)(int32_t*);
using TwinFn = void* (*)(void*, int32_t);
using RemapFn = uint32_t (*)(float*);

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    std::wstring path = SQVFR_ABI1_COMPAT_DLL;
    for (wchar_t& c : path)
        if (c == L'/')
            c = L'\\';
    std::string why;
#ifndef SQVFR_ABI1_COMPAT_ID
#define SQVFR_ABI1_COMPAT_ID "abi1compat"
#define SQVFR_ABI1_COMPAT_SDK "2026-12-06"
#endif
    auto a = simqvfr::mod_api::load_mod_dll(path, &::ats::kGame, why, SQVFR_ABI1_COMPAT_ID);
    check(a != nullptr, (std::string("the mod built with the ") + SQVFR_ABI1_COMPAT_SDK + " SDK loads" +
                         (why.empty() ? std::string() : ": " + why))
                            .c_str());
    if (!a)
        return test_result();
    HMODULE module = GetModuleHandleW(path.c_str());
    const auto sizes = reinterpret_cast<SizesFn>(GetProcAddress(module, "compat_sizes"));
    const auto hostChecks = reinterpret_cast<HostChecksFn>(GetProcAddress(module, "compat_host_checks"));
    const auto counts = reinterpret_cast<CountsFn>(GetProcAddress(module, "compat_counts"));
    const auto twinOf = reinterpret_cast<TwinFn>(GetProcAddress(module, "compat_twin"));
    const auto remapOf = reinterpret_cast<RemapFn>(GetProcAddress(module, "compat_remap"));
    check(module && sizes && hostChecks && counts && twinOf && remapOf, "its test exports found");
    if (!module || !sizes || !hostChecks || !counts || !twinOf || !remapOf)
        return test_result();

    // The tables: the mod's as it was built, the host's at least as large as the mod knew it.
    uint32_t hostBuilt = 0, modBuilt = 0, hostSeen = 0;
    sizes(&hostBuilt, &modBuilt, &hostSeen);
    char what[512];
    std::snprintf(what, sizeof(what), "sizes: the mod's SqvfrMod %u bytes (the core's %zu), its SqvfrHost %u, the host's %u",
                  modBuilt, sizeof(SqvfrMod), hostBuilt, hostSeen);
    check(a->table().size == modBuilt && a->table().abi == SQVFR_ABI_VERSION && modBuilt <= sizeof(SqvfrMod) &&
              hostSeen == sizeof(SqvfrHost) && hostBuilt <= hostSeen,
          what);

    // The mod's own answers, and the core's defaults for everything it leaves to them (null entries, and any entry
    // the core has beyond the mod's table).
    check(!a->has_qvfr() && a->observes_d3d11(), "its answers: no QVFR, observes D3D11");
    check(!a->own_qvfr(L"") && !a->qvfr_eye_columns() && !a->qvfr_one_view_size() && !a->qvfr_separate_views() &&
              !a->wants_gaze() && !a->shows_overlay() && !a->qvfr_focus_own_targets() && !a->qvfr_focus_dlss() &&
              !a->defer_swapchain_destroy() && a->attaches_action_sets(),
          "the core's defaults for what it leaves out");
    {
        SqvfrMod shorter = a->table();
        shorter.size = static_cast<uint32_t>(offsetof(SqvfrMod, qvfr_focus_own_targets));
        std::string shortWhy;
        auto s = simqvfr::mod_api::PluginAdapter::create(&::ats::kGame, &shorter, shortWhy);
        check(s && !s->has_qvfr() && s->observes_d3d11() && !s->qvfr_focus_own_targets() && !s->defer_swapchain_destroy(),
              "its table cut before 2026-12-01's entries: the same answers, the core's defaults beyond");
    }

    // The host entries it was built with, called from inside the mod.
    char problems[512] = {};
    const int32_t called = hostChecks(problems, sizeof(problems));
    std::snprintf(what, sizeof(what), "the host entries it knows, called from the mod: %d checks, failed: %s", called,
                  problems[0] ? problems : "none");
    check(called == 23 && problems[0] == 0, what);

    // Multi-view as its SDK described it: the service installed at instance creation, the device at the session, every
    // vertex shader with its twins under the SDK's GUIDs.
    a->instance_created(L"", L"off");
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    const bool made = SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                                  D3D11_SDK_VERSION, &device, nullptr, &context));
    check(made, "a WARP device (made while the service hooks device creation)");
    if (!made)
        return test_result();
    a->d3d11_session(device.Get());
    a->frame_end();
    int32_t n[6] = {};
    counts(n);
    std::snprintf(what, sizeof(what), "called: instance_created %d, d3d11_session %d, frame_end %d; install %d, device %d",
                  n[0], n[1], n[2], n[4], n[5]);
    check(n[0] == 1 && n[1] == 1 && n[2] == 1 && n[4] == 1 && n[5] == 1, what);

    const std::vector<uint8_t> vsCode = two_view_draw::compile(two_view_draw::kQuadVs, "vs_4_0");
    ComPtr<ID3D11VertexShader> vs;
    check(!vsCode.empty() && SUCCEEDED(device->CreateVertexShader(vsCode.data(), vsCode.size(), nullptr, &vs)) && vs,
          "the game's vertex shader created as before");
    if (!vs)
        return test_result();
    ComPtr<ID3D11VertexShader> instanced, nvidia;
    instanced.Attach(static_cast<ID3D11VertexShader*>(twinOf(vs.Get(), 1)));
    nvidia.Attach(static_cast<ID3D11VertexShader*>(twinOf(vs.Get(), 0)));
    check(instanced && !nvidia, "its instanced twin under the SDK's kMultiViewInstancedTwin (no NVIDIA twin on WARP)");
    if (!instanced)
        return test_result();
    float remap[4] = {};
    const uint32_t slot = remapOf(remap);
    std::snprintf(what, sizeof(what), "the SDK's remap slot %u and remap (%.2f, %.2f, %.2f, %.2f)", slot, remap[0],
                  remap[1], remap[2], remap[3]);
    check(slot == 13 && remap[0] == 2 && remap[1] == 0 && remap[2] == 2 && remap[3] == 0, what);
    // The eye's quad covers its viewport's pixels 12-19; the focus view's, scaled 2x by the remap, 8-23. Without the
    // remap bound the second view collapses to a point and draws nothing.
    const two_view_draw::Drawn bound = two_view_draw::draw(device.Get(), context.Get(), instanced.Get(), slot, remap);
    const two_view_draw::Drawn unbound = two_view_draw::draw(device.Get(), context.Get(), instanced.Get(), slot, nullptr);
    check(bound.ok && unbound.ok, "drawn both ways on WARP");
    check(bound.at(16, 16) && !bound.at(9, 9) && !bound.at(2, 2), "view 0: the eye's quad in viewport 0, as the game drew it");
    check(bound.at(32 + 16, 16) && bound.at(32 + 9, 9) && !bound.at(32 + 6, 6),
          "view 1: the remap from the SDK's slot, read by the twin (the quad twice as large in viewport 1)");
    check(unbound.at(16, 16) && !unbound.at(32 + 16, 16) && !unbound.at(32 + 9, 9),
          "with nothing in that slot, view 1 draws nothing: the twin reads its remap there and nowhere else");
    a->session_destroyed();
    counts(n);
    check(n[3] == 1, "session_destroyed called");
    return test_result();
}
