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

    // A session on that device after all: hooked late, and said so each time (the old line said "seen from its
    // creation" at the second time).
    mvs::mvr_probe_device(runtime.Get());
    mvs::mvr_probe_device(runtime.Get());
    const std::string log2 = log_now();
    check(log2.find("at xrCreateSession: shaders created before it aren't seen") != std::string::npos &&
              log2.find("hooked late at xrCreateSession: shaders made before aren't seen") != std::string::npos &&
              twinned(runtime.Get(), code),
          "a session's device hooked only at its session: logged as hooked late, its later shaders twinned");
    return test_result();
}
