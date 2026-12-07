// Texture widening's GetDesc at the function level (engine/texture_widen.h: reportAskedDesc hooks d3d11's own
// ID3D11Texture2D::GetDesc / GetDesc1 at the rule's first widened creation). On WARP devices the multi-view service
// hooked, and a hardware device when one can be made. Checked:
// - no rule, and a rule without reportAskedDesc: nothing hooked, d3d11's GetDesc code bytes unchanged;
// - the function hooks refused (the tests' switch): the class copies alone answer the asked size through the texture's
//   vtable, while a pointer to d3d11's GetDesc cached from a vtable (as Custom Shaders Patch may hold one) answers the
//   REAL size: a "CSP-style" full-screen pass ((uv * gSize) -> Load of the multisampled texture, gSize from that call)
//   reads the eye squeezed (the headset's mid-scene depth copy reproduced);
// - the hooks in: one GetDesc and one GetDesc1 for a multisampled render target, a single-sampled one and a multisampled
//   depth; the cached pointer, QueryInterface to ID3D11Resource / ID3D11Texture2D / ID3D11Texture2D1, a view's
//   GetResource, OMGetRenderTargets' view, all answer the asked size for a widened texture (the CSP-style pass exact) and
//   the real size for the others; real_texture_desc the real size; IDXGISurface::GetDesc and IDXGISurface1's: what they
//   answer and whether they reach the function past the vtable; the counts; the log line naming the caller;
// - D3D11's own use unaffected and no GetDesc call from D3D11 itself while it runs: views with null and explicit descs,
//   clears, CopyResource between two widened textures, ResolveSubresource of a widened texture into one of its real size,
//   a draw over the whole real width.
#include <windows.h>
#include <d3d11_3.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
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
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V VS(uint id : SV_VertexID) {
    float2 uv = float2((id << 1) & 2, id & 2);
    V v;
    v.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0.25, 1);
    v.uv = uv;
    return v;
}
float4 Pattern(V v) : SV_Target {
    float2 p = v.pos.xy;
    return float4(frac(p.x * 0.037), frac(p.y * 0.051), frac((p.x + p.y) * 0.013), 1);
}
Texture2DMS<float4> ms : register(t0);
// Custom Shaders Patch's generic "read a region of a multisampled texture" (its PS_14264): the size from its constants.
cbuffer cbData : register(b10) { float4 gRegion; float2 gSize; };
float4 CspRead(V v) : SV_Target { int2 p = int2((v.uv * gRegion.zw + gRegion.xy) * gSize); return ms.Load(p, 0); }
// The reference: the eye's texel at the pixel.
float4 PixelRead(V v) : SV_Target { return ms.Load(int2(v.pos.xy), 0); }
)";

std::vector<uint8_t> compile(const char* entry, const char* profile) {
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(kShaders, sizeof(kShaders) - 1, "getdesc", nullptr, nullptr, entry, profile, 0, 0, &code, &errors)))
        return {};
    const auto* b = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {b, b + code->GetBufferSize()};
}

ComPtr<ID3D11Device> make_device(D3D_DRIVER_TYPE type, ComPtr<ID3D11DeviceContext>* context = nullptr) {
    ComPtr<ID3D11Device> d;
    D3D11CreateDevice(nullptr, type, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr,
                      context ? context->GetAddressOf() : nullptr);
    return d;
}

ComPtr<ID3D11Texture2D> texture(ID3D11Device* d, UINT w, UINT h, DXGI_FORMAT f, UINT samples, UINT bind) {
    D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, f, {samples, 0}, D3D11_USAGE_DEFAULT, bind, 0, 0};
    ComPtr<ID3D11Texture2D> t;
    d->CreateTexture2D(&td, nullptr, &t);
    return t;
}

using GetDescFn = void(STDMETHODCALLTYPE*)(ID3D11Texture2D*, D3D11_TEXTURE2D_DESC*);
using GetDesc1Fn = void(STDMETHODCALLTYPE*)(ID3D11Texture2D1*, D3D11_TEXTURE2D_DESC1*);

void* slot_of(void* object, size_t slot) { return (*reinterpret_cast<void***>(object))[slot]; }

