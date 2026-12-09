// A game mod built against the SDK's public headers as they were frozen in tests/sdk_abi1_snapshot_2026-12-06 (the
// SDK of feature/mod-manager, 2026-12-06), never against src/mod_api: sdk_abi1_compat_test loads it into the current
// core and checks that a mod built then still loads, is called and works without a rebuild. It uses what a mod of that
// SDK could: the host entries of its SqvfrHost (and no further: its sizeof ends there), the multi-view shader service and
// the twins' private-data GUIDs of its mod_multi_view.hpp. The checks it makes from inside are exported for the test.
// Not in any package: its folder is beside the build (sqvfr_add_mod's mods\<config>\abi1compat). Built a second time
// against tests/sdk_abi1_snapshot_v2.0.1 as abi1compat201 (SQVFR_ABI1_COMPAT_MOD_ID, CMakeLists.txt).
#ifndef SQVFR_ABI1_COMPAT_MOD_ID
#define SQVFR_ABI1_COMPAT_MOD_ID "abi1compat"
#endif
#include <windows.h>
#include <d3d11.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "mod.hpp"
#include "mod_multi_view.hpp"

namespace {

const SqvfrHost* host = nullptr;
std::string problems;  // every failed check of the host, by name
int32_t counts[6] = {};  // instance_created, d3d11_session, frame_end, session_destroyed calls; install's result; the
                         // device given to the service

void expect(bool ok, const char* what) {
    if (!ok)
        problems += problems.empty() ? what : std::string("; ") + what;
}

class Compat final : public sqvfr::Mod {
public:
    int32_t has_qvfr() override { return 0; }
    int32_t observes_d3d11() override { return 1; }
    void instance_created(const wchar_t*, const wchar_t*) override {
        ++counts[0];
        // As a multi-view mod of that SDK: the service installed before the game makes its device, twins attached.
        counts[4] = host->multi_view_shaders_install(nullptr, 1, 0);
    }
    void d3d11_session(void* device) override {
        ++counts[1];
        host->multi_view_shaders_device(device);
        counts[5] = device ? 1 : 0;
    }
    void frame_end() override {
        ++counts[2];
        host->multi_view_shaders_frame_end();
    }
    void session_destroyed() override { ++counts[3]; }
};

}  // namespace

extern "C" __declspec(dllexport) const SqvfrMod* sqvfr_mod_entry(const SqvfrHost* h) {
    if (!h || h->abi != SQVFR_ABI_VERSION || !h->gameId)
        return nullptr;
    host = h;
    static Compat mod;
    static const SqvfrMod table = sqvfr::mod_table(mod, h->gameId);
    return &table;
}

// The sizes this mod was built with (its SqvfrHost and SqvfrMod) and the host table's own size as the core passed it.
extern "C" __declspec(dllexport) void compat_sizes(uint32_t* hostBuilt, uint32_t* modBuilt, uint32_t* hostSeen) {
    *hostBuilt = sizeof(SqvfrHost);
    *modBuilt = sizeof(SqvfrMod);
    *hostSeen = host ? host->size : 0;
}

