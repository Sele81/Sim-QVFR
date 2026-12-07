// Assetto Corsa's mod (sim-qvfr-ac.dll, built with the SDK alone) on a WARP device through the core's real hooks: a
// synthetic frame of the game's shape when driving (per eye: the eye-size MSAA depth clear, a scene group, a depth-only
// pass, a full-size R11G11B10F side pass, a downsample chain, an R32F side pass, the scene again, then three times a
// mid-scene full-size R16G16B16A16F x1 copy of the scene into the post's own resolve target and the scene again: 5 groups;
// then the post: the resolve, an R32F pass, the final 8-bit target) drawn into the wider image the layer offers, and a
// shape switch to 3 groups and back. Checked: OpenComposite's session restarts (three, no double install, the multi-view
// service once); the shape from the first two frames, uncut; cut frames draw the
// scene pattern into the eye's corner at its scale (and the downsample chain's levels into their share of it), the room
// black; every 4th frame uncut, the whole image; qvfr_eye_extent following the frame in the final, and the layer's
// separate-views submit (views4_submit) taking exactly that part of each eye's image; the compare lines of the A/B
// (brightness 1 on identical content, 1.25 when the cut frames' scene is drawn at 0.8), and its pairs' line; which span is
// which eye from cbCamera; the vertex shaders' twins at slot 8 counted; the switch 5 -> 3 (late: the hard stop at the final)
// and 3 -> 5 (early: the scene back after the mid-scene copy, cut again) still drawing each eye in its corner, QVFR on.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "games/ac/game.h"
#include "layer/layer.h"
#include "log.h"
#include "mod_api/host_services.h"
#include "mod_api/mod_loader.h"
#include "mod_api/plugin_adapter.h"
#include "quad/views4_layout.h"
#include "test_util.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr char kShaders[] = R"(
cbuffer Look : register(b1) { float4 look; };  // x: brightness, y: flat colour
struct V { float4 pos : SV_Position; float2 ndc : NDC; };
V VS(uint id : SV_VertexID) {
    float2 uv = float2((id << 1) & 2, id & 2);
    V v;
    v.ndc = uv * float2(2, -2) + float2(-1, 1);
    v.pos = float4(v.ndc, 0.5, 1);
    return v;
}
float4 Scene(V v) : SV_Target {
    float2 q = v.ndc * 4.0;
    float s = 0.5 + 0.25 * sin(q.x * 1.3) * cos(q.y * 1.1) + 0.12 * sin((q.x - q.y) * 0.7);
    return float4(s * look.x, s * look.x * 0.8, s * look.x * 0.6, 1);
}
float4 Flat(V v) : SV_Target { return float4(look.y, look.y, look.y, 1); }
Texture2DMS<float4> scene : register(t0);
float4 Resolve(V v) : SV_Target {
    int2 p = int2(v.pos.xy);
    float4 c = 0;
    for (int s = 0; s < 4; ++s) c += scene.Load(p, s);
    return c / 4;
}
Texture2D<float4> resolved : register(t1);
float4 Final(V v) : SV_Target { return saturate(resolved.Load(int3(v.pos.xy, 0))); }
)";

std::vector<uint8_t> compile(const char* entry, const char* profile) {
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(kShaders, sizeof(kShaders) - 1, "ac_cut", nullptr, nullptr, entry, profile, 0, 0, &code, &errors)))
        return {};
    const auto* b = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {b, b + code->GetBufferSize()};
}

struct Game {
    ID3D11Device* d = nullptr;
    ID3D11DeviceContext* c = nullptr;
    UINT W = 0, H = 0;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> scenePs, flatPs, resolvePs, finalPs;
    ComPtr<ID3D11Buffer> look, camera;
    ComPtr<ID3D11Texture2D> scene, depth, side, r32, resolve, finalTex[2], level[3];
    ComPtr<ID3D11RenderTargetView> sceneRtv, sideRtv, r32Rtv, resolveRtv, finalRtv[2], levelRtv[3];
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11ShaderResourceView> sceneSrv, resolveSrv;

