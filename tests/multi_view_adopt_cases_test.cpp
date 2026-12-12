// SQVFR_MVS_ADOPT_EXISTING_DEVICE in a process where something else got to D3D11 first (WARP):
// - another hooker overwrote d3d11's own device vtable entry in place (CreateVertexShader, before the service installs):
//   the install reads d3d11's own function from d3d11.dll's file and hooks it, logs the overwritten entry; the game's
//   device is adopted, the other hooker's code still runs on every call, and each call is served once;
// - a wrapper device (another tool's object forwarding to a real device): the real device behind it is adopted when the
//   wrapper's code is the game's (and not when it isn't); a session on the wrapper hooks the wrapper late, and a call
//   through both copies is served once (widened once).
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "engine/multi_view_shaders.h"
#include "log.h"
#include "mod_api/host_services.h"
#include "mod_api/mod.hpp"
#include "mod_api/mod_api.h"
#include "test_util.h"

using Microsoft::WRL::ComPtr;
namespace mvs = simqvfr::mvs;

namespace {

using VsFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11VertexShader**);
using TexFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*, const D3D11_SUBRESOURCE_DATA*,
                                          ID3D11Texture2D**);

// "Another hooker": its thunk written into d3d11's own vtable entry, counting the calls, then d3d11's function.
VsFn hookerOriginal = nullptr;
std::atomic<int> hookerCalls{0};
HRESULT STDMETHODCALLTYPE hooker_thunk(ID3D11Device* d, const void* code, SIZE_T size, ID3D11ClassLinkage* l,
                                       ID3D11VertexShader** out) {
    ++hookerCalls;
    return hookerOriginal(d, code, size, l, out);
}

bool write_entry(void** slot, void* value) {
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old))
        return false;
    *slot = value;
    VirtualProtect(slot, sizeof(void*), old, &old);
    return true;
}

// "Another tool's" wrapper device: its own vtable (every entry a function of the test's; the creations forward to the
// device it wraps). Only what the test calls is real.
struct Wrapper {
    void* const* vtable;
    ID3D11Device* inner;
};
HRESULT STDMETHODCALLTYPE w_query(Wrapper*, REFIID, void** out) {
    if (out)
        *out = nullptr;
    return E_NOINTERFACE;
}
ULONG STDMETHODCALLTYPE w_ref(Wrapper*) { return 1; }
HRESULT STDMETHODCALLTYPE w_other(Wrapper*) { return E_NOTIMPL; }
HRESULT STDMETHODCALLTYPE w_texture(Wrapper* w, const D3D11_TEXTURE2D_DESC* d, const D3D11_SUBRESOURCE_DATA* i,
                                    ID3D11Texture2D** o) {
    return w->inner->CreateTexture2D(d, i, o);
}
HRESULT STDMETHODCALLTYPE w_vertex(Wrapper* w, const void* c, SIZE_T s, ID3D11ClassLinkage* l, ID3D11VertexShader** o) {
    return w->inner->CreateVertexShader(c, s, l, o);
}
struct WrapperClass {
    void* storage[201] = {};  // [0] the "RTTI locator", then 200 entries
    WrapperClass() {
        for (int i = 1; i < 201; ++i)
            storage[i] = reinterpret_cast<void*>(&w_other);
        storage[1 + 0] = reinterpret_cast<void*>(&w_query);
        storage[1 + 1] = reinterpret_cast<void*>(&w_ref);
        storage[1 + 2] = reinterpret_cast<void*>(&w_ref);
        storage[1 + 5] = reinterpret_cast<void*>(&w_texture);
        storage[1 + 12] = reinterpret_cast<void*>(&w_vertex);
    }
    void* const* vtable() const { return storage + 1; }
};

std::vector<uint8_t> vertex_shader(int k) {
    char source[256];
    std::snprintf(source, sizeof(source),
                  "struct O { float4 p : SV_Position; }; O main(float4 p : POSITION) { O o; o.p = p * %d.0; return o; }",
                  k + 1);
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(source, std::strlen(source), "test", nullptr, nullptr, "main", "vs_4_0", 0, 0, &code, &errors)))
        return {};
    const auto* p = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {p, p + code->GetBufferSize()};
}