// The host entries of its SDK called as a mod would, before any session: each answers what that SDK documents. Writes
// the failed checks' names (empty: none) and returns how many entries were called.
extern "C" __declspec(dllexport) int32_t compat_host_checks(char* out, uint32_t outSize) {
    problems.clear();
    int32_t called = 0;
    const auto call = [&called](bool ok, const char* what) {
        ++called;
        expect(ok, what);
    };
    call(host != nullptr, "the host table kept");
    if (host) {
        call(host->abi == SQVFR_ABI_VERSION, "abi");
        call(host->size >= sizeof(SqvfrHost), "the host table covers every entry this SDK has");
        call(host->gameId && std::strcmp(host->gameId, "ats") == 0, "gameId");
        call(host->modId && std::strcmp(host->modId, SQVFR_ABI1_COMPAT_MOD_ID) == 0, "modId");
        host->log(SQVFR_LOG_INFO, "abi1compat: host checks (a mod built with the 2026-12-06 SDK)");
        host->log(SQVFR_LOG_DEBUG, "abi1compat: a debug line");
        call(host->log_debug_on() == 0 || host->log_debug_on() == 1, "log_debug_on");
        call(host->ini_path() != nullptr && host->log_dir() != nullptr && host->captures_dir() != nullptr,
             "ini_path, log_dir, captures_dir never null");
        call(host->core_dir() != nullptr && host->core_dir()[0] != 0, "core_dir");
        char value[32] = {};
        call(host->mod_setting(host, "not_a_setting", value, sizeof(value)) == -1, "mod_setting of a key not set");
        call(!sqvfr::setting_on(host, "not_a_setting", false), "sqvfr::setting_on's default");
        SqvfrRect rect = sqvfr::sized<SqvfrRect>();
        call(host->view_rect(host, 0, 100, 100, &rect) == 0 && rect.size == sizeof(SqvfrRect),
             "view_rect before qvfr_start: 0, out untouched");
        SqvfrGpuLoad load = sqvfr::sized<SqvfrGpuLoad>();
        const int32_t sampled = host->gpu_load_latest(&load);
        call((sampled == 0 || sampled == 1) && load.size == sizeof(SqvfrGpuLoad), "gpu_load_latest");
        const int32_t eye = host->eye_off();
        call(eye >= -1 && eye <= 1, "eye_off");
        call(host->extension(host, "sqvfr.nothing", 1) == nullptr, "extension: an unknown name is null");
        call(host->qvfr_off_test(SQVFR_QVFR_OFF_TEST_VALUE) >= 0, "qvfr_off_test's value");
        const int32_t fg = host->framegen_wanted();
        call(fg == 0 || fg == 1, "framegen_wanted");
        call(host->nvapi_status_name(0) != nullptr, "nvapi_status_name");
        call(host->multi_view_shaders_count(12345) == 0, "multi_view_shaders_count of an unknown counter: 0");
        call(host->multi_view_shaders_backend() == SQVFR_MVS_BACKEND_NONE, "multi_view_shaders_backend before a device");
        call(host->d3d11_hooks_installed() == 0, "d3d11_hooks_installed before an install");
        call(host->d3d11_hooks_install(nullptr, 0, nullptr) == 0, "d3d11_hooks_install without a context refuses");
        call(host->fixation_create(nullptr, "abi1compat") == nullptr, "fixation_create without a device: null");
        call(host->fixation_metres(nullptr) == 0, "fixation_metres of none: 0");
    }
    if (out && outSize) {
        std::snprintf(out, outSize, "%s", problems.c_str());
    }
    return called;
}

// What the core called (see `counts`).
extern "C" __declspec(dllexport) void compat_counts(int32_t out[6]) { std::memcpy(out, counts, sizeof(counts)); }

// A game vertex shader's twin under this SDK's GUIDs (`instanced` 1: kMultiViewInstancedTwin, 0: kMultiViewTwin), with
// a reference; null: none attached.
extern "C" __declspec(dllexport) void* compat_twin(void* vertexShader, int32_t instanced) {
    auto* vs = static_cast<ID3D11VertexShader*>(vertexShader);
    ID3D11VertexShader* twin = nullptr;
    UINT size = sizeof(twin);
    if (!vs || FAILED(vs->GetPrivateData(instanced ? sqvfr::kMultiViewInstancedTwin : sqvfr::kMultiViewTwin, &size, &twin)))
        return nullptr;
    return twin;
}

// The constant buffer slot this SDK says the twins read their remap from, and the remap it makes for a focus view
// over the middle half of its eye (each tangent edge halved): (2, 0, 2, 0).
extern "C" __declspec(dllexport) uint32_t compat_remap(float out[4]) {
    const float eye[4] = {-1, 1, 1, -1}, focus[4] = {-0.5f, 0.5f, 0.5f, -0.5f};
    const sqvfr::MultiViewRemap r = sqvfr::multi_view_remap(eye, focus);
    out[0] = r.a;
    out[1] = r.b;
    out[2] = r.c;
    out[3] = r.d;
    return sqvfr::kMultiViewRemapSlot;
}
