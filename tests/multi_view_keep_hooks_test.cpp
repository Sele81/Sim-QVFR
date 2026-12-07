// SQVFR_MVS_KEEP_DEVICE_HOOKS (engine/multi_view_shaders.h mvr_probe_keep_device_hooks), on a WARP device: with the
// option on, D3D11 device creation stays hooked past the first session; a device the game's own code makes after it
// (here the test's exe, in its own folder) is hooked from its creation, so its first shaders carry their twins; a
// device "the runtime" makes after it (its creator given as d3d11.dll, a module outside the game's folder) is left
// alone, its vtable d3d11's own; a device hooked only at a later session's start is logged as hooked late. The default
// (the option off: the hooks removed at the first session) is lmu_mvr_probe_test's and multi_view_slots_test's.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "engine/multi_view_shaders.h"
#include "log.h"
#include "mod_api/host_services.h"
#include "mod_api/mod_api.h"
#include "test_util.h"

using Microsoft::WRL::ComPtr;
namespace mvs = simqvfr::mvs;

namespace {

std::vector<uint8_t> compile(const char* source, const char* profile) {
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(source, std::strlen(source), "test", nullptr, nullptr, "main", profile, 0, 0, &code, &errors)))
        return {};
    const auto* p = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {p, p + code->GetBufferSize()};
}

ComPtr<ID3D11Device> warp() {
    ComPtr<ID3D11Device> d;
    D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, nullptr);
    return d;
}

void** vtable_of(ID3D11Device* d) { return d ? *reinterpret_cast<void***>(d) : nullptr; }

