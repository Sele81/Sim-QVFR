// SQVFR_MVS_ADOPT_EXISTING_DEVICE (engine/multi_view_shaders.h mvr_probe_adopt_existing), on WARP devices: devices made
// BEFORE the service installs (as Assetto Corsa's is, before the layer loads) are adopted at the first CreateVertexShader
// or CreateTexture2D the game's own code makes on them (here the test's exe), and from then on served as a device hooked
// at its creation: shaders twinned, an eye-size multisampled texture widened by the armed rule. A device used by "the
// runtime" (its calls judged as d3d11.dll's, outside the game's folder) is never adopted and its calls are untouched; a
// device hooked at its creation is served once per call (no second twin, no second widening); a call that reaches the
// function past a copy is served once; xrCreateSession on an adopted device says so and hooks nothing again; many threads
// at once. The option off is multi_view_keep_hooks_test's (d3d11's functions untouched). SQVFR_MVS_MARK_SEEN: off, no
// shader carries kMultiViewShaderSeen; on, every vertex and pixel shader the service examines does (on an adopted
// device), never one made before its device was adopted, never a twin.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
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

std::vector<uint8_t> compile(const char* source, const char* profile) {
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(source, std::strlen(source), "test", nullptr, nullptr, "main", profile, 0, 0, &code, &errors)))
        return {};
    const auto* p = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {p, p + code->GetBufferSize()};
}

// A vertex shader whose bytecode differs by `k` (a constant in it): a distinct shader for the service.
std::vector<uint8_t> vertex_shader(int k) {
    char source[256];
    std::snprintf(source, sizeof(source),
                  "struct O { float4 p : SV_Position; float2 t : TEXCOORD0; };"
                  "O main(float4 p : POSITION) { O o; o.p = p * %d.0; o.t = p.xy; return o; }",
                  k + 1);
    return compile(source, "vs_4_0");
}

ComPtr<ID3D11Device> warp() {
    ComPtr<ID3D11Device> d;
    D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, nullptr);
    return d;
}

void** vtable_of(ID3D11Device* d) { return d ? *reinterpret_cast<void***>(d) : nullptr; }

ComPtr<IUnknown> twin_of(ID3D11DeviceChild* shader) {
    IUnknown* u = nullptr;
    UINT size = sizeof(u);
    ComPtr<IUnknown> out;
    if (shader && SUCCEEDED(shader->GetPrivateData(mvs::kMvrInstancedTwinGuid, &size, &u)) && u)
        out.Attach(u);
    return out;
}

bool seen_mark(ID3D11DeviceChild* shader) {
    UINT value = 0, size = sizeof(value);
    return shader && SUCCEEDED(shader->GetPrivateData(sqvfr::kMultiViewShaderSeen, &size, &value)) && size == sizeof(value) &&
           value == 1;
}

ComPtr<ID3D11VertexShader> make_vs(ID3D11Device* d, const std::vector<uint8_t>& code) {
    ComPtr<ID3D11VertexShader> vs;
    if (d)
        d->CreateVertexShader(code.data(), code.size(), nullptr, &vs);
    return vs;
}

ComPtr<ID3D11Texture2D> make_ms(ID3D11Device* d, UINT w, UINT h) {
    D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {4, 0}, D3D11_USAGE_DEFAULT,
                               D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ComPtr<ID3D11Texture2D> t;
    if (d)
        d->CreateTexture2D(&td, nullptr, &t);
    return t;
}

UINT width_of(ID3D11Texture2D* t) {
    D3D11_TEXTURE2D_DESC d = {};
    if (t)
        t->GetDesc(&d);
    return d.Width;
}

