// Texture widening (engine/texture_widen.h; SqvfrHost::texture_widen, texture_widened) on WARP devices hooked by the
// multi-view shader service. Checked: the rule's matching alone; refused before the service and without
// SQVFR_MVS_KEEP_DEVICE_HOOKS; no rule = the device's own CreateTexture2D entry untouched and textures as asked; with the
// rule a matching multisampled render target and multisampled depth widened, a non-multisampled texture of that size,
// one of another size and the core's own creation not; views with and without descs, clears, a draw at viewport 0,0 WxH
// landing in the left part and read back unchanged by Load at integer pixels (as from an unwidened texture); GetDesc
// and GetDesc1 answering the asked size with reportAskedDesc (real_texture_desc the real one; IDXGISurface::GetDesc
// the asked one too: DXGI asks the texture's own GetDesc), the real size without; CreateTexture2D1; a second device; the rule cleared.
#include <windows.h>
#include <d3d11_3.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "engine/multi_view_shaders.h"
#include "engine/texture_widen.h"
#include "log.h"
#include "mod_api/host_services.h"
#include "mod_api/mod.hpp"
#include "test_util.h"

using Microsoft::WRL::ComPtr;
namespace widen = simqvfr::widen;

namespace {

constexpr char kShaders[] = R"(
struct V { float4 pos : SV_Position; };
V VS(uint id : SV_VertexID) {
    float2 uv = float2((id << 1) & 2, id & 2);
    V v;
    v.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0.25, 1);
    return v;
}
float4 Pattern(V v) : SV_Target {
    float2 p = v.pos.xy;
    return float4(frac(p.x * 0.037), frac(p.y * 0.051), frac((p.x + p.y) * 0.013), 1);
}
Texture2DMS<float4> ms : register(t0);
float4 LoadBack(V v) : SV_Target {
    int2 p = int2(v.pos.xy);
    return (ms.Load(p, 0) + ms.Load(p, 1) + ms.Load(p, 2) + ms.Load(p, 3)) * 0.25;
}
)";

std::vector<uint8_t> compile(const char* entry, const char* profile) {
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(kShaders, sizeof(kShaders) - 1, "widen", nullptr, nullptr, entry, profile, 0, 0, &code, &errors)))
        return {};
    const auto* b = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {b, b + code->GetBufferSize()};
}

ComPtr<ID3D11Device> warp(ComPtr<ID3D11DeviceContext>* context = nullptr) {
    ComPtr<ID3D11Device> d;
    D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr,
                      context ? context->GetAddressOf() : nullptr);
    return d;
}

void* entry_of(ID3D11Device* d, size_t slot) { return d ? (*reinterpret_cast<void***>(d))[slot] : nullptr; }

ComPtr<ID3D11Texture2D> texture(ID3D11Device* d, UINT w, UINT h, DXGI_FORMAT f, UINT samples, UINT bind) {
    D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, f, {samples, 0}, D3D11_USAGE_DEFAULT, bind, 0, 0};
    ComPtr<ID3D11Texture2D> t;
    d->CreateTexture2D(&td, nullptr, &t);
    return t;
}