std::vector<uint8_t> bytes_at(const void* p, size_t n) {
    const auto* b = static_cast<const uint8_t*>(p);
    return {b, b + n};
}

std::vector<float> read_rgba32f(ID3D11Device* d, ID3D11DeviceContext* c, ID3D11Texture2D* t) {
    D3D11_TEXTURE2D_DESC td = {};
    widen::real_texture_desc(t, td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.SampleDesc = {1, 0};
    ComPtr<ID3D11Texture2D> s;
    const widen::OwnScope own;
    std::vector<float> out;
    if (FAILED(d->CreateTexture2D(&td, nullptr, &s)))
        return out;
    c->CopyResource(s.Get(), t);
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(c->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return out;
    out.resize(static_cast<size_t>(td.Width) * td.Height * 4);
    for (UINT y = 0; y < td.Height; ++y)
        std::memcpy(out.data() + static_cast<size_t>(y) * td.Width * 4, static_cast<uint8_t*>(m.pData) + y * m.RowPitch,
                    td.Width * 16);
    c->Unmap(s.Get(), 0);
    return out;
}

struct Passes {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> pattern, csp, pixel;
    ComPtr<ID3D11Buffer> cb;
    bool make(ID3D11Device* d) {
        const auto v = compile("VS", "vs_5_0"), p = compile("Pattern", "ps_5_0"), c = compile("CspRead", "ps_5_0"),
                   x = compile("PixelRead", "ps_5_0");
        D3D11_BUFFER_DESC bd = {32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        return !v.empty() && !p.empty() && !c.empty() && !x.empty() &&
               SUCCEEDED(d->CreateVertexShader(v.data(), v.size(), nullptr, &vs)) &&
               SUCCEEDED(d->CreatePixelShader(p.data(), p.size(), nullptr, &pattern)) &&
               SUCCEEDED(d->CreatePixelShader(c.data(), c.size(), nullptr, &csp)) &&
               SUCCEEDED(d->CreatePixelShader(x.data(), x.size(), nullptr, &pixel)) &&
               SUCCEEDED(d->CreateBuffer(&bd, nullptr, &cb));
    }
    // The pattern drawn into `ms` at viewport 0,0 w x h.
    void fill(ID3D11Device* d, ID3D11DeviceContext* c, ID3D11Texture2D* ms, UINT w, UINT h) {
        ComPtr<ID3D11RenderTargetView> rtv;
        d->CreateRenderTargetView(ms, nullptr, &rtv);
        const float clear[4] = {0.9f, 0.1f, 0.2f, 1};
        c->ClearRenderTargetView(rtv.Get(), clear);
        draw(c, pattern.Get(), rtv.Get(), nullptr, w, h);
    }
    void draw(ID3D11DeviceContext* c, ID3D11PixelShader* ps, ID3D11RenderTargetView* rtv, ID3D11ShaderResourceView* srv,
              UINT w, UINT h) {
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(vs.Get(), nullptr, 0);
        const D3D11_VIEWPORT v = {0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        c->RSSetViewports(1, &v);
        c->OMSetRenderTargets(1, &rtv, nullptr);
        c->PSSetShaderResources(0, 1, &srv);
        ID3D11Buffer* b = cb.Get();
        c->PSSetConstantBuffers(10, 1, &b);
        c->PSSetShader(ps, nullptr, 0);
        c->Draw(3, 0);
        ID3D11ShaderResourceView* none = nullptr;
        c->PSSetShaderResources(0, 1, &none);
        c->OMSetRenderTargets(0, nullptr, nullptr);
    }
    // The CSP-style pass over the eye (w x h) with gSize = `sizeW` x `sizeH`, and the reference; their texels.
    std::pair<std::vector<float>, std::vector<float>> read_eye(ID3D11Device* d, ID3D11DeviceContext* c,
                                                               ID3D11Texture2D* ms, UINT w, UINT h, UINT sizeW, UINT sizeH) {
        const float k[8] = {0, 0, 1, 1, static_cast<float>(sizeW), static_cast<float>(sizeH), 0, 0};
        c->UpdateSubresource(cb.Get(), 0, nullptr, k, 0, 0);
        ComPtr<ID3D11ShaderResourceView> srv;
        d->CreateShaderResourceView(ms, nullptr, &srv);
        ComPtr<ID3D11Texture2D> a = texture(d, w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, D3D11_BIND_RENDER_TARGET),
                                b = texture(d, w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, D3D11_BIND_RENDER_TARGET);
        ComPtr<ID3D11RenderTargetView> ra, rb;
        d->CreateRenderTargetView(a.Get(), nullptr, &ra);
        d->CreateRenderTargetView(b.Get(), nullptr, &rb);
        draw(c, csp.Get(), ra.Get(), srv.Get(), w, h);
        draw(c, pixel.Get(), rb.Get(), srv.Get(), w, h);
        return {read_rgba32f(d, c, a.Get()), read_rgba32f(d, c, b.Get())};
    }
};

std::string log_text() { return read_text(simqvfr::log_file()); }

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    const SqvfrHost& host = simqvfr::mod_api::host_table();
    const size_t logStart = log_text().size();
    host.multi_view_shaders_option(SQVFR_MVS_KEEP_DEVICE_HOOKS, 1);
    simqvfr::mvs::mvr_probe_install(nullptr, true);
    ComPtr<ID3D11DeviceContext> c1;
    ComPtr<ID3D11Device> d1 = make_device(D3D_DRIVER_TYPE_WARP, &c1);
    check(d1 != nullptr, "a WARP device, hooked at its creation");
    if (!d1)
        return test_result();
    const UINT W = 128, H = 96, EXTRA = 96;
    const DXGI_FORMAT F = DXGI_FORMAT_R32G32B32A32_FLOAT;
    const UINT RS = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    Passes passes;
    check(passes.make(d1.Get()), "the passes' shaders");

    // ---- No rule: d3d11's own GetDesc, as a game would cache it from a texture's vtable ----
    ComPtr<ID3D11Texture2D> plain = texture(d1.Get(), W, H, F, 4, RS);
    const auto cachedGetDesc = reinterpret_cast<GetDescFn>(slot_of(plain.Get(), 10));
    ComPtr<ID3D11Texture2D1> plain1;
    plain.As(&plain1);
    const auto cachedGetDesc1 = plain1 ? reinterpret_cast<GetDesc1Fn>(slot_of(plain1.Get(), 11)) : nullptr;
    const std::vector<uint8_t> pristine = bytes_at(reinterpret_cast<const void*>(cachedGetDesc), 16);
    const std::vector<uint8_t> pristine1 =
        cachedGetDesc1 ? bytes_at(reinterpret_cast<const void*>(cachedGetDesc1), 16) : std::vector<uint8_t>();

    // ---- A rule without reportAskedDesc: nothing hooked ----
    widen::note_offered(W, H);
    SqvfrTextureWidenRule rule = {sizeof(SqvfrTextureWidenRule), 2, 0, 0, 0xFFFFFFFFu, EXTRA, 0, 0};
    check(sqvfr::texture_widen(&host, &rule), "a rule without reportAskedDesc");
    ComPtr<ID3D11Texture2D> realOnly = texture(d1.Get(), W, H, F, 4, RS);
    D3D11_TEXTURE2D_DESC rd = {};
    realOnly->GetDesc(&rd);
    check(rd.Width == W + EXTRA && widen::getdesc_hook_state() == 0 &&
              bytes_at(reinterpret_cast<const void*>(cachedGetDesc), 16) == pristine,
          "without reportAskedDesc: GetDesc answers the real size, no function hooked, d3d11's GetDesc bytes unchanged");

    // ---- reportAskedDesc with the function hooks refused: the per-object copies alone ----
    widen::allow_function_hook(false);
    rule.reportAskedDesc = 1;
    check(sqvfr::texture_widen(&host, &rule), "the rule with reportAskedDesc");
    ComPtr<ID3D11Texture2D> early = texture(d1.Get(), W, H, F, 4, RS);
    D3D11_TEXTURE2D_DESC through = {}, cached = {};
    early->GetDesc(&through);
    cachedGetDesc(early.Get(), &cached);
    char what[512];
    std::snprintf(what, sizeof(what), "the function hooks refused (the switch): through the vtable %ux%u, through a cached "
                                      "pointer to d3d11's GetDesc %ux%u (the REAL size: the leak); the code bytes unchanged",
                  through.Width, through.Height, cached.Width, cached.Height);
    check(widen::getdesc_hook_state() == 2 && through.Width == W && cached.Width == W + EXTRA &&
              bytes_at(reinterpret_cast<const void*>(cachedGetDesc), 16) == pristine,
          what);
    passes.fill(d1.Get(), c1.Get(), early.Get(), W, H);
    {
        const auto [cspOut, reference] = passes.read_eye(d1.Get(), c1.Get(), early.Get(), W, H, cached.Width, cached.Height);
        size_t differ = 0;
        for (size_t i = 0; i < cspOut.size() && i < reference.size(); ++i)
            differ += cspOut[i] != reference[i];
        std::snprintf(what, sizeof(what), "the CSP-style pass fed the cached pointer's size (%u) reads the eye SQUEEZED: %zu "
                                          "of %zu floats differ from the eye's own texels (the headset's picture)",
                      cached.Width, differ, reference.size());
        check(!reference.empty() && differ > reference.size() / 2, what);
    }

    // ---- The function hooks in ----
    widen::allow_function_hook(true);
    const uint64_t pastBefore = widen::getdesc_past_vtable();
    ComPtr<ID3D11Texture2D> ms = texture(d1.Get(), W, H, F, 4, RS);
    ComPtr<ID3D11Texture2D> ms2 = texture(d1.Get(), W, H, F, 4, RS);
    ComPtr<ID3D11Texture2D> depth = texture(d1.Get(), W, H, DXGI_FORMAT_R32_TYPELESS, 4,
                                            D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
    check(widen::getdesc_hook_state() == 1 && widen::getdesc_function(0) != nullptr,
          "at the next widened creation: d3d11's GetDesc hooked");
    std::snprintf(what, sizeof(what), "one GetDesc function for a multisampled render target, a single-sampled one and a "
                                      "multisampled depth (the second slot %p), the one a texture's vtable names (%p = %p); "
                                      "GetDesc1 hooked too (%p = %p); the code bytes now a jump",
                  widen::getdesc_function(1), widen::getdesc_function(0), reinterpret_cast<void*>(cachedGetDesc),
                  widen::getdesc_function(3), reinterpret_cast<void*>(cachedGetDesc1));
    check(widen::getdesc_function(1) == nullptr && widen::getdesc_function(0) == reinterpret_cast<void*>(cachedGetDesc) &&
              (!cachedGetDesc1 || widen::getdesc_function(3) == reinterpret_cast<void*>(cachedGetDesc1)) &&
              bytes_at(reinterpret_cast<const void*>(cachedGetDesc), 16) != pristine &&
              (!cachedGetDesc1 || bytes_at(reinterpret_cast<const void*>(cachedGetDesc1), 16) != pristine1),
          what);
    const uint64_t viaBefore = widen::getdesc_through_vtable();
    D3D11_TEXTURE2D_DESC v = {}, p = {}, pe = {}, pd = {}, pp = {};
    ms->GetDesc(&v);
    check(widen::getdesc_through_vtable() == viaBefore + 1 && widen::getdesc_past_vtable() == pastBefore,
          "a call through the texture's vtable: counted as such, answered by its class copy (one handler)");
    cachedGetDesc(ms.Get(), &p);
    cachedGetDesc(early.Get(), &pe);  // made while the hooks were refused: on a class copy too
    cachedGetDesc(depth.Get(), &pd);
    cachedGetDesc(plain.Get(), &pp);
    std::snprintf(what, sizeof(what), "the cached pointer: the widened render target %ux%u, the one made before the hooks "
                                      "%ux%u, the widened depth %ux%u, a texture not widened %ux%u; through the vtable "
                                      "%ux%u; past-vtable calls %llu",
                  p.Width, p.Height, pe.Width, pe.Height, pd.Width, pd.Height, pp.Width, pp.Height, v.Width, v.Height,
                  static_cast<unsigned long long>(widen::getdesc_past_vtable() - pastBefore));
    check(v.Width == W && p.Width == W && p.Height == H && pe.Width == W && pd.Width == W && pp.Width == W &&
              widen::getdesc_past_vtable() == pastBefore + 3,
          what);
    D3D11_TEXTURE2D_DESC realDesc = {};
    widen::real_texture_desc(ms.Get(), realDesc);
    check(realDesc.Width == W + EXTRA && realDesc.Height == H, "real_texture_desc: the real size (the record's)");
    // GetDesc1, through the vtable and the cached pointer.
    ComPtr<ID3D11Texture2D1> ms1;
    if (SUCCEEDED(ms.As(&ms1)) && ms1 && cachedGetDesc1) {
        D3D11_TEXTURE2D_DESC1 a = {}, b = {};
        ms1->GetDesc1(&a);
        cachedGetDesc1(ms1.Get(), &b);
        check(a.Width == W && b.Width == W && static_cast<void*>(ms1.Get()) == static_cast<void*>(ms.Get()),
              "ID3D11Texture2D1 (the same object): GetDesc1 through its vtable and through a cached pointer, the asked size");
    }
    // Other interfaces of the same object.
    {
        ComPtr<ID3D11Resource> res;
        ComPtr<ID3D11Texture2D> back;
        D3D11_TEXTURE2D_DESC b = {};
        const bool same = SUCCEEDED(ms.As(&res)) && SUCCEEDED(res.As(&back)) && back.Get() == ms.Get();
        if (back)
            back->GetDesc(&b);
        check(same && b.Width == W, "QueryInterface to ID3D11Resource and back to ID3D11Texture2D: the same object, asked");
        ComPtr<ID3D11RenderTargetView> rtv;
        d1->CreateRenderTargetView(ms.Get(), nullptr, &rtv);
        ComPtr<ID3D11Resource> viewed;
        rtv->GetResource(&viewed);
        ID3D11RenderTargetView* r = rtv.Get();
        c1->OMSetRenderTargets(1, &r, nullptr);
        ComPtr<ID3D11RenderTargetView> got;
        c1->OMGetRenderTargets(1, &got, nullptr);
        ComPtr<ID3D11Resource> gotRes;
        if (got)
            got->GetResource(&gotRes);
        c1->OMSetRenderTargets(0, nullptr, nullptr);
        check(viewed.Get() == res.Get() && gotRes.Get() == res.Get(),
              "a view's GetResource and OMGetRenderTargets' view: the same object (its GetDesc the one above)");
    }
    // DXGI's surface interfaces: what they answer, and whether they reach d3d11's GetDesc past the vtable.
    {
        const uint64_t past0 = widen::getdesc_past_vtable(), via0 = widen::getdesc_through_vtable();
        ComPtr<IDXGISurface> surface;
        DXGI_SURFACE_DESC sd = {};
        const HRESULT hrMs = ms.As(&surface);
        if (surface)
            surface->GetDesc(&sd);
        const uint64_t past1 = widen::getdesc_past_vtable(), via1 = widen::getdesc_through_vtable();
        ComPtr<ID3D11Texture2D> flatWide;  // a single-sampled texture of the size: not widened (the rule wants 2+)
        flatWide = texture(d1.Get(), W, H, F, 1, RS);
        ComPtr<IDXGISurface1> s1;
        DXGI_SURFACE_DESC sd1 = {};
        if (SUCCEEDED(ms.As(&s1)) && s1)
            s1->GetDesc(&sd1);
        std::snprintf(what, sizeof(what), "IDXGISurface::GetDesc on the widened multisampled texture: QI 0x%08lx, %ux%u x%u "
                                          "(%llu calls reached GetDesc through the vtable, %llu past it); IDXGISurface1: "
                                          "%ux%u",
                      static_cast<unsigned long>(hrMs), sd.Width, sd.Height, sd.SampleDesc.Count,
                      static_cast<unsigned long long>(via1 - via0), static_cast<unsigned long long>(past1 - past0),
                      sd1.Width, sd1.Height);
        check(!surface || (sd.Width == W && (!s1 || sd1.Width == W)), what);
    }
    // D3D11's own use: no GetDesc call from D3D11 itself, the real size used throughout.
    {
        const uint64_t runtime0 = widen::getdesc_from_runtime(), past0 = widen::getdesc_past_vtable(),
                       via0 = widen::getdesc_through_vtable();
        passes.fill(d1.Get(), c1.Get(), ms.Get(), W + EXTRA, H);  // a draw over the whole real width
        D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
        sd.Format = F;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        ComPtr<ID3D11ShaderResourceView> s0, s1v;
        ComPtr<ID3D11RenderTargetView> r0;
        ComPtr<ID3D11DepthStencilView> dsv;
        D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
        dd.Format = DXGI_FORMAT_D32_FLOAT;
        dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
        const bool views = SUCCEEDED(d1->CreateShaderResourceView(ms.Get(), nullptr, &s0)) &&
                           SUCCEEDED(d1->CreateShaderResourceView(ms.Get(), &sd, &s1v)) &&
                           SUCCEEDED(d1->CreateRenderTargetView(ms2.Get(), nullptr, &r0)) &&
                           SUCCEEDED(d1->CreateDepthStencilView(depth.Get(), &dd, &dsv));
        c1->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 0.5f, 0);
        c1->CopyResource(ms2.Get(), ms.Get());
        D3D11_TEXTURE2D_DESC resolvedDesc = realDesc;
        resolvedDesc.SampleDesc = {1, 0};
        resolvedDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> r1, r2;
        {
            const widen::OwnScope own;
            d1->CreateTexture2D(&resolvedDesc, nullptr, &r1);
            d1->CreateTexture2D(&resolvedDesc, nullptr, &r2);
        }
        c1->ResolveSubresource(r1.Get(), 0, ms.Get(), 0, F);
        c1->ResolveSubresource(r2.Get(), 0, ms2.Get(), 0, F);
        const std::vector<float> a = read_rgba32f(d1.Get(), c1.Get(), r1.Get()),
                                 b = read_rgba32f(d1.Get(), c1.Get(), r2.Get());
        const auto at = [&](UINT x, UINT y, int k) { return a[(static_cast<size_t>(y) * (W + EXTRA) + x) * 4 + k]; };
        const bool drawnRoom = a.size() == static_cast<size_t>(W + EXTRA) * H * 4 && !close_to(at(W + 40, 10, 0), 0.9, 1e-3);
        std::snprintf(what, sizeof(what), "D3D11's own use: views (null and explicit descs) %s, clears, CopyResource between "
                                          "two widened textures %s, ResolveSubresource into the real size, a draw over the "
                                          "whole real width (the room drawn: %s); GetDesc calls meanwhile: %llu from D3D11's "
                                          "own code, %llu past the vtable, %llu through it",
                      views ? "made" : "REFUSED", !a.empty() && a == b ? "exact" : "NOT exact", drawnRoom ? "yes" : "NO",
                      static_cast<unsigned long long>(widen::getdesc_from_runtime() - runtime0),
                      static_cast<unsigned long long>(widen::getdesc_past_vtable() - past0),
                      static_cast<unsigned long long>(widen::getdesc_through_vtable() - via0));
        check(views && !a.empty() && a == b && drawnRoom && widen::getdesc_from_runtime() == runtime0 &&
                  widen::getdesc_past_vtable() == past0,
              what);
    }
    // Where D3D11 itself asks: a view made with a null desc asks the texture's GetDesc through its vtable (the copy
    // answers the asked size, as before the function hooks); a multisampled view's desc holds no size, so the view is
    // the whole texture (the room drawn above through such a view).
    {
        const uint64_t via0 = widen::getdesc_through_vtable(), past0 = widen::getdesc_past_vtable();
        ComPtr<ID3D11ShaderResourceView> nullSrv;
        d1->CreateShaderResourceView(ms.Get(), nullptr, &nullSrv);
        const uint64_t viaNull = widen::getdesc_through_vtable() - via0;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
        sd.Format = F;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        ComPtr<ID3D11ShaderResourceView> explicitSrv;
        d1->CreateShaderResourceView(ms.Get(), &sd, &explicitSrv);
        std::snprintf(what, sizeof(what), "D3D11's view creation: with a null desc %llu GetDesc call(s) through the "
                                          "texture's vtable, with an explicit desc %llu; past the vtable %llu",
                      static_cast<unsigned long long>(viaNull),
                      static_cast<unsigned long long>(widen::getdesc_through_vtable() - via0 - viaNull),
                      static_cast<unsigned long long>(widen::getdesc_past_vtable() - past0));
        check(nullSrv && explicitSrv && widen::getdesc_past_vtable() == past0, what);
    }
    // The CSP-style pass with the size from the cached pointer: exact now.
    passes.fill(d1.Get(), c1.Get(), ms.Get(), W, H);
    {
        D3D11_TEXTURE2D_DESC s = {};
        cachedGetDesc(ms.Get(), &s);
        const auto [cspOut, reference] = passes.read_eye(d1.Get(), c1.Get(), ms.Get(), W, H, s.Width, s.Height);
        std::snprintf(what, sizeof(what), "the CSP-style pass fed the cached pointer's size (%u, the asked one now) reads the "
                                          "eye exactly",
                      s.Width);
        check(!reference.empty() && cspOut == reference && s.Width == W, what);
    }
    // The log: the hooks and the caller past the vtable named once.
    {
        const std::string log = log_text().substr(logStart);
        const auto has = [&](const char* s) { return log.find(s) != std::string::npos; };
        check(has("texture widen: GetDesc function hook refused (turned off by the tests (allow_function_hook))") &&
                  has("texture widen: GetDesc function hook diagnostics: a multisampled render target: vtable ") &&
                  has(" one GetDesc for the three") && has("texture widen: d3d11's own ID3D11Texture2D::GetDesc (") &&
                  has("texture widen: GetDesc on a widened texture reached d3d11's function past the texture's own vtable "
                      "entry, called by ") &&
                  has("sim_qvfr_tests.exe+0x"),
              "the log: the refusal, the diagnostics, the hooks, the caller past the vtable (this test's module) once");
        size_t lines = 0;
        for (size_t at = log.find("reached d3d11's function past"); at != std::string::npos;
             at = log.find("reached d3d11's function past", at + 1))
            ++lines;
        check(lines == 1, "the caller said once (its module), however many calls");
    }
    // The SDK's counts.
    check(host.multi_view_shaders_count(SQVFR_MVS_COUNT_GETDESC_FUNCTION_HOOK) == 1 &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_GETDESC_PAST_VTABLE) == widen::getdesc_past_vtable() &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_GETDESC_THROUGH_VTABLE) == widen::getdesc_through_vtable(),
          "SQVFR_MVS_COUNT_GETDESC_*: the state and the counts");

    // ---- A hardware device, where one can be made: the same function? ----
    ComPtr<ID3D11DeviceContext> ch;
    ComPtr<ID3D11Device> dh = make_device(D3D_DRIVER_TYPE_HARDWARE, &ch);
    if (dh) {
        ComPtr<ID3D11Texture2D> hPlain = texture(dh.Get(), W - 1, H, F, 4, RS);
        ComPtr<ID3D11Texture2D> hWide = texture(dh.Get(), W, H, F, 4, RS);
        void* const hFn = hPlain ? slot_of(hPlain.Get(), 10) : nullptr;
        SqvfrTextureWidened info = {};
        D3D11_TEXTURE2D_DESC a = {}, b = {};
        DXGI_SURFACE_DESC sd = {};
        if (hWide) {
            hWide->GetDesc(&a);
            reinterpret_cast<GetDescFn>(hFn)(hWide.Get(), &b);
            ComPtr<IDXGISurface> surface;
            if (SUCCEEDED(hWide.As(&surface)) && surface)
                surface->GetDesc(&sd);
        }
        std::snprintf(what, sizeof(what), "a hardware device: its textures' GetDesc %s WARP's (%p); widened %s, through the "
                                          "vtable %u, a cached pointer %u, IDXGISurface %u (asked %u)",
                      hFn == reinterpret_cast<void*>(cachedGetDesc) ? "is" : "is NOT", hFn,
                      hWide && sqvfr::texture_widened(&host, hWide.Get(), info) ? "yes" : "NO", a.Width, b.Width, sd.Width,
                      W);
        check(hWide && hFn == reinterpret_cast<void*>(cachedGetDesc) && a.Width == W && b.Width == W &&
                  (sd.Width == 0 || sd.Width == W),
              what);
    } else {
        std::printf("note: no hardware D3D11 device here: the hardware check skipped\n");
    }
    check(sqvfr::texture_widen(&host, nullptr), "the rule cleared");
    return test_result();
}