    bool target(UINT w, UINT h, DXGI_FORMAT f, UINT samples, UINT bind, ComPtr<ID3D11Texture2D>& t,
                ComPtr<ID3D11RenderTargetView>* rtv) {
        D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, f, {samples, 0}, D3D11_USAGE_DEFAULT, bind, 0, 0};
        return SUCCEEDED(d->CreateTexture2D(&td, nullptr, &t)) &&
               (!rtv || SUCCEEDED(d->CreateRenderTargetView(t.Get(), nullptr, rtv->GetAddressOf())));
    }
    bool make() {
        const auto v = compile("VS", "vs_5_0"), s = compile("Scene", "ps_5_0"), f = compile("Flat", "ps_5_0"),
                   r = compile("Resolve", "ps_5_0"), fi = compile("Final", "ps_5_0");
        if (v.empty() || s.empty() || f.empty() || r.empty() || fi.empty())
            return false;
        bool ok = SUCCEEDED(d->CreateVertexShader(v.data(), v.size(), nullptr, &vs)) &&
                  SUCCEEDED(d->CreatePixelShader(s.data(), s.size(), nullptr, &scenePs)) &&
                  SUCCEEDED(d->CreatePixelShader(f.data(), f.size(), nullptr, &flatPs)) &&
                  SUCCEEDED(d->CreatePixelShader(r.data(), r.size(), nullptr, &resolvePs)) &&
                  SUCCEEDED(d->CreatePixelShader(fi.data(), fi.size(), nullptr, &finalPs));
        D3D11_BUFFER_DESC b = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        D3D11_BUFFER_DESC cb = {320, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        ok = ok && SUCCEEDED(d->CreateBuffer(&b, nullptr, &look)) && SUCCEEDED(d->CreateBuffer(&cb, nullptr, &camera));
        const UINT rs = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ok = ok && target(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, 4, rs, scene, &sceneRtv) &&
             target(W, H, DXGI_FORMAT_R11G11B10_FLOAT, 1, rs, side, &sideRtv) &&
             target(W, H, DXGI_FORMAT_R32_FLOAT, 1, rs, r32, &r32Rtv) &&
             target(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, rs, resolve, &resolveRtv) &&
             target(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, 1, rs, finalTex[0], &finalRtv[0]) &&
             target(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, 1, rs, finalTex[1], &finalRtv[1]);
        for (int k = 0; k < 3 && ok; ++k)
            ok = target(W >> (k + 1), H >> (k + 1), DXGI_FORMAT_R8G8B8A8_UNORM, 1, rs, level[k], &levelRtv[k]);
        ok = ok && target(W, H, DXGI_FORMAT_R32_TYPELESS, 4, D3D11_BIND_DEPTH_STENCIL, depth, nullptr);
        D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
        dd.Format = DXGI_FORMAT_D32_FLOAT;
        dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
        ok = ok && SUCCEEDED(d->CreateDepthStencilView(depth.Get(), &dd, &dsv)) &&
             SUCCEEDED(d->CreateShaderResourceView(scene.Get(), nullptr, &sceneSrv)) &&
             SUCCEEDED(d->CreateShaderResourceView(resolve.Get(), nullptr, &resolveSrv));
        return ok;
    }
    void set_look(float brightness, float flat) {
        const float v[4] = {brightness, flat, 0, 0};
        c->UpdateSubresource(look.Get(), 0, nullptr, v, 0, 0);
    }
    void bind(ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* ds) { c->OMSetRenderTargets(rtv ? 1 : 0, &rtv, ds); }
    void viewport(UINT w, UINT h) {
        const D3D11_VIEWPORT v = {0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        c->RSSetViewports(1, &v);
    }
    void draw(ID3D11PixelShader* ps) {
        c->PSSetShader(ps, nullptr, 0);
        c->Draw(3, 0);
    }
    // One frame of the game's shape: two eyes of `groups` scene groups (2 or more), `brightness` the scene's.
    void frame(float brightness, int groups = 5) {
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(vs.Get(), nullptr, 0);
        ID3D11Buffer* b[] = {look.Get()};
        c->PSSetConstantBuffers(1, 1, b);
        const float black[4] = {0, 0, 0, 0};
        for (int k = 0; k < 3; ++k)
            c->ClearRenderTargetView(levelRtv[k].Get(), black);
        for (int eye = 0; eye < 2; ++eye) {
            float cam[80] = {};
            cam[16] = 0.62f;
            cam[18] = eye == 0 ? 0.25f : -0.25f;  // the projection's off-axis term at +72
            c->UpdateSubresource(camera.Get(), 0, nullptr, cam, 0, 0);
            ID3D11Buffer* cb[] = {camera.Get()};
            c->VSSetConstantBuffers(0, 1, cb);
            // The game's order (session-20261206-184135): the scene targets bound, then the depth cleared (the eye's
            // start), then the scene colour cleared, then the draws. Eye 1's bind comes while eye 0 is in its post.
            set_look(brightness, 1.0f);
            bind(sceneRtv.Get(), dsv.Get());
            viewport(W, H);
            c->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
            c->ClearRenderTargetView(sceneRtv.Get(), black);
            draw(scenePs.Get());
            bind(nullptr, dsv.Get());  // a depth-only pass
            draw(nullptr);
            viewport(W, H);  // the viewport set before the side pass's bind: decided again at the bind
            bind(sideRtv.Get(), nullptr);
            draw(flatPs.Get());
            for (int k = 0; k < 3; ++k) {
                bind(levelRtv[k].Get(), nullptr);
                viewport(W >> (k + 1), H >> (k + 1));
                draw(flatPs.Get());
            }
            bind(r32Rtv.Get(), nullptr);
            viewport(W, H);
            draw(flatPs.Get());
            bind(sceneRtv.Get(), dsv.Get());
            viewport(W, H);
            draw(scenePs.Get());
            ID3D11ShaderResourceView* none[2] = {};
            for (int g = 3; g <= groups; ++g) {
                // The mid-scene copy: the scene resolved into the post's own resolve target (the post's first pass's
                // signature), then the scene again.
                bind(resolveRtv.Get(), nullptr);
                viewport(W, H);
                ID3D11ShaderResourceView* m[] = {sceneSrv.Get()};
                c->PSSetShaderResources(0, 1, m);
                draw(resolvePs.Get());
                c->PSSetShaderResources(0, 2, none);
                bind(sceneRtv.Get(), dsv.Get());
                viewport(W, H);
                draw(scenePs.Get());
            }
            // The post.
            bind(resolveRtv.Get(), nullptr);
            viewport(W, H);
            ID3D11ShaderResourceView* s[] = {sceneSrv.Get()};
            c->PSSetShaderResources(0, 1, s);
            draw(resolvePs.Get());
            c->PSSetShaderResources(0, 2, none);
            bind(r32Rtv.Get(), nullptr);
            draw(flatPs.Get());
            bind(finalRtv[eye].Get(), nullptr);
            viewport(W, H);
            ID3D11ShaderResourceView* r[] = {resolveSrv.Get()};
            c->PSSetShaderResources(1, 1, r);
            draw(finalPs.Get());
            c->PSSetShaderResources(0, 2, none);
        }
        bind(sceneRtv.Get(), dsv.Get());  // the scene bound again at the frame's end, nothing drawn
        bind(nullptr, nullptr);
        // Paced as a game on a headset is: the GPU done with this frame before the next starts (WARP would otherwise
        // fall ever further behind a CPU that never waits, and no read could come back).
        D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0};
        ComPtr<ID3D11Query> done;
        if (SUCCEEDED(d->CreateQuery(&qd, &done))) {
            c->End(done.Get());
            BOOL finished = FALSE;
            for (int i = 0; i < 2000 && c->GetData(done.Get(), &finished, sizeof(finished), 0) != S_OK; ++i)
                Sleep(1);
        }
    }
    // An 8-bit texture's pixels.
    std::vector<uint8_t> read(ID3D11Texture2D* t, UINT& w, UINT& h) {
        D3D11_TEXTURE2D_DESC td = {};
        t->GetDesc(&td);
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> s;
        std::vector<uint8_t> px;
        if (FAILED(d->CreateTexture2D(&td, nullptr, &s)))
            return px;
        c->CopyResource(s.Get(), t);
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (FAILED(c->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m)))
            return px;
        w = td.Width;
        h = td.Height;
        px.resize(static_cast<size_t>(w) * h * 4);
        for (UINT y = 0; y < h; ++y)
            std::memcpy(px.data() + static_cast<size_t>(y) * w * 4, static_cast<uint8_t*>(m.pData) + y * m.RowPitch, w * 4);
        c->Unmap(s.Get(), 0);
        return px;
    }
};