size_t count_of(const std::string& text, const std::string& what) {
    size_t n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
        ++n;
    return n;
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    // The game's devices, made before the service installs (Assetto Corsa's, before the layer loads), and the runtime's.
    ComPtr<ID3D11Device> gameA = warp(), gameB = warp(), gameC = warp(), runtime = warp();
    void** const plain = vtable_of(gameA.Get());
    check(gameA && gameB && gameC && runtime && plain, "four WARP devices made before the service");
    const std::vector<uint8_t> code0 = vertex_shader(0);
    check(!code0.empty(), "a vertex shader compiled");
    // Game B's shaders made before the service exists (Assetto Corsa's start-up shaders, before the layer loads).
    const std::vector<uint8_t> psCode = compile("float4 main(float4 p : SV_Position) : SV_Target { return p * 0.5; }",
                                                "ps_4_0");
    ComPtr<ID3D11VertexShader> bEarlyVs = make_vs(gameB.Get(), vertex_shader(60));
    ComPtr<ID3D11PixelShader> bEarlyPs;
    gameB->CreatePixelShader(psCode.data(), psCode.size(), nullptr, &bEarlyPs);
    check(bEarlyVs && bEarlyPs, "game B's shaders made before the service");

    const SqvfrHost& host = simqvfr::mod_api::host_table();
    const size_t logStart = read_text(simqvfr::log_file()).size();
    const auto log_now = [&] {
        const std::string all = read_text(simqvfr::log_file());
        return all.size() > logStart ? all.substr(logStart) : std::string();
    };
    check(!mvs::mvr_probe_adopts_existing(), "off by default");
    void* const vsFunction = plain[12];
    uint8_t vsCode[16];
    std::memcpy(vsCode, vsFunction, sizeof(vsCode));
    host.multi_view_shaders_option(SQVFR_MVS_KEEP_DEVICE_HOOKS, 1);
    host.multi_view_shaders_option(SQVFR_MVS_ADOPT_EXISTING_DEVICE, 1);
    check(mvs::mvr_probe_adopts_existing(), "SQVFR_MVS_ADOPT_EXISTING_DEVICE on through multi_view_shaders_option");
    check(mvs::mvr_probe_install(nullptr, true), "the service installed (twins attached)");
    check(mvs::mvr_probe_device_functions_hooked() && mvs::mvr_probe_device_function(1) == vsFunction &&
              std::memcmp(vsCode, vsFunction, sizeof(vsCode)) != 0 && mvs::mvr_probe_device_function(4) == plain[54],
          "d3d11's device functions hooked (read from the throwaway device: the same functions as the game's devices')");
    check(log_now().find("SQVFR_MVS_ADOPT_EXISTING_DEVICE: ") != std::string::npos &&
              log_now().find("hooked (d3d11's own functions, from the file's entries and a throwaway ") != std::string::npos &&
              log_now().find("0 of its entries overwritten in place") != std::string::npos,
          "the log says what was hooked and from what");
    check(mvs::mvr_probe_hooked_devices() == 0, "the throwaway device: not hooked, not adopted (made before the hooks)");
    host.multi_view_shaders_option(SQVFR_MVS_ADOPT_EXISTING_DEVICE, 0);
    check(mvs::mvr_probe_adopts_existing() && log_now().find("after multi_view_shaders_install: ignored") != std::string::npos,
          "the option changed after the install: ignored, said");

    // The rule (the eye size, multisampled), armed as the mod arms it at views_offered.
    const UINT W = 128, H = 96, extra = 64;
    SqvfrTextureWidenRule rule = {sizeof(SqvfrTextureWidenRule), 2, W, H,
                                  D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL, extra, 0, 1};
    check(sqvfr::texture_widen(&host, &rule), "the widening rule armed");

    // The runtime's device (its calls judged as d3d11.dll's: outside the game's folder): never adopted, untouched.
    const mvs::MvrProbeStats s0 = mvs::mvr_probe_stats();
    mvs::mvr_probe_test_creator(true, GetModuleHandleW(L"d3d11.dll"));
    ComPtr<ID3D11VertexShader> runtimeVs = make_vs(runtime.Get(), code0);
    ComPtr<ID3D11Texture2D> runtimeMs = make_ms(runtime.Get(), W, H);
    mvs::mvr_probe_test_creator(false, nullptr);
    SqvfrTextureWidened info = {sizeof(SqvfrTextureWidened)};
    check(runtimeVs && !twin_of(runtimeVs.Get()) && runtimeMs && !host.texture_widened(runtimeMs.Get(), &info) &&
              vtable_of(runtime.Get()) == plain && mvs::mvr_probe_stats().created == s0.created &&
              mvs::mvr_probe_hooked_devices() == 0,
          "the runtime's device: not adopted (d3d11's own vtable), its shader untwinned, its texture as asked");
    check(log_now().find("on a device not hooked: not adopted (a module outside the game's folder") != std::string::npos,
          "the log says whose calls didn't adopt");

    // Game A: adopted at its first CreateVertexShader by the game's code (this exe).
    ComPtr<ID3D11VertexShader> a0 = make_vs(gameA.Get(), code0);
    std::string log1 = log_now();
    check(a0 && twin_of(a0.Get()) && vtable_of(gameA.Get()) != plain && mvs::mvr_probe_adopted_devices() == 1 &&
              mvs::mvr_probe_stats().created == s0.created + 1,
          "game A adopted at its first CreateVertexShader: on a copy, that shader twinned, examined once");
    check(!seen_mark(a0.Get()) && host.multi_view_shaders_count(SQVFR_MVS_COUNT_SHADERS_MARKED_SEEN) == 0,
          "SQVFR_MVS_MARK_SEEN off (the default): no seen mark on a shader the service examined, none counted");
    check(log1.find("adopted the game's existing D3D11 device at its first CreateVertexShader by ") != std::string::npos &&
              log1.find("(made before the layer loaded: shaders and textures made before this aren't seen") !=
                  std::string::npos,
          "the adoption logged once with its call and module");
    // The twin is the creation-hooked path's own: the same conversion of the same bytes (one twin per distinct shader).
    std::string why;
    check(!mvs::mvr_twin_code(code0.data(), code0.size(), mvs::MvrTwinKind::instanced, &why).empty(),
          "its instanced twin's bytes: the service's conversion");
    ComPtr<ID3D11Texture2D> aMs = make_ms(gameA.Get(), W, H);
    info = {sizeof(SqvfrTextureWidened)};
    check(aMs && host.texture_widened(aMs.Get(), &info) && info.width == W + extra && info.askedWidth == W &&
              width_of(aMs.Get()) == W,
          "game A's eye-size multisampled texture widened once (asked 128, made 192), GetDesc answering the asked size");

    // Game B: adopted at its first CreateTexture2D, which the rule widens.
    ComPtr<ID3D11Texture2D> bMs = make_ms(gameB.Get(), W, H);
    info = {sizeof(SqvfrTextureWidened)};
    check(bMs && host.texture_widened(bMs.Get(), &info) && info.width == W + extra && vtable_of(gameB.Get()) != plain &&
              mvs::mvr_probe_adopted_devices() == 2 &&
              log_now().find("adopted the game's existing D3D11 device at its first CreateTexture2D by ") != std::string::npos,
          "game B adopted at its first CreateTexture2D, that texture widened");
    host.multi_view_shaders_option(SQVFR_MVS_MARK_SEEN, 1);
    ComPtr<ID3D11VertexShader> b0 = make_vs(gameB.Get(), vertex_shader(1));
    check(b0 && twin_of(b0.Get()), "game B's later shader twinned");
    ComPtr<ID3D11PixelShader> bPs;
    gameB->CreatePixelShader(psCode.data(), psCode.size(), nullptr, &bPs);
    {
        ComPtr<IUnknown> twin = twin_of(b0.Get());
        ComPtr<ID3D11DeviceChild> twinChild;
        if (twin)
            twin.As(&twinChild);
        check(seen_mark(b0.Get()) && seen_mark(bPs.Get()) && twinChild && !seen_mark(twinChild.Get()) &&
                  host.multi_view_shaders_count(SQVFR_MVS_COUNT_SHADERS_MARKED_SEEN) == 2,
              "SQVFR_MVS_MARK_SEEN on: game B's vertex and pixel shaders made since carry the seen mark (2 counted), the "
              "twin doesn't");
        check(!seen_mark(bEarlyVs.Get()) && !seen_mark(bEarlyPs.Get()),
              "game B's shaders made before its adoption carry no seen mark (the service never saw them made)");
    }
    // Beside the seen mark, each shader's identity (sqvfr::kMultiViewShaderIdentity): the hash the log names it by and
    // its bytecode's facts. And SQVFR_MVS_DUMP_SHADERS: off (the default), nothing written; on, each shader examined
    // written once to the captures folder's shaders\, byte for byte. The shaders carry a stamp of this run (distinct
    // files from any other test's).
    {
        const unsigned stamp = (GetTickCount() ^ (GetCurrentProcessId() << 12)) & 0xffffff;
        char source[512];
        const auto stamped = [&](const char* body, const char* profile, unsigned k) {
            std::snprintf(source, sizeof(source), body, static_cast<double>(stamp * 4 + k));
            return compile(source, profile);
        };
        const char* psBody = "Texture2DMS<float> t : register(t3);"
                             "float4 main(float4 p : SV_Position) : SV_Target { uint w, h, s; t.GetDimensions(w, h, s);"
                             " return t.Load(int2(p.xy), 0, int2(1, 0)) * w + %.1f; }";
        const char* vsBody = "Texture2DMS<float> t : register(t0);"
                             "float4 main(uint id : SV_VertexID) : SV_Position { uint w, h, s; t.GetDimensions(w, h, s);"
                             " return float4(w * %.1f, h, id, 1); }";
        const std::vector<uint8_t> psOff = stamped(psBody, "ps_5_0", 0), psOn = stamped(psBody, "ps_5_0", 1),
                                   vsOn = stamped(vsBody, "vs_5_0", 2);
        const auto identity_of = [](ID3D11DeviceChild* s, sqvfr::MultiViewShaderIdentity& id) {
            UINT size = sizeof(id);
            return s && SUCCEEDED(s->GetPrivateData(sqvfr::kMultiViewShaderIdentity, &size, &id)) &&
                   size == sizeof(id) && id.size == sizeof(id);
        };
        const auto hash_of = [](const std::vector<uint8_t>& code) {
            uint64_t h = 0;
            if (code.size() >= 12)
                std::memcpy(&h, code.data() + 4, 8);
            return h;
        };
        const auto file_of = [](const char* stage, uint64_t hash) {
            char name[17];
            sqvfr::multi_view_shader_name(hash, name);
            return simqvfr::captures_directory() + L"\\shaders\\" + std::wstring(stage, stage + 2) + L"-" +
                   std::wstring(name, name + 16) + L".dxbc";
        };
        check(!psOff.empty() && !psOn.empty() && !vsOn.empty(), "stamped shaders compiled");
        ComPtr<ID3D11PixelShader> off;
        gameB->CreatePixelShader(psOff.data(), psOff.size(), nullptr, &off);
        sqvfr::MultiViewShaderIdentity id;
        const uint32_t psFacts = sqvfr::kMultiViewFactExamined | sqvfr::kMultiViewFactResinfo |
                                 sqvfr::kMultiViewFactResinfoMs | sqvfr::kMultiViewFactLoadMs |
                                 sqvfr::kMultiViewFactLoadOffset | sqvfr::kMultiViewFactPosition;
        char what[256];
        const bool offId = identity_of(off.Get(), id);
        std::snprintf(what, sizeof(what), "a pixel shader's identity: its hash (the log's name), facts 0x%x (resinfo on a "
                                          "Texture2DMS, ld2dms with an offset, SV_Position; not a vertex shader)",
                      id.facts);
        check(offId && id.hash == hash_of(psOff) && (id.facts & psFacts) == psFacts &&
                  !(id.facts & (sqvfr::kMultiViewFactVertex | sqvfr::kMultiViewFactSample)),
              what);
        check(GetFileAttributesW(file_of("ps", id.hash).c_str()) == INVALID_FILE_ATTRIBUTES &&
                  host.multi_view_shaders_count(SQVFR_MVS_COUNT_SHADERS_DUMPED) == 0,
              "SQVFR_MVS_DUMP_SHADERS off (the default): no bytecode written");
        host.multi_view_shaders_option(SQVFR_MVS_DUMP_SHADERS, 1);
        ComPtr<ID3D11PixelShader> on;
        gameB->CreatePixelShader(psOn.data(), psOn.size(), nullptr, &on);
        ComPtr<ID3D11VertexShader> vs = make_vs(gameB.Get(), vsOn);
        ComPtr<ID3D11PixelShader> again;
        gameB->CreatePixelShader(psOn.data(), psOn.size(), nullptr, &again);  // the same bytecode: one file
        host.multi_view_shaders_option(SQVFR_MVS_DUMP_SHADERS, 0);
        sqvfr::MultiViewShaderIdentity vid;
        std::snprintf(what, sizeof(what), "a vertex shader's identity: facts 0x%x (a vertex shader, resinfo on a "
                                          "Texture2DMS)",
                      identity_of(vs.Get(), vid) ? vid.facts : 0u);
        check(identity_of(vs.Get(), vid) && vid.hash == hash_of(vsOn) &&
                  (vid.facts & (sqvfr::kMultiViewFactVertex | sqvfr::kMultiViewFactResinfoMs)) ==
                      (sqvfr::kMultiViewFactVertex | sqvfr::kMultiViewFactResinfoMs),
              what);
        const std::wstring psFile = file_of("ps", hash_of(psOn)), vsFile = file_of("vs", hash_of(vsOn));
        const auto bytes_of = [](const std::wstring& path) {
            std::vector<uint8_t> b;
            FILE* f = nullptr;
            if (_wfopen_s(&f, path.c_str(), L"rb") == 0 && f) {
                uint8_t buffer[4096];
                for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), f)) > 0;)
                    b.insert(b.end(), buffer, buffer + n);
                std::fclose(f);
            }
            return b;
        };
        check(bytes_of(psFile) == psOn && bytes_of(vsFile) == vsOn &&
                  host.multi_view_shaders_count(SQVFR_MVS_COUNT_SHADERS_DUMPED) == 2,
              "SQVFR_MVS_DUMP_SHADERS on: each shader examined written once (2 files, the same bytecode twice: one), "
              "identical to its creation bytes, named vs-/ps-<the log's hash>.dxbc");
        DeleteFileW(psFile.c_str());
        DeleteFileW(vsFile.c_str());
    }

    // A device hooked at its creation (made now): one service per call, through its copy (the function hooks pass on).
    ComPtr<ID3D11Device> hooked = warp();
    check(hooked && vtable_of(hooked.Get()) != plain && mvs::mvr_probe_adopted_devices() == 2,
          "a device made after the install: hooked at its creation, not adopted");
    const uint64_t widenedBefore = host.multi_view_shaders_count(SQVFR_MVS_COUNT_TEXTURES_WIDENED);
    const uint64_t createdBefore = mvs::mvr_probe_stats().created;
    ComPtr<ID3D11VertexShader> h0 = make_vs(hooked.Get(), vertex_shader(2));
    ComPtr<ID3D11Texture2D> hMs = make_ms(hooked.Get(), W, H);
    info = {sizeof(SqvfrTextureWidened)};
    check(h0 && twin_of(h0.Get()) && mvs::mvr_probe_stats().created == createdBefore + 1 && hMs &&
              host.texture_widened(hMs.Get(), &info) && info.width == W + extra &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_TEXTURES_WIDENED) == widenedBefore + 1,
          "a device hooked at its creation: its shader examined once, its texture widened once (192, not 256)");

    // A call on adopted game A that reaches d3d11's function past the copy (a thread that read the vtable before it went
    // in): served once, as through the copy.
    {
        using Fn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11VertexShader**);
        const uint64_t before = mvs::mvr_probe_stats().created;
        const std::vector<uint8_t> code3 = vertex_shader(3);
        ComPtr<ID3D11VertexShader> past;
        reinterpret_cast<Fn>(plain[12])(gameA.Get(), code3.data(), code3.size(), nullptr, &past);
        check(past && twin_of(past.Get()) && mvs::mvr_probe_stats().created == before + 1 &&
                  mvs::mvr_probe_adopted_devices() == 2,
              "a call on game A past its copy: served once (twinned, examined once), nothing adopted again");
    }

    // Many threads on adopted game A at once, and many threads' first calls on game C at once.
    {
        const uint64_t before = mvs::mvr_probe_stats().created;
        std::atomic<int> twinned{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; ++t)
            threads.emplace_back([&, t] {
                for (int i = 0; i < 25; ++i) {
                    ComPtr<ID3D11VertexShader> vs = make_vs(gameA.Get(), vertex_shader(10 + (t * 25 + i) % 20));
                    twinned += vs && twin_of(vs.Get()) ? 1 : 0;
                }
            });
        for (std::thread& t : threads)
            t.join();
        check(twinned == 200 && mvs::mvr_probe_stats().created == before + 200,
              "8 threads x 25 shaders on game A at once: each twinned, each examined once");
        const size_t adoptionsBefore = count_of(log_now(), "adopted the game's existing D3D11 device");
        const uint64_t createdC = mvs::mvr_probe_stats().created;
        threads.clear();
        std::atomic<int> cTwinned{0};
        for (int t = 0; t < 8; ++t)
            threads.emplace_back([&, t] {
                ComPtr<ID3D11VertexShader> vs = make_vs(gameC.Get(), vertex_shader(40 + t));
                cTwinned += vs && twin_of(vs.Get()) ? 1 : 0;
            });
        for (std::thread& t : threads)
            t.join();
        check(cTwinned == 8 && mvs::mvr_probe_stats().created == createdC + 8 && mvs::mvr_probe_adopted_devices() == 3 &&
                  count_of(log_now(), "adopted the game's existing D3D11 device") == adoptionsBefore + 1,
              "8 threads' first calls on game C at once: adopted once, every shader twinned and examined once");
    }

    // The runtime's device again, after all that: still untouched.
    mvs::mvr_probe_test_creator(true, GetModuleHandleW(L"d3d11.dll"));
    ComPtr<ID3D11VertexShader> runtimeVs2 = make_vs(runtime.Get(), vertex_shader(5));
    mvs::mvr_probe_test_creator(false, nullptr);
    check(runtimeVs2 && !twin_of(runtimeVs2.Get()) && vtable_of(runtime.Get()) == plain,
          "the runtime's device: still not adopted");

    // xrCreateSession on adopted game A: known, not hooked again, the log says when it was adopted and what was seen.
    const int hookedBefore = mvs::mvr_probe_hooked_devices();
    const size_t before = log_now().size();
    mvs::mvr_probe_device(gameA.Get());
    const std::string session = log_now().substr(before);
    check(mvs::mvr_probe_hooked_devices() == hookedBefore &&
              session.find("the session's device was adopted at ") != std::string::npos &&
              session.find("shaders (") != std::string::npos && session.find("textures seen since") != std::string::npos &&
              session.find("made on it before its adoption isn't known") != std::string::npos &&
              session.find("hooked late at xrCreateSession") == std::string::npos &&
              session.find("at xrCreateSession: shaders created before it aren't seen") == std::string::npos,
          "the session on game A: logged as adopted (when, what seen since), not hooked again");
    check(host.multi_view_shaders_count(SQVFR_MVS_COUNT_SESSION_DEVICE) == SQVFR_MVS_DEVICE_ADOPTED &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_SESSION_DEVICE_QPC) != 0 &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_SESSION_VERTEX_SHADERS) == 202 &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_SESSION_TEXTURES) == 1 &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_FIRST_WIDEN_MATCH_QPC) != 0,
          "the session's device through the host table: adopted, when, 202 vertex shaders and 1 texture seen since");
    // A session on the runtime's device (never adopted): hooked late, the log says why it wasn't adopted.
    mvs::mvr_probe_device(runtime.Get());
    check(log_now().find("the session's device wasn't adopted: no call by the game's own code on it") != std::string::npos &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_SESSION_DEVICE) == SQVFR_MVS_DEVICE_HOOKED_LATE,
          "a session on a device never adopted: hooked late, the log says why");
    mvs::mvr_probe_device(hooked.Get());
    check(host.multi_view_shaders_count(SQVFR_MVS_COUNT_SESSION_DEVICE) == SQVFR_MVS_DEVICE_HOOKED_AT_CREATION,
          "a session on the device hooked at its creation: said so");
    return test_result();
}