struct Readback {
    std::vector<float> texels;
    UINT w = 0, h = 0;
};
Readback read_rgba32f(ID3D11Device* d, ID3D11DeviceContext* c, ID3D11Texture2D* t) {
    Readback r;
    D3D11_TEXTURE2D_DESC td = {};
    widen::real_texture_desc(t, td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.SampleDesc = {1, 0};
    ComPtr<ID3D11Texture2D> s;
    widen::OwnScope own;
    if (FAILED(d->CreateTexture2D(&td, nullptr, &s)))
        return r;
    c->CopyResource(s.Get(), t);
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(c->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return r;
    r.w = td.Width;
    r.h = td.Height;
    r.texels.resize(static_cast<size_t>(r.w) * r.h * 4);
    for (UINT y = 0; y < r.h; ++y)
        std::memcpy(r.texels.data() + static_cast<size_t>(y) * r.w * 4, static_cast<uint8_t*>(m.pData) + y * m.RowPitch,
                    r.w * 16);
    c->Unmap(s.Get(), 0);
    return r;
}

// The game's frame on texture `ms` (W x H as asked): the pattern drawn at viewport 0,0 WxH with a DSV, then Load at
// integer pixels into a W x H non-multisampled target, read back.
Readback game_frame(ID3D11Device* d, ID3D11DeviceContext* c, ID3D11Texture2D* ms, ID3D11Texture2D* depth, UINT W, UINT H,
                    bool nullDescs) {
    const auto vsCode = compile("VS", "vs_5_0"), patternCode = compile("Pattern", "ps_5_0"),
               loadCode = compile("LoadBack", "ps_5_0");
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> pattern, load;
    d->CreateVertexShader(vsCode.data(), vsCode.size(), nullptr, &vs);
    d->CreatePixelShader(patternCode.data(), patternCode.size(), nullptr, &pattern);
    d->CreatePixelShader(loadCode.data(), loadCode.size(), nullptr, &load);
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11DepthStencilView> dsv;
    D3D11_RENDER_TARGET_VIEW_DESC rd = {};
    rd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
    D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
    dd.Format = DXGI_FORMAT_D32_FLOAT;
    dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
    d->CreateRenderTargetView(ms, nullDescs ? nullptr : &rd, &rtv);
    d->CreateShaderResourceView(ms, nullDescs ? nullptr : &sd, &srv);
    d->CreateDepthStencilView(depth, &dd, &dsv);  // (typeless depth: a desc is required)
    ComPtr<ID3D11Texture2D> out = texture(d, W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, D3D11_BIND_RENDER_TARGET);
    ComPtr<ID3D11RenderTargetView> outRtv;
    d->CreateRenderTargetView(out.Get(), nullptr, &outRtv);
    if (!vs || !pattern || !load || !rtv || !srv || !dsv || !out || !outRtv)
        return {};
    const float clear[4] = {0.9f, 0.1f, 0.2f, 1};
    c->ClearRenderTargetView(rtv.Get(), clear);
    c->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(vs.Get(), nullptr, 0);
    const D3D11_VIEWPORT v = {0, 0, static_cast<float>(W), static_cast<float>(H), 0, 1};
    c->RSSetViewports(1, &v);
    ID3D11RenderTargetView* r = rtv.Get();
    c->OMSetRenderTargets(1, &r, dsv.Get());
    c->PSSetShader(pattern.Get(), nullptr, 0);
    c->Draw(3, 0);
    r = outRtv.Get();
    c->OMSetRenderTargets(1, &r, nullptr);
    ID3D11ShaderResourceView* s = srv.Get();
    c->PSSetShaderResources(0, 1, &s);
    c->PSSetShader(load.Get(), nullptr, 0);
    c->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    c->PSSetShaderResources(0, 1, &none);
    c->OMSetRenderTargets(0, nullptr, nullptr);
    return read_rgba32f(d, c, out.Get());
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    // ---- The rule's matching alone ----
    widen::Rule rule;
    rule.minSamples = 2;
    rule.bindAny = D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL;
    rule.extraWidth = 96;
    const widen::Desc msRt = {128, 96, 1, 1, 4, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE};
    widen::Desc flat = msRt, other = msRt, mips = msRt, array = msRt, srvOnly = msRt;
    flat.samples = 1;
    other.width = 127;
    mips.mipLevels = 2;
    array.arraySize = 2;
    srvOnly.bind = D3D11_BIND_SHADER_RESOURCE;
    check(widen::matches(rule, msRt, 128, 96) && !widen::matches(rule, flat, 128, 96) &&
              !widen::matches(rule, other, 128, 96) && !widen::matches(rule, mips, 128, 96) &&
              !widen::matches(rule, array, 128, 96) && !widen::matches(rule, srvOnly, 128, 96) &&
              !widen::matches(rule, msRt, 0, 0),
          "the rule: 0,0 means the offered size; multisampled, that exact size, one mip and layer, RT or DS only");
    widen::Rule exact = rule;
    exact.width = 128;
    exact.height = 96;
    uint32_t w = 0, h = 0;
    widen::Desc huge = msRt;
    huge.width = 16300;
    check(widen::matches(exact, msRt, 0, 0) && widen::widened_size(exact, msRt, w, h) && w == 224 && h == 96 &&
              !widen::widened_size(exact, huge, w, h),
          "an exact size matches whatever was offered; widened 96 wider; past 16384 refused");

    const SqvfrHost& host = simqvfr::mod_api::host_table();
    SqvfrTextureWidenRule sdkRule = {sizeof(SqvfrTextureWidenRule), 2, 0, 0,
                                     D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL, 96, 0, 1};
    check(!sqvfr::texture_widen(&host, &sdkRule), "refused before the multi-view shader service is installed");

    // ---- The service, as Assetto Corsa's mod installs it ----
    ComPtr<ID3D11Device> before = warp();
    void* const ownCreate = entry_of(before.Get(), 5);
    host.multi_view_shaders_option(SQVFR_MVS_KEEP_DEVICE_HOOKS, 0);
    simqvfr::mvs::mvr_probe_install(nullptr, true);
    check(!sqvfr::texture_widen(&host, &sdkRule), "refused without SQVFR_MVS_KEEP_DEVICE_HOOKS");
    host.multi_view_shaders_option(SQVFR_MVS_KEEP_DEVICE_HOOKS, 1);

    ComPtr<ID3D11DeviceContext> c1;
    ComPtr<ID3D11Device> d1 = warp(&c1);
    check(d1 && entry_of(d1.Get(), 12) != entry_of(before.Get(), 12) && entry_of(d1.Get(), 5) == ownCreate,
          "no rule: the hooked device's CreateTexture2D entry is d3d11's own (only shader creation replaced)");
    const UINT W = 128, H = 96;
    ComPtr<ID3D11Texture2D> plainMs =
        texture(d1.Get(), W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, 4, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    ComPtr<ID3D11Texture2D> plainDepth =
        texture(d1.Get(), W, H, DXGI_FORMAT_R32_TYPELESS, 4, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
    D3D11_TEXTURE2D_DESC pd = {};
    if (plainMs)
        plainMs->GetDesc(&pd);
    SqvfrTextureWidened info = {};
    check(plainMs && pd.Width == W && pd.Height == H && !sqvfr::texture_widened(&host, plainMs.Get(), info),
          "no rule: textures as asked, none widened");
    const Readback reference = game_frame(d1.Get(), c1.Get(), plainMs.Get(), plainDepth.Get(), W, H, false);
    check(reference.w == W && reference.h == H, "the reference frame on unwidened textures");

    // ---- The rule (the offered size, 0, 0) ----
    widen::note_offered(W, H);
    check(sqvfr::texture_widen(&host, &sdkRule), "taken with the service installed and the option on");
    check(entry_of(d1.Get(), 5) != ownCreate && host.multi_view_shaders_count(SQVFR_MVS_COUNT_TEXTURES_WIDENED) == 0,
          "the rule set: CreateTexture2D replaced on the hooked device, nothing widened yet");
    const uint64_t extraBefore = host.multi_view_shaders_count(SQVFR_MVS_COUNT_WIDENED_EXTRA_BYTES);
    ComPtr<ID3D11Texture2D> ms =
        texture(d1.Get(), W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, 4, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    ComPtr<ID3D11Texture2D> depth =
        texture(d1.Get(), W, H, DXGI_FORMAT_R32_TYPELESS, 4, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
    ComPtr<ID3D11Texture2D> flatSame =
        texture(d1.Get(), W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, D3D11_BIND_RENDER_TARGET);
    ComPtr<ID3D11Texture2D> otherSize =
        texture(d1.Get(), W - 1, H, DXGI_FORMAT_R32G32B32A32_FLOAT, 4, D3D11_BIND_RENDER_TARGET);
    ComPtr<ID3D11Texture2D> own;
    {
        widen::OwnScope scope;
        own = texture(d1.Get(), W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, 4, D3D11_BIND_RENDER_TARGET);
    }
    SqvfrTextureWidened a = {}, b = {};
    check(ms && sqvfr::texture_widened(&host, ms.Get(), a) && a.askedWidth == W && a.askedHeight == H &&
              a.width == W + 96 && a.height == H && a.samples == 4 && a.format == DXGI_FORMAT_R32G32B32A32_FLOAT,
          "a matching multisampled render target: widened, texture_widened says asked 128x96, made 224x96");
    check(depth && sqvfr::texture_widened(&host, depth.Get(), b) && b.width == W + 96 && b.format == DXGI_FORMAT_R32_TYPELESS,
          "a matching multisampled depth: widened");
    SqvfrTextureWidened none = {};
    check(flatSame && !sqvfr::texture_widened(&host, flatSame.Get(), none) && otherSize &&
              !sqvfr::texture_widened(&host, otherSize.Get(), none) && own &&
              !sqvfr::texture_widened(&host, own.Get(), none),
          "a non-multisampled texture of that size, another size and the core's own: as asked");
    const uint64_t extra = host.multi_view_shaders_count(SQVFR_MVS_COUNT_WIDENED_EXTRA_BYTES) - extraBefore;
    char what[256];
    std::snprintf(what, sizeof(what), "counted: %llu widened, +%llu bytes (96 x 96 x 4 samples x (16 + 4) bytes = 737280)",
                  static_cast<unsigned long long>(host.multi_view_shaders_count(SQVFR_MVS_COUNT_TEXTURES_WIDENED)),
                  static_cast<unsigned long long>(extra));
    check(host.multi_view_shaders_count(SQVFR_MVS_COUNT_TEXTURES_WIDENED) == 2 && extra == 737280, what);

    // reportAskedDesc: GetDesc answers the asked size; the record and real_texture_desc the real one.
    D3D11_TEXTURE2D_DESC asked = {}, real = {};
    ms->GetDesc(&asked);
    widen::real_texture_desc(ms.Get(), real);
    ComPtr<ID3D11Texture2D1> ms1;
    D3D11_TEXTURE2D_DESC1 asked1 = {};
    const bool has1 = SUCCEEDED(ms.As(&ms1)) && ms1;
    if (has1)
        ms1->GetDesc1(&asked1);
    ComPtr<IDXGISurface> surface;
    DXGI_SURFACE_DESC sdesc = {};
    if (SUCCEEDED(ms.As(&surface)) && surface)
        surface->GetDesc(&sdesc);
    std::snprintf(what, sizeof(what), "reportAskedDesc: GetDesc %ux%u, GetDesc1 %ux%u (%s), real_texture_desc %ux%u; "
                                      "IDXGISurface::GetDesc %ux%u (DXGI asks the texture's own GetDesc: the asked size too)",
                  asked.Width, asked.Height, asked1.Width, asked1.Height, has1 ? "same object" : "no Texture2D1",
                  real.Width, real.Height, sdesc.Width, sdesc.Height);
    check(asked.Width == W && asked.Height == H && (!has1 || (asked1.Width == W && asked1.Height == H)) &&
              real.Width == W + 96 && real.Height == H && (!surface || (sdesc.Width == W && sdesc.Height == H)),
          what);
    check(has1 && static_cast<void*>(ms1.Get()) == static_cast<void*>(ms.Get()),
          "QueryInterface to ID3D11Texture2D1 hands back the same object (its patched vtable)");

    // The game's frame on the widened textures: views with and without descs, clears, the draw at 0,0 WxH, Load back.
    for (int nullDescs = 0; nullDescs < 2; ++nullDescs) {
        const Readback got = game_frame(d1.Get(), c1.Get(), ms.Get(), depth.Get(), W, H, nullDescs != 0);
        const bool same = got.w == reference.w && got.h == reference.h && got.texels == reference.texels;
        std::snprintf(what, sizeof(what), "views %s: the draw at 0,0 %ux%u read back by Load at integer pixels exactly as "
                                          "from the unwidened texture",
                      nullDescs ? "with null descs" : "with explicit descs", W, H);
        check(same, what);
    }
    // The room beside: the clear's colour (nothing of the game's drawn there).
    {
        const Readback whole = [&] {
            // Resolve the widened texture whole into one of its real size (our own) and read it.
            D3D11_TEXTURE2D_DESC rd;
            widen::real_texture_desc(ms.Get(), rd);
            rd.SampleDesc = {1, 0};
            rd.BindFlags = 0;
            ComPtr<ID3D11Texture2D> resolved;
            widen::OwnScope scope;
            d1->CreateTexture2D(&rd, nullptr, &resolved);
            c1->ResolveSubresource(resolved.Get(), 0, ms.Get(), 0, DXGI_FORMAT_R32G32B32A32_FLOAT);
            return read_rgba32f(d1.Get(), c1.Get(), resolved.Get());
        }();
        const auto at = [&](UINT x, UINT y, int k) { return whole.texels[(static_cast<size_t>(y) * whole.w + x) * 4 + k]; };
        check(whole.w == W + 96 && close_to(at(W + 40, 10, 0), 0.9, 1e-6) && close_to(at(W + 40, 10, 1), 0.1, 1e-6) &&
                  !close_to(at(W - 2, 10, 0), 0.9, 1e-3),
              "the room beside the eye: cleared with the texture, not drawn by the game's viewport");
    }

    // CreateTexture2D1 (ID3D11Device3) matches the same way.
    ComPtr<ID3D11Device3> d3;
    if (SUCCEEDED(d1.As(&d3)) && d3) {
        D3D11_TEXTURE2D_DESC1 td1 = {W, H, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {4, 0}, D3D11_USAGE_DEFAULT,
                                     D3D11_BIND_RENDER_TARGET, 0, 0, D3D11_TEXTURE_LAYOUT_UNDEFINED};
        ComPtr<ID3D11Texture2D1> t1;
        SqvfrTextureWidened i1 = {};
        check(SUCCEEDED(d3->CreateTexture2D1(&td1, nullptr, &t1)) && t1 && sqvfr::texture_widened(&host, t1.Get(), i1) &&
                  i1.width == W + 96,
              "CreateTexture2D1: widened too");
    }

    // A second device, hooked after the rule was set: its entries added at its hook.
    ComPtr<ID3D11DeviceContext> c2;
    ComPtr<ID3D11Device> d2 = warp(&c2);
    ComPtr<ID3D11Texture2D> ms2 = texture(d2.Get(), W, H, DXGI_FORMAT_R8G8B8A8_UNORM, 2, D3D11_BIND_RENDER_TARGET);
    SqvfrTextureWidened i2 = {};
    check(d2 && entry_of(d2.Get(), 5) != ownCreate && ms2 && sqvfr::texture_widened(&host, ms2.Get(), i2) &&
              i2.width == W + 96 && i2.samples == 2,
          "a second device made after the rule: its creation hooked from the start, widened");

    // Without reportAskedDesc: GetDesc answers the real size.
    sdkRule.reportAskedDesc = 0;
    check(sqvfr::texture_widen(&host, &sdkRule), "the rule again, without reportAskedDesc");
    ComPtr<ID3D11Texture2D> realDesc = texture(d1.Get(), W, H, DXGI_FORMAT_R8G8B8A8_UNORM, 4, D3D11_BIND_RENDER_TARGET);
    D3D11_TEXTURE2D_DESC rdd = {};
    realDesc->GetDesc(&rdd);
    check(rdd.Width == W + 96, "without reportAskedDesc: GetDesc answers the real size");

    // Cleared: as asked again.
    check(sqvfr::texture_widen(&host, nullptr), "the rule cleared");
    ComPtr<ID3D11Texture2D> after = texture(d1.Get(), W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, 4, D3D11_BIND_RENDER_TARGET);
    D3D11_TEXTURE2D_DESC ad = {};
    after->GetDesc(&ad);
    check(after && ad.Width == W && !sqvfr::texture_widened(&host, after.Get(), none) &&
              sqvfr::texture_widened(&host, ms.Get(), a),
          "after it: textures as asked; those widened before keep their record");
    return test_result();
}