// A vertex shader made on `d` carries the instanced twin (WARP: instancing's) the service attaches at creation.
bool twinned(ID3D11Device* d, const std::vector<uint8_t>& code) {
    ComPtr<ID3D11VertexShader> vs;
    if (!d || FAILED(d->CreateVertexShader(code.data(), code.size(), nullptr, &vs)) || !vs)
        return false;
    IUnknown* u = nullptr;
    UINT size = sizeof(u);
    const bool has = SUCCEEDED(vs->GetPrivateData(mvs::kMvrInstancedTwinGuid, &size, &u)) && u;
    if (u)
        u->Release();
    return has;
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    const std::vector<uint8_t> code =
        compile("struct O { float4 p : SV_Position; float2 t : TEXCOORD0; };"
                "O main(float4 p : POSITION) { O o; o.p = p; o.t = p.xy; return o; }",
                "vs_4_0");
    check(!code.empty(), "a vertex shader compiled");
    void** plain = nullptr;
    {
        ComPtr<ID3D11Device> before = warp();
        plain = vtable_of(before.Get());
    }
    check(plain != nullptr, "a WARP device before the service (d3d11's own vtable)");
    // SQVFR_MVS_ADOPT_EXISTING_DEVICE off (the default): d3d11's device functions themselves are never hooked (their code
    // compared at the end: CreateTexture2D, CreateInputLayout, CreateVertexShader, CreatePixelShader, CreateTexture2D1).
    const int functionSlots[] = {5, 11, 12, 15, 54};
    uint8_t functionsBefore[5][16] = {};
    for (int i = 0; i < 5; ++i)
        std::memcpy(functionsBefore[i], plain[functionSlots[i]], 16);
    const auto* exportCode =
        reinterpret_cast<const uint8_t*>(GetProcAddress(GetModuleHandleW(L"d3d11.dll"), "D3D11CreateDevice"));
    uint8_t exportBefore[16] = {};
    if (exportCode)
        std::memcpy(exportBefore, exportCode, sizeof(exportBefore));

    // The option through the host table (as a mod sets it), before the install.
    const SqvfrHost& host = simqvfr::mod_api::host_table();
    const size_t logStart = read_text(simqvfr::log_file()).size();  // (the log goes on from earlier runs)
    const auto log_now = [&] {
        const std::string all = read_text(simqvfr::log_file());
        return all.size() > logStart ? all.substr(logStart) : std::string();
    };
    check(!mvs::mvr_probe_keeps_device_hooks(), "off by default");
    host.multi_view_shaders_option(SQVFR_MVS_KEEP_DEVICE_HOOKS, 1);
    check(mvs::mvr_probe_keeps_device_hooks(), "SQVFR_MVS_KEEP_DEVICE_HOOKS on through multi_view_shaders_option");
    check(mvs::mvr_probe_install(nullptr, true), "the service installed (twins attached)");

    // Before the first session: every device hooked, as always.
    ComPtr<ID3D11Device> first = warp();
    check(first && vtable_of(first.Get()) != plain && twinned(first.Get(), code),
          "a device made before the first session: hooked at creation, its shaders twinned");
    mvs::mvr_probe_device(first.Get());  // xrCreateSession (OpenComposite's first session)
    check(mvs::mvr_probe_device_creation_hooked() && exportCode &&
              std::memcmp(exportBefore, exportCode, sizeof(exportBefore)) != 0,
          "with the option: device creation still hooked after the first session");

    // The game's own device, made after it (the creator: this exe, in the game's folder).
    std::string why;
    check(mvs::mvr_probe_creator_is_game(GetModuleHandleW(nullptr), &why), ("the exe is the game's own: " + why).c_str());
    ComPtr<ID3D11Device> game = warp();
    check(game && vtable_of(game.Get()) != plain && twinned(game.Get(), code),
          "a device the game makes after the first session: hooked from its creation, its first shader twinned");
    mvs::mvr_probe_device(game.Get());  // the session it renders with
    const std::string log1 = log_now();
    check(log1.find("hooked late at xrCreateSession") == std::string::npos &&
              log1.find("at D3D11CreateDevice, after the first session") != std::string::npos,
          "its session: not hooked late (seen from its creation), the log says where it was hooked");

    // The runtime's device after the first session: left alone.
    check(!mvs::mvr_probe_creator_is_game(GetModuleHandleW(L"d3d11.dll"), &why) && !why.empty() &&
              !mvs::mvr_probe_creator_is_game(nullptr, &why),
          "d3d11.dll (outside the game's folder) and no module: not the game's");
    mvs::mvr_probe_test_creator(true, GetModuleHandleW(L"d3d11.dll"));
    ComPtr<ID3D11Device> runtime = warp();
    mvs::mvr_probe_test_creator(false, nullptr);
    check(runtime && vtable_of(runtime.Get()) == plain && !twinned(runtime.Get(), code),
          "a device the runtime makes after the first session: not hooked (d3d11's own vtable, no twins)");
    check(log_now().find("not hooked (only the game's own devices are") != std::string::npos,
          "the log says whose device was left alone");

    // Through D3D11CreateDeviceAndSwapChain (as Assetto Corsa makes its device). Where d3d11.dll makes that device with its
    // own D3D11CreateDevice export inside (not on this machine, 2026-12-06: no nesting seen with WARP or the GPU, with or
    // without a swap chain), the outer call's caller decides; either way the game's (this exe) is hooked and the
    // runtime's isn't.
    {
        const size_t before = log_now().size();
        const uint64_t nestedBefore = mvs::mvr_probe_nested_creations();
        ComPtr<ID3D11Device> chained;
        check(SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                                      D3D11_SDK_VERSION, nullptr, nullptr, &chained, nullptr, nullptr)) &&
                  chained && vtable_of(chained.Get()) != plain && twinned(chained.Get(), code),
              "a device the game makes through D3D11CreateDeviceAndSwapChain after the first session: hooked from its "
              "creation (the outer call's caller decides), its first shader twinned");
        const bool nested = mvs::mvr_probe_nested_creations() > nestedBefore;
        std::printf("note: D3D11CreateDeviceAndSwapChain %s D3D11CreateDevice through its export on this system\n",
                    nested ? "calls" : "doesn't call");
        const std::string since = log_now().substr(before);
        check(since.find("not hooked (only the game's own devices are") == std::string::npos &&
                  since.find("at D3D11CreateDeviceAndSwapChain, after the first session") != std::string::npos &&
                  (!nested || mvs::mvr_probe_nested_creations() == nestedBefore + 1),
              "the nested creation left to the outer call: nothing refused, hooked at D3D11CreateDeviceAndSwapChain");
        // A creation whose caller is d3d11.dll itself with no outer detour of ours (session-20261206-193441: "a D3D11
        // device made after the first session by C:\WINDOWS\SYSTEM32\d3d11.dll"): judged by the first return address
        // on the stack outside D3D11 and the core, here this test's own code (the game's exe).
        const void* insideD3d11 =
            reinterpret_cast<const void*>(GetProcAddress(GetModuleHandleW(L"d3d11.dll"), "D3D11CreateDevice"));
        HMODULE judged = static_cast<HMODULE>(mvs::mvr_probe_test_judge(insideD3d11));
        check(insideD3d11 && judged == GetModuleHandleW(nullptr),
              "a creation called from inside d3d11.dll: judged by the stack's first caller outside D3D11 (the exe)");
        const void* inExe = reinterpret_cast<const void*>(&warp);
        check(mvs::mvr_probe_test_judge(inExe) == GetModuleHandleW(nullptr), "a caller outside D3D11: judged as it is");
        mvs::mvr_probe_test_creator(true, GetModuleHandleW(L"d3d11.dll"));
        ComPtr<ID3D11Device> runtimeChained;
        D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, nullptr,
                                      nullptr, &runtimeChained, nullptr, nullptr);
        mvs::mvr_probe_test_creator(false, nullptr);
        check(runtimeChained && vtable_of(runtimeChained.Get()) == plain && !twinned(runtimeChained.Get(), code),
              "a device the runtime makes through D3D11CreateDeviceAndSwapChain after the first session: not hooked");
    }

    // A session on that device after all: hooked late, and said so each time (the old line said "seen from its
    // creation" at the second time).
    mvs::mvr_probe_device(runtime.Get());
    mvs::mvr_probe_device(runtime.Get());
    const std::string log2 = log_now();
    check(log2.find("at xrCreateSession: shaders created before it aren't seen") != std::string::npos &&
              log2.find("hooked late at xrCreateSession: shaders made before aren't seen") != std::string::npos &&
              twinned(runtime.Get(), code),
          "a session's device hooked only at its session: logged as hooked late, its later shaders twinned");
    bool functionsUntouched = !mvs::mvr_probe_adopts_existing() && !mvs::mvr_probe_device_functions_hooked() &&
                              mvs::mvr_probe_adopted_devices() == 0;
    for (int i = 0; i < 5; ++i)
        functionsUntouched = functionsUntouched && std::memcmp(functionsBefore[i], plain[functionSlots[i]], 16) == 0;
    check(functionsUntouched && log_now().find("SQVFR_MVS_ADOPT_EXISTING_DEVICE") == std::string::npos,
          "SQVFR_MVS_ADOPT_EXISTING_DEVICE off: d3d11's device functions unhooked (their code as before), nothing adopted");
    return test_result();
}