uint8_t red_at(const std::vector<uint8_t>& px, UINT w, UINT x, UINT y) { return px[(static_cast<size_t>(y) * w + x) * 4]; }

std::string log_text() { return read_text(simqvfr::log_file()); }

// The compare lines' brightness ratios for a tag, in order.
std::vector<double> ratios(const std::string& log, const std::string& tag) {
    std::vector<double> out;
    const std::string key = "compare " + tag;
    for (size_t at = log.find(key); at != std::string::npos; at = log.find(key, at + 1)) {
        const size_t b = log.find("brightness ratio ", at);
        if (b != std::string::npos && b < log.find('\n', at))
            out.push_back(std::atof(log.c_str() + b + 17));
    }
    return out;
}

// What the layer's separate-views submit (views4_submit) hands the runtime for a frame of the game's two full images.
XrExtent2Di submitted[2];
XrResult XRAPI_CALL capture_end(XrSession, const XrFrameEndInfo* info) {
    for (uint32_t i = 0; i < info->layerCount; ++i)
        if (info->layers[i]->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
            const auto* p = reinterpret_cast<const XrCompositionLayerProjection*>(info->layers[i]);
            for (uint32_t v = 0; v < 2 && v < p->viewCount; ++v)
                submitted[v] = p->views[v].subImage.imageRect.extent;
        }
    return XR_SUCCESS;
}
bool submit_through_layer(simqvfr::games::GameAdapter* adapter, UINT W, UINT H) {
    using namespace simqvfr::layer;
    game = adapter;
    experiment.views4 = true;
    experiment.views4ComposeD3D11 = true;
    next.EndFrame = capture_end;
    XrCompositionLayerProjectionView pv[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                              {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    for (int e = 0; e < 2; ++e) {
        pv[e].pose.orientation.w = 1;
        pv[e].fov = {-0.9f, 0.9f, 0.9f, -0.9f};
        pv[e].subImage.swapchain = reinterpret_cast<XrSwapchain>(static_cast<uintptr_t>(0x770 + e));
        pv[e].subImage.imageRect = {{0, 0}, {static_cast<int32_t>(W), static_cast<int32_t>(H)}};
    }
    XrCompositionLayerProjection proj{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    proj.space = reinterpret_cast<XrSpace>(static_cast<uintptr_t>(1));
    proj.viewCount = 2;
    proj.views = pv;
    const XrCompositionLayerBaseHeader* layers[] = {reinterpret_cast<const XrCompositionLayerBaseHeader*>(&proj)};
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
    end.displayTime = 1;
    end.layerCount = 1;
    end.layers = layers;
    submitted[0] = submitted[1] = {};
    return XR_SUCCEEDED(views4_submit(reinterpret_cast<XrSession>(static_cast<uintptr_t>(3)), &end));
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    // The mod's settings ([mod_ac] of the launch's ini): an uncut frame every 4th, 2 pairs before its pairs' line.
    const std::wstring ini = temp_path(L"simqvfr-ac-cut-warp-test.ini");
    DeleteFileW(ini.c_str());
    WritePrivateProfileStringW(L"mod_ac", L"ac_cut_every", L"4", ini.c_str());
    WritePrivateProfileStringW(L"mod_ac", L"ac_cut_samples", L"2", ini.c_str());
    WritePrivateProfileStringW(L"mod_ac", L"ac_cut_save", L"1", ini.c_str());  // the first pair saved (a developer's switch)
    WritePrivateProfileStringW(L"mod_ac", L"ac_probe_at", L"20", ini.c_str());  // a driving frame described, mid-cut
    SetEnvironmentVariableW(L"SIM_QVFR_INI", ini.c_str());
    const size_t logStart = log_text().size();

    std::wstring path = SQVFR_AC_DLL;
    for (wchar_t& ch : path)
        if (ch == L'/')
            ch = L'\\';
    std::string why;
    auto a = simqvfr::mod_api::load_mod_dll(path, &::ac::kGame, why, "ac");
    check(a != nullptr, ("Assetto Corsa's mod loads" + (why.empty() ? std::string() : ": " + why)).c_str());
    if (!a)
        return test_result();
    check(a->has_qvfr() && a->qvfr_separate_views() && !a->qvfr_composable() && a->qvfr_compose_d3d11() &&
              a->defer_swapchain_destroy() && a->observes_d3d11() && !a->qvfr_live_resolution(),
          "its answers: QVFR on separate views, the D3D11 compositor, OpenComposite's destroys deferred, no live sizes");
    a->instance_created(ini.c_str(), L"views4");
    simqvfr::games::QvfrStart start;
    start.layout = simqvfr::views4_layout(0.5, 0.35, 0.35);
    start.layout.secondViewRoom = start.layout.secondViewBeside = true;
    start.ini = ini.c_str();
    check(a->qvfr_start(start), "QVFR started on the multi-view layout (room beside each eye)");
    const UINT W = 400, H = 320;  // the offered image: the layer's beside_scale (2.004) x the periphery
    const SqvfrHost& host = simqvfr::mod_api::host_table();
    SqvfrRect rect = {sizeof(SqvfrRect)};
    check(host.view_rect_in_image(&host, 0, W, H, &rect) == 1 && rect.left == 0 && rect.top == 0, "the eye's rect");
    const UINT rw = static_cast<UINT>(rect.width), rh = static_cast<UINT>(rect.height);
    char what[512];
    std::snprintf(what, sizeof(what), "the eye's rect %ux%u in the %ux%u image (half of it each way, less the slack)", rw,
                  rh, W, H);
    check(rw == 199 && rh == 159, what);
    a->views_offered(W, H);

    Game g;
    g.W = W;
    g.H = H;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device,
                                      nullptr, &context)),
          "a WARP device (made while the multi-view service hooks device creation)");
    if (!device)
        return test_result();
    g.d = device.Get();
    g.c = context.Get();
    check(g.make(), "the game's shaders and targets");

    // OpenComposite's start: two short sessions, then the one that runs.
    for (int s = 0; s < 2; ++s) {
        a->d3d11_session(device.Get());
        check(host.d3d11_hooks_installed() == 1, "a session: the hooks in");
        g.frame(1.0f);
        a->frame_end();
        a->session_destroyed();
        check(host.d3d11_hooks_installed() == 0, "its end: the hooks out");
    }
    a->d3d11_session(device.Get());
    check(host.d3d11_hooks_installed() == 1, "the third session: the hooks in again, no double install refused");

    UINT fw = 0, fh = 0;
    int learnedAt = -1, cutSeen = 0, uncutSeen = 0, lastUncut = -1;
    bool cornerOk = true, roomOk = true, wholeOk = true, levelsOk = true, extentOk = true, submitOk = true;
    // Phase 1 (frames 0-29): identical content in cut and uncut frames.
    for (int f = 0; f < 30; ++f) {
        g.frame(1.0f);
        a->frame_end();
        uint32_t ew[2] = {}, eh[2] = {};
        const bool extent = a->qvfr_eye_extent(ew, eh);
        if (learnedAt < 0 && log_text().find("ac mvr: shape: eyes 2, scene groups 5/5", logStart) != std::string::npos)
            learnedAt = f;
        if (!extent)
            continue;
        const std::vector<uint8_t> px = g.read(g.finalTex[0].Get(), fw, fh);
        const bool cut = ew[0] == rw && eh[0] == rh && ew[1] == rw && eh[1] == rh;
        const bool whole = ew[0] == W && eh[0] == H;
        extentOk = extentOk && (cut || whole);
        // The layer's submit: each eye's image cut to that extent.
        submitOk = submitOk && submit_through_layer(a.get(), W, H) && submitted[0].width == static_cast<int32_t>(ew[0]) &&
                   submitted[0].height == static_cast<int32_t>(eh[0]) && submitted[1].width == static_cast<int32_t>(ew[1]);
        if (cut) {
            ++cutSeen;
            // The corner holds the whole scene at the corner's scale: its centre is the image's centre's pattern (NDC
            // 0,0), its far corner the image's; the room is black.
            const uint8_t centre = red_at(px, fw, rw / 2, rh / 2), room = red_at(px, fw, rw + 20, 10),
                          below = red_at(px, fw, 10, rh + 20);
            cornerOk = cornerOk && centre > 60;
            roomOk = roomOk && room == 0 && below == 0;
            UINT lw = 0, lh = 0;
            const std::vector<uint8_t> l1 = g.read(g.level[0].Get(), lw, lh);
            levelsOk = levelsOk && red_at(l1, lw, rw / 2 - 1, rh / 2 - 1) == 255 && red_at(l1, lw, rw / 2 + 1, 0) == 0 &&
                       red_at(l1, lw, 0, rh / 2 + 1) == 0;
        } else if (whole) {
            ++uncutSeen;
            lastUncut = f;
            wholeOk = wholeOk && red_at(px, fw, rw + 20, 10) > 0 && red_at(px, fw, W - 2, H - 2) > 0;
        }
    }
    std::snprintf(what, sizeof(what), "the shape said after the first frame, cut from the third (frame %d); then %d cut "
                                      "frames, %d uncut",
                  learnedAt, cutSeen, uncutSeen);
    check(learnedAt >= 1 && learnedAt <= 2 && cutSeen >= 20 && uncutSeen >= 5, what);
    check(extentOk, "qvfr_eye_extent: the eye's rect after a cut frame, the whole image after an uncut one");
    check(submitOk, "the layer's separate-views submit hands the runtime exactly that part of each eye's image");
    check(cornerOk && roomOk, "cut frames: the scene in the eye's corner, the room black (cleared at each eye's start)");
    check(levelsOk, "cut frames: the downsample chain's half-size level drawn in its half of the corner only");
    check(wholeOk, "uncut frames: the whole image drawn");

    // Phase 2: the cut frames' scene at 0.8 (a deliberately dimmed corner), the uncut ones at 1 (every 4th, as above).
    for (int f = 30; f < 60; ++f) {
        const bool uncut = lastUncut >= 0 && (f - lastUncut) % 4 == 0;
        g.frame(uncut ? 1.0f : 0.8f);
        a->frame_end();
    }
    for (int f = 0; f < 6; ++f) {  // the last reads back
        g.frame(1.0f);
        a->frame_end();
    }
    // Phase 3: the shape switches to 3 groups (as right after loading) and back to 5, a second after the first shape line
    // (shape lines: at most one a second). Each frame still each eye in its corner (or the whole image, uncut), QVFR on.
    Sleep(1100);
    bool switchOk = true;
    int switchCut = 0;
    for (int f = 0; f < 14; ++f) {
        g.frame(1.0f, f < 6 ? 3 : 5);
        a->frame_end();
        uint32_t ew[2] = {}, eh[2] = {};
        if (!a->qvfr_eye_extent(ew, eh)) {
            switchOk = false;
            continue;
        }
        const bool cut = ew[0] == rw && eh[0] == rh && ew[1] == rw && eh[1] == rh;
        switchOk = switchOk && (cut || (ew[0] == W && eh[0] == H));
        if (cut) {
            ++switchCut;
            const std::vector<uint8_t> px = g.read(g.finalTex[0].Get(), fw, fh);
            // (The 5 -> 3 frame, f 0, is late: its post's resolve was cut too, so its final's room holds what that
            // target held before; its corner is right.)
            switchOk = switchOk && red_at(px, fw, rw / 2, rh / 2) > 60 &&
                       (f == 0 || (red_at(px, fw, rw + 20, 10) == 0 && red_at(px, fw, 10, rh + 20) == 0));
        }
    }
    std::snprintf(what, sizeof(what), "the switch 5 -> 3 -> 5: %d cut frames, each eye in its corner, the room black", switchCut);
    check(switchOk && switchCut >= 9, what);
    a->session_destroyed();
    check(host.d3d11_hooks_installed() == 0, "the session's end: the hooks out");

    const std::string log = log_text().substr(logStart);
    const auto has = [&](const char* s) { return log.find(s) != std::string::npos; };
    const std::vector<double> finals = ratios(log, "ac S1 final (A cut, B uncut)");
    const std::vector<double> scenes = ratios(log, "ac S1 scene (A cut, B uncut; the game's resolve)");
    int same = 0, dim = 0;
    for (double r : finals) {  // (8-bit: decoded as sRGB, so 1 / 0.8 in the encoded values is ~1.6 in light)
        same += r > 0.98 && r < 1.02;
        dim += r > 1.20;
    }
    int sameScene = 0, dimScene = 0;
    for (double r : scenes) {
        sameScene += r > 0.98 && r < 1.02;
        dimScene += r > 1.20 && r < 1.30;
    }
    std::snprintf(what, sizeof(what),
                  "the A/B's compare lines: final %zu (%d at brightness 1 +-2%%, %d over 1.2: the dimmed corner), scene %zu "
                  "(%d, %d at 1.25)",
                  finals.size(), same, dim, scenes.size(), sameScene, dimScene);
    check(same >= 3 && dim >= 3 && sameScene >= 3 && dimScene >= 3 && same + dim == static_cast<int>(finals.size()) &&
              sameScene + dimScene == static_cast<int>(scenes.size()) && log.find("not queued") == std::string::npos,
          what);
    check(has("ac mvr: S1 cut vs uncut (scene): ") && has("ac mvr: S1 cut vs uncut (final): ") &&
              has("(PASS: the medians of brightness within 0.98..1.02 and of cell median within 0.97..1.03)") &&
              has("luminance B / A: mean "),
          "after ac_cut_samples pairs, the mod's own verdict per kind (compare_result), its thresholds named");
    check(has("A/B final, frames ") && has("the same texture, after the same pass") &&
              !has("NOT the same texture or pass"),
          "the A/B final: A and B the same texture, after eye 0's post's last 8-bit pass");
    check(has("ac_cut_save: final pair 1: A (the cut frame's eye-0 corner) queued, B (the uncut frame's whole image) queued") &&
              has("ac_cut_save: scene pair 1: A ") && has("save ac-S1-final-pair1-frame") && has("-A-cut: written ") &&
              has("-B-uncut: written ") && !has("ac_cut_save: final pair 2"),
          "ac_cut_save=1: the first pair's four regions saved as PNGs, named in the log, no more");
    check(has("cell median ratio") && has("differing ") && has("more than 10%"), "each compare line: cells and tolerance");
    check(has("ac mvr: multi-view shader service installed (twins at vertex slot 8, pixel slot 9; device creation kept") &&
              log.find("multi-view shader service installed") == log.rfind("multi-view shader service installed"),
          "the multi-view shader service installed once, its twins at slots 8 and 9");
    check(has("vertex shaders seen in the eyes' scene groups") && has(": 1, 1 with the ") && has("at slot 8, 0 without") &&
              has("twins (session 3, ") && has(": 0 of 1 vertex shaders in the eyes' scene groups have no"),
          "the eyes' vertex shaders counted with their twins (the census line, none without)");
    // The probe's described frame (ac_probe_at=20) alongside the cut, its passes marked with the cut's decisions.
    const size_t described = log.find("described (scene frame 20, ac_probe_at)");
    const std::string d = described == std::string::npos ? std::string() : log.substr(described, 40000);
    check(described != std::string::npos && d.find("[eye A scene] [scene eye 0 group 1] [cut 0,0 199x159]") != std::string::npos &&
              d.find("[scene eye 0 group 5] [cut 0,0 199x159]") != std::string::npos &&
              d.find("[side eye 0 after group 3] [cut 0,0 199x159]") != std::string::npos &&
              d.find("[post eye 0] [kept: not cutting here]") != std::string::npos &&
              d.find(", reads t0 R16G16B16A16_FLOAT x4") != std::string::npos &&
              d.find("the cut's tracker: eyes 2, scene groups 5/5, post after group 5/5; the frame cut; eye 0 exact") !=
                  std::string::npos,
          "ac_probe_at: the driving frame described beside the cut (each pass: what it reads, the cut's decision), the "
          "cut's eyes for it");
    check(has("ac mvr: shape: eyes 2, scene groups 3/3, post after group 3/3") &&
              has("eye 0: late: 3 scene groups, 5 expected: the post declared at the eye-size 8-bit bind") &&
              has("eye 0: early: 5 scene groups, 3 expected: the post declared after group 3") &&
              !has("off for the rest of the launch"),
          "the switch: its shape line, 5 -> 3 late (the hard stop), 3 -> 5 early (the scene back, cut again), QVFR on");
    size_t lates = 0;
    for (size_t at = log.find(": late: "); at != std::string::npos; at = log.find(": late: ", at + 1))
        ++lates;
    std::snprintf(what, sizeof(what), "the game's call order (scene bound, then the depth cleared; an empty scene bind at the "
                                      "frame's end): late only at the 5 -> 3 switch (%zu lines), the per-eye counts said",
                  lates);
    check(lates == 2 && has("(eye 0: exact ") && has("; eye 1: exact ") && has("ac_off_after 30"), what);
    check(has("which span is which eye: cbCamera's off-axis term (+72) is +0.25000 in span 0 and -0.25000 in span 1"),
          "which span is which eye, from cbCamera's off-axis term");
    check(has("ac: session 1: observing") && has("ac: session 3: observing") && has("session 3 ended: the cut's objects let go") &&
              !has("refused the D3D11 hooks"),
          "three sessions observed and ended, none refused");
    check(has("eye rects in the image (view_rect_in_image): eye 0 0,0 199x159, eye 1 0,0 199x159") &&
              has("offered 400x320 per eye"),
          "the once-per-session line: the offered size, the scene target, the eye rects");
    check(has("viewports cut ") && has("(mip levels 1:") && has("left as they were in the eyes' scene parts: viewports none"),
          "the summary: viewports cut whole and by mip level, none left alone in this shape");
    DeleteFileW(ini.c_str());
    return test_result();
}