ComPtr<ID3D11Device> warp() {
    ComPtr<ID3D11Device> d;
    D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, nullptr);
    return d;
}

bool twinned(ID3D11DeviceChild* shader) {
    IUnknown* u = nullptr;
    UINT size = sizeof(u);
    const bool has = shader && SUCCEEDED(shader->GetPrivateData(mvs::kMvrInstancedTwinGuid, &size, &u)) && u;
    if (u)
        u->Release();
    return has;
}

D3D11_TEXTURE2D_DESC ms_desc(UINT w, UINT h) {
    return {w, h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {4, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    ComPtr<ID3D11Device> game = warp(), inner = warp(), inner2 = warp();
    check(game && inner && inner2, "three WARP devices made before the service");
    void** const vt = *reinterpret_cast<void***>(game.Get());
    void* const realVs = vt[12];
    // Another hooker overwrites d3d11's own CreateVertexShader entry in place (every d3d11 device shares the vtable).
    hookerOriginal = reinterpret_cast<VsFn>(realVs);
    check(write_entry(vt + 12, reinterpret_cast<void*>(&hooker_thunk)), "d3d11's CreateVertexShader entry overwritten");

    const SqvfrHost& host = simqvfr::mod_api::host_table();
    const size_t logStart = read_text(simqvfr::log_file()).size();
    const auto log_now = [&] {
        const std::string all = read_text(simqvfr::log_file());
        return all.size() > logStart ? all.substr(logStart) : std::string();
    };
    host.multi_view_shaders_option(SQVFR_MVS_KEEP_DEVICE_HOOKS, 1);
    host.multi_view_shaders_option(SQVFR_MVS_ADOPT_EXISTING_DEVICE, 1);
    check(mvs::mvr_probe_install(nullptr, true), "the service installed");
    const std::string installLog = log_now();
    check(mvs::mvr_probe_adoption_state() == 1 && mvs::mvr_probe_adoption_patched_entries() == 1 &&
              mvs::mvr_probe_device_function(1) == realVs && vt[12] == reinterpret_cast<void*>(&hooker_thunk) &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_ADOPTION) == 1 &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_ADOPTION_PATCHED_ENTRIES) == 1,
          "the overwritten entry: d3d11's own CreateVertexShader (from its file) hooked, the hooker's entry left as it is");
    check(installLog.find("adoption diagnostics: d3d11.dll ") != std::string::npos &&
              installLog.find("adoption diagnostics: the throwaway ") != std::string::npos &&
              installLog.find("d3d11's CreateVertexShader entry was overwritten in place (it leads to ") != std::string::npos &&
              installLog.find("sim_qvfr_tests.exe+0x") != std::string::npos &&
              installLog.find("1 of its entries overwritten in place by another hooker") != std::string::npos,
          "the install's diagnostics: d3d11.dll, the throwaway's vtable and entries, the overwritten entry and its module");

    // The game's device: adopted through the hooker's code (its caller), each call served once, the hooker still runs.
    const int callsBefore = hookerCalls;
    const uint64_t createdBefore = mvs::mvr_probe_stats().created;
    ComPtr<ID3D11VertexShader> a, b;
    const std::vector<uint8_t> c0 = vertex_shader(0), c1 = vertex_shader(1);
    game->CreateVertexShader(c0.data(), c0.size(), nullptr, &a);
    // (the hooker ran once, before the service, which went on with d3d11's own code: not through the hooker again)
    std::printf("note: hooker calls %d (before %d), created %llu (before %llu)\n", hookerCalls.load(), callsBefore,
                static_cast<unsigned long long>(mvs::mvr_probe_stats().created), static_cast<unsigned long long>(createdBefore));
    check(a && twinned(a.Get()) && mvs::mvr_probe_adopted_devices() == 1 && hookerCalls == callsBefore + 1 &&
              mvs::mvr_probe_stats().created == createdBefore + 1,
          "the game's device adopted at its first call (through the hooker's code): twinned, served once, the hooker ran");
    game->CreateVertexShader(c1.data(), c1.size(), nullptr, &b);
    // (through its copy: the service first, then the device's own entry, the hooker's, for the call and for its twin)
    check(b && twinned(b.Get()) && hookerCalls == callsBefore + 3 && mvs::mvr_probe_stats().created == createdBefore + 2 &&
              mvs::mvr_probe_adopted_devices() == 1,
          "a later call through its copy: served once, the hooker still runs (after the service)");

    // The widening rule (as Assetto Corsa's mod arms it).
    const UINT W = 96, H = 64, extra = 32;
    SqvfrTextureWidenRule rule = {sizeof(SqvfrTextureWidenRule), 2, W, H,
                                  D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL, extra, 0, 1};
    check(sqvfr::texture_widen(&host, &rule), "the widening rule armed");

    // A wrapper device whose code is the game's (this exe): the real device behind it adopted at its first call.
    static const WrapperClass wrapperClass;
    Wrapper wrapper = {wrapperClass.vtable(), inner.Get()};
    auto* wrapped = reinterpret_cast<ID3D11Device*>(&wrapper);
    const D3D11_TEXTURE2D_DESC desc = ms_desc(W, H);
    ComPtr<ID3D11Texture2D> t1;
    wrapped->CreateTexture2D(&desc, nullptr, &t1);
    SqvfrTextureWidened info = {sizeof(SqvfrTextureWidened)};
    check(t1 && host.texture_widened(t1.Get(), &info) && info.width == W + extra && mvs::mvr_probe_adopted_devices() == 2 &&
              *reinterpret_cast<void* const*>(inner.Get()) != static_cast<void*>(vt),
          "a wrapper of the game's: the device behind it adopted at its first call, the texture widened once");
    // A session on the wrapper (the runtime is handed the wrapper): hooked late; a call through both copies served once.
    const uint64_t widenedBefore = host.multi_view_shaders_count(SQVFR_MVS_COUNT_TEXTURES_WIDENED);
    mvs::mvr_probe_device(wrapped);
    check(wrapper.vtable != wrapperClass.vtable() &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_SESSION_DEVICE) == SQVFR_MVS_DEVICE_HOOKED_LATE &&
              log_now().find("adoption diagnostics: the session's device: vtable ") != std::string::npos,
          "the session on the wrapper: hooked late (on a copy of its own), its vtable and entries logged");
    ComPtr<ID3D11Texture2D> t2;
    wrapped->CreateTexture2D(&desc, nullptr, &t2);
    info = {sizeof(SqvfrTextureWidened)};
    check(t2 && host.texture_widened(t2.Get(), &info) && info.width == W + extra &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_TEXTURES_WIDENED) == widenedBefore + 1,
          "a call through the wrapper's copy and the inner device's: served once (widened once: 128, not 160)");
    const uint64_t created2 = mvs::mvr_probe_stats().created;
    ComPtr<ID3D11VertexShader> v2;
    const std::vector<uint8_t> c2 = vertex_shader(2);
    wrapped->CreateVertexShader(c2.data(), c2.size(), nullptr, &v2);
    check(v2 && twinned(v2.Get()) && mvs::mvr_probe_stats().created == created2 + 1,
          "a shader through both copies (and the hooker): examined once");

    // A wrapper whose code isn't the game's (judged as d3d11.dll's: outside the game's folder): nothing adopted.
    Wrapper other = {wrapperClass.vtable(), inner2.Get()};
    mvs::mvr_probe_test_creator(true, GetModuleHandleW(L"d3d11.dll"));
    ComPtr<ID3D11Texture2D> t3;
    reinterpret_cast<ID3D11Device*>(&other)->CreateTexture2D(&desc, nullptr, &t3);
    mvs::mvr_probe_test_creator(false, nullptr);
    info = {sizeof(SqvfrTextureWidened)};
    check(t3 && !host.texture_widened(t3.Get(), &info) && mvs::mvr_probe_adopted_devices() == 2 &&
              *reinterpret_cast<void* const*>(inner2.Get()) == static_cast<void*>(vt),
          "a wrapper of another tool's: the device behind it not adopted, its texture as asked");

    // The session on the game's device: its diagnostics and the adopted line.
    mvs::mvr_probe_device(game.Get());
    check(log_now().find("the session's device was adopted at ") != std::string::npos,
          "the session on the game's adopted device: said so");
    write_entry(vt + 12, realVs);  // the other hooker leaves
    return test_result();
}
