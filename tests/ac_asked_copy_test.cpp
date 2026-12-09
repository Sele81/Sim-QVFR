// Assetto Corsa's mod: its asked-size copies of widened multisampled textures (src/games/ac/mod_asked_copy.h), on WARP,
// for the game's shaders the core never saw made (no twin can exist for them). Checked: the copy is per-sample exact for
// R16G16B16A16_FLOAT x4, R8_UNORM x4 and a D32 depth x4 read through R32_FLOAT (every sample of every texel of the asked
// part equals the widened source's; the copy is the asked size, the room isn't in it); a shader with the game's PS_361
// pattern (GetDimensions on a Texture2DMS x TEXCOORD, then Load) drawing a full-screen pass from a widened depth reads it
// squeezed, and with the copy bound its output is byte-identical to the same pass on a depth made at the asked size; the
// game's immediate-context state is exactly as it was after a copy (a snapshot of every stage's bindings compared); a
// copy is reused until its source is written (written, all_written), then made again with the new contents; no
// reference on the source is held; a stencil-plane or integer view isn't copied (said); GPU timing comes back; release
// (a session's end) lets every copy go.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "games/ac/mod_asked_copy.h"
#include "test_util.h"

using Microsoft::WRL::ComPtr;
using acmod::AskedCopies;

namespace {

constexpr char kShaders[] = R"(
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V VS(uint id : SV_VertexID) {
    float2 uv = float2((id << 1) & 2, id & 2);
    V v;
    v.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0.5, 1);
    v.uv = uv;
    return v;
}
cbuffer Pick : register(b0) { uint pick; uint salt; uint2 pad; }
// A pattern per sample from the integer pixel alone: the same in a widened texture's asked part as in one made at the
// asked size; every sample of a pixel different.
float4 PatternColour(V v, uint s : SV_SampleIndex) : SV_Target {
    uint2 p = uint2(v.pos.xy);
    return float4(frac(p.x * 0.0137 + s * 0.21 + salt * 0.1), frac(p.y * 0.0291 + s * 0.13),
                  frac((p.x ^ p.y) * 0.003 + s * 0.37), 0.25 + 0.25 * s);
}
float PatternDepth(V v, uint s : SV_SampleIndex) : SV_Depth {
    uint2 p = uint2(v.pos.xy);
    return frac(p.x * 0.00731 + p.y * 0.00117 + s * 0.173 + salt * 0.05) * 0.9 + 0.05;
}
Texture2DMS<float4> ms : register(t0);
float4 Dump(V v) : SV_Target { return ms.Load(int2(v.pos.xy), pick); }
// The game's PS_361: the multisampled depth's size times TEXCOORD, then Load.
Texture2DMS<float> depthMs : register(t0);
float Reader(V v) : SV_Target {
    uint w, h, s;
    depthMs.GetDimensions(w, h, s);
    return depthMs.Load(int2(float2(w, h) * v.uv), 0);
}
// Custom Shaders Patch's region reader (its PS_14264): the size from its constants (the game feeds it), the samples
// averaged.
cbuffer cbData : register(b10) { float4 gRegion; float2 gSize; };
float RegionReader(V v) : SV_Target {
    int2 p = int2((v.uv * gRegion.zw + gRegion.xy) * gSize);
    return (depthMs.Load(p, 0) + depthMs.Load(p, 1) + depthMs.Load(p, 2) + depthMs.Load(p, 3)) * 0.25;
}
)";

ComPtr<ID3DBlob> compile(const char* entry, const char* profile) {
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(kShaders, sizeof(kShaders) - 1, "ac_asked_copy_test", nullptr, nullptr, entry, profile, 0, 0,
                          &code, &errors))) {
        if (errors)
            std::printf("%s\n", static_cast<const char*>(errors->GetBufferPointer()));
        return nullptr;
    }
    return code;
}

struct Gpu {
    ComPtr<ID3D11Device> d;
    ComPtr<ID3D11DeviceContext> c;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> colour, depth, dump, reader, region;
    ComPtr<ID3D11Buffer> pick, regionCb;
    ComPtr<ID3D11DepthStencilState> always;

    bool make() {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr,
                                     &c)))
            return false;
        auto v = compile("VS", "vs_4_1"), pc = compile("PatternColour", "ps_4_1"), pd = compile("PatternDepth", "ps_4_1"),
             du = compile("Dump", "ps_4_1"), re = compile("Reader", "ps_4_1"), rr = compile("RegionReader", "ps_4_1");
        if (!v || !pc || !pd || !du || !re || !rr)
            return false;
        D3D11_BUFFER_DESC bd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        D3D11_BUFFER_DESC rb = {32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        D3D11_DEPTH_STENCIL_DESC dd = {};
        dd.DepthEnable = TRUE;
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
        return SUCCEEDED(d->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs)) &&
               SUCCEEDED(d->CreatePixelShader(pc->GetBufferPointer(), pc->GetBufferSize(), nullptr, &colour)) &&
               SUCCEEDED(d->CreatePixelShader(pd->GetBufferPointer(), pd->GetBufferSize(), nullptr, &depth)) &&
               SUCCEEDED(d->CreatePixelShader(du->GetBufferPointer(), du->GetBufferSize(), nullptr, &dump)) &&
               SUCCEEDED(d->CreatePixelShader(re->GetBufferPointer(), re->GetBufferSize(), nullptr, &reader)) &&
               SUCCEEDED(d->CreatePixelShader(rr->GetBufferPointer(), rr->GetBufferSize(), nullptr, &region)) &&
               SUCCEEDED(d->CreateBuffer(&bd, nullptr, &pick)) && SUCCEEDED(d->CreateBuffer(&rb, nullptr, &regionCb)) &&
               SUCCEEDED(d->CreateDepthStencilState(&dd, &always));
    }
    void set_pick(uint32_t sample, uint32_t salt) {
        const uint32_t v[4] = {sample, salt, 0, 0};
        c->UpdateSubresource(pick.Get(), 0, nullptr, v, 0, 0);
    }
    void full_screen(UINT w, UINT h) {
        const D3D11_VIEWPORT vp = {0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        c->RSSetViewports(1, &vp);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->IASetInputLayout(nullptr);
        c->VSSetShader(vs.Get(), nullptr, 0);
        c->Draw(3, 0);
    }
    // A multisampled texture of `w` x `h` with the pattern in every sample (salt varies it).
    struct Ms {
        ComPtr<ID3D11Texture2D> t;
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11DepthStencilView> dsv;
    };
    Ms make_ms(UINT w, UINT h, DXGI_FORMAT texture, DXGI_FORMAT view, bool depthTexture) {
        Ms m;
        const UINT bind = D3D11_BIND_SHADER_RESOURCE | (depthTexture ? D3D11_BIND_DEPTH_STENCIL : D3D11_BIND_RENDER_TARGET);
        D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, texture, {4, 0}, D3D11_USAGE_DEFAULT, bind, 0, 0};
        if (FAILED(d->CreateTexture2D(&td, nullptr, &m.t)))
            return {};
        D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
        sd.Format = view;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        if (FAILED(d->CreateShaderResourceView(m.t.Get(), &sd, &m.srv)))
            return {};
        if (depthTexture) {
            D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
            dd.Format = texture == DXGI_FORMAT_R24G8_TYPELESS ? DXGI_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_D32_FLOAT;
            dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
            if (FAILED(d->CreateDepthStencilView(m.t.Get(), &dd, &m.dsv)))
                return {};
        } else {
            D3D11_RENDER_TARGET_VIEW_DESC rd = {};
            rd.Format = view;
            rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
            if (FAILED(d->CreateRenderTargetView(m.t.Get(), &rd, &m.rtv)))
                return {};
        }
        return m;
    }
    void fill(Ms& m, UINT w, UINT h, uint32_t salt) {
        set_pick(0, salt);
        ID3D11Buffer* cb = pick.Get();
        c->PSSetConstantBuffers(0, 1, &cb);
        if (m.dsv) {
            c->OMSetRenderTargets(0, nullptr, m.dsv.Get());
            c->OMSetDepthStencilState(always.Get(), 0);
            c->PSSetShader(depth.Get(), nullptr, 0);
        } else {
            ID3D11RenderTargetView* r = m.rtv.Get();
            c->OMSetRenderTargets(1, &r, nullptr);
            c->PSSetShader(colour.Get(), nullptr, 0);
        }
        full_screen(w, h);
        c->OMSetRenderTargets(0, nullptr, nullptr);
        c->OMSetDepthStencilState(nullptr, 0);
    }
    // Sample `s` of every texel of the view's 0,0 `w` x `h`, as RGBA32F.
    std::vector<float> dump_sample(ID3D11ShaderResourceView* srv, UINT w, UINT h, uint32_t s) {
        D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_RENDER_TARGET, 0, 0};
        ComPtr<ID3D11Texture2D> t;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(d->CreateTexture2D(&td, nullptr, &t)) || FAILED(d->CreateRenderTargetView(t.Get(), nullptr, &rtv)))
            return {};
        set_pick(s, 0);
        ID3D11Buffer* cb = pick.Get();
        c->PSSetConstantBuffers(0, 1, &cb);
        ID3D11RenderTargetView* r = rtv.Get();
        c->OMSetRenderTargets(1, &r, nullptr);
        c->PSSetShader(dump.Get(), nullptr, 0);
        c->PSSetShaderResources(0, 1, &srv);
        full_screen(w, h);
        ID3D11ShaderResourceView* none = nullptr;
        c->PSSetShaderResources(0, 1, &none);
        c->OMSetRenderTargets(0, nullptr, nullptr);
        return read(t.Get(), 16);
    }
    std::vector<float> read(ID3D11Texture2D* t, UINT bytesPerTexel) {
        D3D11_TEXTURE2D_DESC td = {};
        t->GetDesc(&td);
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> s;
        std::vector<float> out;
        if (FAILED(d->CreateTexture2D(&td, nullptr, &s)))
            return out;
        c->CopyResource(s.Get(), t);
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (FAILED(c->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m)))
            return out;
        out.resize(static_cast<size_t>(td.Width) * td.Height * bytesPerTexel / 4);
        for (UINT y = 0; y < td.Height; ++y)
            std::memcpy(reinterpret_cast<uint8_t*>(out.data()) + static_cast<size_t>(y) * td.Width * bytesPerTexel,
                        static_cast<uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch, td.Width * bytesPerTexel);
        c->Unmap(s.Get(), 0);
        return out;
    }
    // The game's PS_361 pass: `depthSrv` read into an R32F of `w` x `h`; its bytes.
    std::vector<float> reader_pass(ID3D11ShaderResourceView* depthSrv, UINT w, UINT h) {
        D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET,
                                   0, 0};
        ComPtr<ID3D11Texture2D> t;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(d->CreateTexture2D(&td, nullptr, &t)) || FAILED(d->CreateRenderTargetView(t.Get(), nullptr, &rtv)))
            return {};
        ID3D11RenderTargetView* r = rtv.Get();
        c->OMSetRenderTargets(1, &r, nullptr);
        c->PSSetShader(reader.Get(), nullptr, 0);
        c->PSSetShaderResources(0, 1, &depthSrv);
        full_screen(w, h);
        ID3D11ShaderResourceView* none = nullptr;
        c->PSSetShaderResources(0, 1, &none);
        c->OMSetRenderTargets(0, nullptr, nullptr);
        return read(t.Get(), 4);
    }
    // CSP's region reader over the eye (`w` x `h`), fed the size `sizeW` x `sizeH`: `depthSrv` read into an R32F.
    std::vector<float> region_pass(ID3D11ShaderResourceView* depthSrv, UINT w, UINT h, UINT sizeW, UINT sizeH) {
        D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET,
                                   0, 0};
        ComPtr<ID3D11Texture2D> t;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(d->CreateTexture2D(&td, nullptr, &t)) || FAILED(d->CreateRenderTargetView(t.Get(), nullptr, &rtv)))
            return {};
        const float k[8] = {0, 0, 1, 1, static_cast<float>(sizeW), static_cast<float>(sizeH), 0, 0};
        c->UpdateSubresource(regionCb.Get(), 0, nullptr, k, 0, 0);
        ID3D11Buffer* cb = regionCb.Get();
        c->PSSetConstantBuffers(10, 1, &cb);
        ID3D11RenderTargetView* r = rtv.Get();
        c->OMSetRenderTargets(1, &r, nullptr);
        c->PSSetShader(region.Get(), nullptr, 0);
        c->PSSetShaderResources(0, 1, &depthSrv);
        full_screen(w, h);
        ID3D11ShaderResourceView* none = nullptr;
        c->PSSetShaderResources(0, 1, &none);
        c->OMSetRenderTargets(0, nullptr, nullptr);
        return read(t.Get(), 4);
    }
};

// Every sample of the asked part: the copy's against the widened source's (exact).
bool samples_equal(Gpu& g, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, UINT w, UINT h, size_t& differ) {
    differ = 0;
    for (uint32_t s = 0; s < 4; ++s) {
        const std::vector<float> x = g.dump_sample(a, w, h, s), y = g.dump_sample(b, w, h, s);
        if (x.empty() || x.size() != y.size())
            return false;
        for (size_t i = 0; i < x.size(); ++i)
            differ += std::memcmp(&x[i], &y[i], sizeof(float)) != 0 ? 1 : 0;
    }
    return differ == 0;
}

// Every binding of the immediate context a copy could touch, as pointers and values (references released at once:
// compared only while the bindings hold them).
struct Snapshot {
    std::vector<const void*> objects;
    std::vector<uint8_t> values;
    static Snapshot take(ID3D11DeviceContext* c) {
        Snapshot s;
        auto add = [&](IUnknown* p) {
            s.objects.push_back(p);
            if (p)
                p->Release();
        };
        auto bytes = [&](const void* p, size_t n) {
            const auto* b = static_cast<const uint8_t*>(p);
            s.values.insert(s.values.end(), b, b + n);
        };
        D3D11_PRIMITIVE_TOPOLOGY topology;
        c->IAGetPrimitiveTopology(&topology);
        bytes(&topology, sizeof(topology));
        ID3D11InputLayout* layout = nullptr;
        c->IAGetInputLayout(&layout);
        add(layout);
        ID3D11Buffer* vbs[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT] = {};
        UINT strides[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT] = {}, offsets[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT] = {};
        c->IAGetVertexBuffers(0, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT, vbs, strides, offsets);
        for (ID3D11Buffer* b : vbs)
            add(b);
        bytes(strides, sizeof(strides));
        bytes(offsets, sizeof(offsets));
        ID3D11Buffer* ib = nullptr;
        DXGI_FORMAT ibFormat = DXGI_FORMAT_UNKNOWN;
        UINT ibOffset = 0;
        c->IAGetIndexBuffer(&ib, &ibFormat, &ibOffset);
        add(ib);
        bytes(&ibFormat, sizeof(ibFormat));
        bytes(&ibOffset, sizeof(ibOffset));
        // The vertex and pixel stages: shader, constant buffers, views, samplers.
        ID3D11VertexShader* vs = nullptr;
        c->VSGetShader(&vs, nullptr, nullptr);
        add(vs);
        ID3D11PixelShader* ps = nullptr;
        c->PSGetShader(&ps, nullptr, nullptr);
        add(ps);
        ID3D11Buffer* cbs[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT] = {};
        c->VSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, cbs);
        for (ID3D11Buffer* b : cbs)
            add(b);
        c->PSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, cbs);
        for (ID3D11Buffer* b : cbs)
            add(b);
        ID3D11ShaderResourceView* srvs[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT] = {};
        c->VSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, srvs);
        for (ID3D11ShaderResourceView* v : srvs)
            add(v);
        c->PSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, srvs);
        for (ID3D11ShaderResourceView* v : srvs)
            add(v);
        ID3D11SamplerState* samplers[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT] = {};
        c->PSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers);
        for (ID3D11SamplerState* p : samplers)
            add(p);
        // The rasterizer.
        ID3D11RasterizerState* rs = nullptr;
        c->RSGetState(&rs);
        add(rs);
        UINT n = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        D3D11_VIEWPORT vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
        c->RSGetViewports(&n, vps);
        bytes(&n, sizeof(n));
        bytes(vps, sizeof(D3D11_VIEWPORT) * n);
        n = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        D3D11_RECT rects[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
        c->RSGetScissorRects(&n, rects);
        bytes(&n, sizeof(n));
        bytes(rects, sizeof(D3D11_RECT) * n);
        // The output merger.
        ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
        ID3D11DepthStencilView* dsv = nullptr;
        c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
        for (ID3D11RenderTargetView* r : rtvs)
            add(r);
        add(dsv);
        ID3D11BlendState* blend = nullptr;
        float factor[4] = {};
        UINT mask = 0;
        c->OMGetBlendState(&blend, factor, &mask);
        add(blend);
        bytes(factor, sizeof(factor));
        bytes(&mask, sizeof(mask));
        ID3D11DepthStencilState* dss = nullptr;
        UINT ref = 0;
        c->OMGetDepthStencilState(&dss, &ref);
        add(dss);
        bytes(&ref, sizeof(ref));
        return s;
    }
    bool operator==(const Snapshot& o) const { return objects == o.objects && values == o.values; }
};

ULONG refs(IUnknown* p) {
    p->AddRef();
    return p->Release();
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    Gpu g;
    check(g.make(), "a WARP device and the test's shaders");
    if (!g.d)
        return test_result();
    const UINT W = 96, H = 64, extra = 72;  // asked 96x64, widened to 168x64 (the room right of the eye)
    AskedCopies copies;
    copies.set_device(g.d.Get());

    // ---- Per-sample exact, three formats ----
    struct Case {
        const char* name;
        DXGI_FORMAT texture, view;
        bool depth;
    } cases[] = {{"R16G16B16A16_FLOAT x4", DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, false},
                 {"R8_UNORM x4", DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM, false},
                 {"D32 x4 (R32_TYPELESS read as R32_FLOAT)", DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT, true}};
    for (const Case& k : cases) {
        Gpu::Ms wide = g.make_ms(W + extra, H, k.texture, k.view, k.depth);
        if (!wide.t) {
            check(false, (std::string("the widened source ") + k.name).c_str());
            continue;
        }
        g.fill(wide, W + extra, H, 0);
        AskedCopies::Outcome outcome = AskedCopies::Outcome::Skipped;
        std::string why;
        const ULONG sourceRefs = refs(wide.t.Get());
        ComPtr<ID3D11ShaderResourceView> copy;
        copy.Attach(copies.get(g.c.Get(), wide.srv.Get(), W, H, outcome, why));
        char what[256];
        std::snprintf(what, sizeof(what), "%s: a copy made (%s)", k.name, why.c_str());
        check(copy && outcome == AskedCopies::Outcome::Copied, what);
        if (!copy)
            continue;
        ComPtr<ID3D11Resource> copyRes;
        copy->GetResource(&copyRes);
        ComPtr<ID3D11Texture2D> copyTex;
        copyRes.As(&copyTex);
        D3D11_TEXTURE2D_DESC cd = {};
        copyTex->GetDesc(&cd);
        D3D11_SHADER_RESOURCE_VIEW_DESC a = {}, b = {};
        copy->GetDesc(&a);
        wide.srv->GetDesc(&b);
        check(cd.Width == W && cd.Height == H && cd.SampleDesc.Count == 4 && cd.Format == k.texture &&
                  a.Format == b.Format && a.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DMS,
              (std::string(k.name) + ": the copy is the asked size (the room not in it), the source's format and "
                                     "samples, the game's view's description")
                  .c_str());
        size_t differ = 0;
        const bool same = samples_equal(g, copy.Get(), wide.srv.Get(), W, H, differ);
        std::snprintf(what, sizeof(what), "%s: every sample of every texel of the asked part equals the source's (%zu "
                                          "differ)",
                      k.name, differ);
        check(same, what);
        check(refs(wide.t.Get()) == sourceRefs, (std::string(k.name) + ": no reference on the source held").c_str());
    }

    // The loop's sources are gone: their copies let go (as a session's end does), so a new texture made at a freed
    // address isn't taken for one of them below (tracks() compares addresses).
    copies.release();
    copies.set_device(g.d.Get());

    // ---- Views it doesn't copy ----
    {
        Gpu::Ms stencil = g.make_ms(W + extra, H, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_X24_TYPELESS_G8_UINT, true);
        Gpu::Ms integer = g.make_ms(W + extra, H, DXGI_FORMAT_R8_TYPELESS, DXGI_FORMAT_R8_UINT, false);
        AskedCopies::Outcome o1 = AskedCopies::Outcome::Copied, o2 = AskedCopies::Outcome::Copied;
        std::string why1, why2;
        ID3D11ShaderResourceView* s1 = stencil.srv ? copies.get(g.c.Get(), stencil.srv.Get(), W, H, o1, why1) : nullptr;
        ID3D11ShaderResourceView* s2 = integer.srv ? copies.get(g.c.Get(), integer.srv.Get(), W, H, o2, why2) : nullptr;
        check(stencil.srv && integer.srv && !s1 && !s2 && o1 == AskedCopies::Outcome::Skipped &&
                  o2 == AskedCopies::Outcome::Skipped && !why1.empty() && !why2.empty(),
              ("a stencil-plane view and an integer view: not copied, said (" + why1 + "; " + why2 + ")").c_str());
    }

    // ---- The game's PS_361 reader from a widened depth: squeezed without the copy, the asked-size run's with it ----
    Gpu::Ms plain = g.make_ms(W, H, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT, true);
    Gpu::Ms wide = g.make_ms(W + extra, H, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT, true);
    check(plain.t && wide.t, "a depth made at the asked size and a widened one, the same scene in both");
    if (!plain.t || !wide.t)
        return test_result();
    g.fill(plain, W, H, 1);
    g.fill(wide, W + extra, H, 1);
    const std::vector<float> stock = g.reader_pass(plain.srv.Get(), W, H);
    const std::vector<float> squeezed = g.reader_pass(wide.srv.Get(), W, H);
    size_t differ = 0;
    for (size_t i = 0; i < stock.size() && i < squeezed.size(); ++i)
        differ += std::memcmp(&stock[i], &squeezed[i], 4) != 0;
    char what[512];
    std::snprintf(what, sizeof(what), "without the copy the reader reads the widened depth squeezed: %zu of %zu texels "
                                      "differ from the asked-size run",
                  differ, stock.size());
    check(!stock.empty() && differ > stock.size() / 4, what);

    // The draw as W0 does it: the game's state bound, the copy made (state restored), its view in the game's slot.
    {
        // The "game's" state around the draw: a scissor, a blend state, a depth state with a reference, samplers, a
        // second view in another slot, a constant buffer, two viewports' worth of values.
        D3D11_RASTERIZER_DESC rd = {};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        rd.ScissorEnable = TRUE;
        ComPtr<ID3D11RasterizerState> rs;
        g.d->CreateRasterizerState(&rd, &rs);
        D3D11_BLEND_DESC bd = {};
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ComPtr<ID3D11BlendState> blend;
        g.d->CreateBlendState(&bd, &blend);
        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        ComPtr<ID3D11SamplerState> sampler;
        g.d->CreateSamplerState(&sd, &sampler);
        D3D11_TEXTURE2D_DESC td = {W, H, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
        ComPtr<ID3D11Texture2D> out;
        ComPtr<ID3D11RenderTargetView> outRtv;
        g.d->CreateTexture2D(&td, nullptr, &out);
        g.d->CreateRenderTargetView(out.Get(), nullptr, &outRtv);
        ID3D11RenderTargetView* r = outRtv.Get();
        g.c->OMSetRenderTargets(1, &r, nullptr);
        const float factor[4] = {0.1f, 0.2f, 0.3f, 0.4f};
        g.c->OMSetBlendState(blend.Get(), factor, 0x0000000f);
        g.c->OMSetDepthStencilState(g.always.Get(), 7);
        g.c->RSSetState(rs.Get());
        const D3D11_RECT scissor = {0, 0, static_cast<LONG>(W), static_cast<LONG>(H)};
        g.c->RSSetScissorRects(1, &scissor);
        const D3D11_VIEWPORT vp = {0, 0, static_cast<float>(W), static_cast<float>(H), 0, 1};
        g.c->RSSetViewports(1, &vp);
        g.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        g.c->VSSetShader(g.vs.Get(), nullptr, 0);
        g.c->PSSetShader(g.reader.Get(), nullptr, 0);
        ID3D11SamplerState* s = sampler.Get();
        g.c->PSSetSamplers(2, 1, &s);
        ID3D11Buffer* cb = g.pick.Get();
        g.c->PSSetConstantBuffers(4, 1, &cb);
        ID3D11ShaderResourceView* views[2] = {wide.srv.Get(), plain.srv.Get()};
        g.c->PSSetShaderResources(0, 1, &views[0]);
        g.c->PSSetShaderResources(5, 1, &views[1]);
        const Snapshot before = Snapshot::take(g.c.Get());
        AskedCopies::Outcome outcome = AskedCopies::Outcome::Skipped;
        std::string why;
        ComPtr<ID3D11ShaderResourceView> copy;
        copy.Attach(copies.get(g.c.Get(), wide.srv.Get(), W, H, outcome, why));
        const Snapshot after = Snapshot::take(g.c.Get());
        check(copy && outcome == AskedCopies::Outcome::Copied && before == after,
              "a copy made inside the game's draw: the immediate context's state exactly as it was (every stage's "
              "shader, views, buffers, samplers, rasterizer, viewport, scissor, targets, blend, depth state compared)");
        ID3D11ShaderResourceView* bound = copy.Get();
        g.c->PSSetShaderResources(0, 1, &bound);
        g.c->Draw(3, 0);
        g.c->PSSetShaderResources(0, 1, &views[0]);  // the game's view back (W0's draw_after)
        check(Snapshot::take(g.c.Get()) == before, "after the draw and the game's view put back: the state as it was");
        g.c->OMSetRenderTargets(0, nullptr, nullptr);
        g.c->RSSetState(nullptr);
        g.c->OMSetBlendState(nullptr, nullptr, 0xffffffff);
        g.c->OMSetDepthStencilState(nullptr, 0);
        ID3D11ShaderResourceView* none[6] = {};
        g.c->PSSetShaderResources(0, 6, none);
        const std::vector<float> withCopy = g.read(out.Get(), 4);
        std::snprintf(what, sizeof(what), "with the copy bound the reader's output is byte-identical to the asked-size "
                                          "run's (%zu texels)",
                      withCopy.size());
        check(!withCopy.empty() && withCopy.size() == stock.size() &&
                  std::memcmp(withCopy.data(), stock.data(), stock.size() * 4) == 0,
              what);
    }

    // ---- The stretched copy (ac_depth_copy_fix): a reader the game feeds the REAL width reads the eye exactly ----
    {
        // Two real widths: this test's (168 = 1.75 x 96) and the headset's ratio (4435 / 2595 = 1.709) at 96 wide.
        for (const UINT realW : {W + extra, 164u}) {
            Gpu::Ms w2 = g.make_ms(realW, H, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT, true);
            if (!w2.t) {
                check(false, "a widened depth for the stretch");
                continue;
            }
            g.fill(w2, realW, H, 1);
            const std::vector<float> asked = g.region_pass(plain.srv.Get(), W, H, W, H);  // the unwidened run, fed W
            const std::vector<float> fedReal = g.region_pass(w2.srv.Get(), W, H, realW, H);
            AskedCopies::Outcome o = AskedCopies::Outcome::Skipped;
            std::string why;
            ComPtr<ID3D11ShaderResourceView> stretched;
            stretched.Attach(copies.get(g.c.Get(), w2.srv.Get(), W, H, o, why, realW, H));
            ComPtr<ID3D11Resource> sr;
            D3D11_TEXTURE2D_DESC sd = {};
            if (stretched) {
                stretched->GetResource(&sr);
                ComPtr<ID3D11Texture2D> st;
                sr.As(&st);
                st->GetDesc(&sd);
            }
            const std::vector<float> fixed = stretched ? g.region_pass(stretched.Get(), W, H, realW, H) : std::vector<float>();
            size_t squeezedDiffer = 0;
            for (size_t i = 0; i < asked.size() && i < fedReal.size(); ++i)
                squeezedDiffer += std::memcmp(&asked[i], &fedReal[i], 4) != 0;
            std::snprintf(what, sizeof(what), "real width %u (x%.3f): the region reader fed the real width reads the widened "
                                              "depth squeezed (%zu of %zu texels differ); through W0's stretched copy (%ux%u "
                                              "x%u) its output is %s the asked-size run's, every sample averaged",
                          realW, static_cast<double>(realW) / W, squeezedDiffer, asked.size(), sd.Width, sd.Height,
                          sd.SampleDesc.Count,
                          !fixed.empty() && fixed.size() == asked.size() &&
                                  std::memcmp(fixed.data(), asked.data(), asked.size() * 4) == 0
                              ? "byte-identical to"
                              : "NOT");
            check(!asked.empty() && squeezedDiffer > asked.size() / 4 && stretched && o == AskedCopies::Outcome::Copied &&
                      sd.Width == realW && sd.Height == H && sd.SampleDesc.Count == 4 && fixed.size() == asked.size() &&
                      std::memcmp(fixed.data(), asked.data(), asked.size() * 4) == 0,
                  what);
            // The plain copy of the same view is another copy (the stretched one doesn't stand in for it).
            ComPtr<ID3D11ShaderResourceView> plainCopy;
            plainCopy.Attach(copies.get(g.c.Get(), w2.srv.Get(), W, H, o, why));
            check(plainCopy && plainCopy.Get() != stretched.Get() && o == AskedCopies::Outcome::Copied,
                  "the asked-size copy of the same view: another copy");
        }
        AskedCopies::Outcome o = AskedCopies::Outcome::Skipped;
        std::string why;
        ComPtr<ID3D11ShaderResourceView> smaller;
        smaller.Attach(copies.get(g.c.Get(), wide.srv.Get(), W, H, o, why, W - 1, H));
        check(!smaller && !why.empty(), ("a stretch to less than the eye's part: refused (" + why + ")").c_str());
    }

    // ---- Freshness: reused until written ----
    {
        AskedCopies::Outcome o = AskedCopies::Outcome::Skipped;
        std::string why;
        ComPtr<ID3D11ShaderResourceView> c1;
        c1.Attach(copies.get(g.c.Get(), wide.srv.Get(), W, H, o, why));
        check(c1 && o == AskedCopies::Outcome::Reused, "no write since: the copy reused (nothing drawn)");
        // The source drawn again with other contents, and not said: the copy keeps the old ones (reused).
        g.fill(wide, W + extra, H, 2);
        ComPtr<ID3D11ShaderResourceView> c2;
        c2.Attach(copies.get(g.c.Get(), wide.srv.Get(), W, H, o, why));
        size_t d2 = 0;
        const bool stale = c2 && !samples_equal(g, c2.Get(), wide.srv.Get(), W, H, d2);
        check(o == AskedCopies::Outcome::Reused && stale, "a write not said: reused (the old contents: the owner says)");
        copies.written(wide.t.Get());
        ComPtr<ID3D11ShaderResourceView> c3;
        c3.Attach(copies.get(g.c.Get(), wide.srv.Get(), W, H, o, why));
        size_t d3 = 0;
        check(c3 && o == AskedCopies::Outcome::Copied && samples_equal(g, c3.Get(), wide.srv.Get(), W, H, d3),
              "written(source): copied again, the new contents exact");
        copies.written(plain.t.Get());  // another texture written: this copy stays
        ComPtr<ID3D11ShaderResourceView> c4;
        c4.Attach(copies.get(g.c.Get(), wide.srv.Get(), W, H, o, why));
        check(c4 && o == AskedCopies::Outcome::Reused && copies.tracks(wide.t.Get()) && !copies.tracks(plain.t.Get()),
              "another texture written: reused; tracks its own source only");
        copies.all_written();  // a new frame
        ComPtr<ID3D11ShaderResourceView> c5;
        copies.time_next();
        c5.Attach(copies.get(g.c.Get(), wide.srv.Get(), W, H, o, why));
        check(c5 && o == AskedCopies::Outcome::Copied, "all_written (each frame's start): copied again");
        g.c->Flush();
        for (int i = 0; i < 2000 && !copies.gpu_timings(); ++i) {
            Sleep(1);
            copies.poll(g.c.Get());
        }
        std::snprintf(what, sizeof(what), "the timed copy's GPU time came back (%.4f ms on WARP), CPU issue %.4f ms",
                      copies.last_gpu_ms(), copies.last_issue_ms());
        check(copies.gpu_timings() == 1 && copies.last_gpu_ms() >= 0, what);
    }

    // ---- copy_part: the game's copy between a widened texture and one of the asked size (D3D11 drops it) ----
    {
        // D3D11 itself: CopyResource between the widened depth and one of the asked size changes nothing.
        Gpu::Ms dst = g.make_ms(W, H, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT, true);
        g.fill(dst, W, H, 7);
        g.fill(wide, W + extra, H, 3);
        Gpu::Ms ref = g.make_ms(W, H, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT, true);
        g.fill(ref, W, H, 3);  // what the copy must hold: the same scene drawn at the asked size
        size_t before = 0;
        samples_equal(g, dst.srv.Get(), ref.srv.Get(), W, H, before);
        g.c->CopyResource(dst.t.Get(), wide.t.Get());
        size_t dropped = 0;
        samples_equal(g, dst.srv.Get(), ref.srv.Get(), W, H, dropped);
        std::snprintf(what, sizeof(what), "D3D11 drops a CopyResource from a widened depth into one of the asked size "
                                          "(%zu of %zu sample values still differ, as before it: %zu)",
                      dropped, static_cast<size_t>(W) * H * 4 * 4, before);
        check(dropped == before && dropped > 0, what);
        const Snapshot s0 = Snapshot::take(g.c.Get());
        std::string why;
        const bool ok = copies.copy_part(g.c.Get(), dst.t.Get(), wide.t.Get(), W, H, why);
        size_t differCopy = 0;
        const bool exact = samples_equal(g, dst.srv.Get(), ref.srv.Get(), W, H, differCopy);
        std::snprintf(what, sizeof(what), "copy_part: depth (D32 x4) widened -> asked size, every sample exact (%zu "
                                          "differ; %s), the game's state as it was",
                      differCopy, why.c_str());
        check(ok && exact && Snapshot::take(g.c.Get()) == s0, what);
        // The other way: the asked-size texture into the widened one's eye part (the room left as it was).
        g.fill(wide, W + extra, H, 9);
        g.fill(ref, W, H, 5);
        const bool back = copies.copy_part(g.c.Get(), wide.t.Get(), ref.t.Get(), W, H, why);
        check(back && samples_equal(g, wide.srv.Get(), ref.srv.Get(), W, H, differCopy),
              "copy_part: asked size -> the widened depth's eye part, exact");
        // Colour: RGBA16F x4, widened -> asked size.
        Gpu::Ms wc = g.make_ms(W + extra, H, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, false);
        Gpu::Ms pc = g.make_ms(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, false);
        Gpu::Ms rc = g.make_ms(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, false);
        g.fill(wc, W + extra, H, 4);
        g.fill(rc, W, H, 4);
        const bool colour = copies.copy_part(g.c.Get(), pc.t.Get(), wc.t.Get(), W, H, why);
        check(colour && samples_equal(g, pc.srv.Get(), rc.srv.Get(), W, H, differCopy),
              "copy_part: colour (RGBA16F x4) widened -> asked size, every sample exact");
        // A destination no draw can write (CSP's read-only copy kind, bind SHADER_RESOURCE only): refused, said.
        D3D11_TEXTURE2D_DESC td = {W, H, 1, 1, DXGI_FORMAT_R32_TYPELESS, {4, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_SHADER_RESOURCE, 0, 0};
        ComPtr<ID3D11Texture2D> readOnly;
        g.d->CreateTexture2D(&td, nullptr, &readOnly);
        const bool refused = readOnly && !copies.copy_part(g.c.Get(), readOnly.Get(), wide.t.Get(), W, H, why);
        check(refused && why.find("destination has bind 0x8") != std::string::npos,
              ("copy_part into a shader-read-only texture: refused (" + why + ")").c_str());
    }

    // ---- resolve_part: ResolveSubresource from a widened colour source into an asked-size target ----
    {
        Gpu::Ms wc = g.make_ms(W + extra, H, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, false);
        Gpu::Ms pc = g.make_ms(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, false);
        g.fill(wc, W + extra, H, 6);
        g.fill(pc, W, H, 6);
        D3D11_TEXTURE2D_DESC td = {W, H, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
        ComPtr<ID3D11Texture2D> ours, theirs, dropped;
        g.d->CreateTexture2D(&td, nullptr, &ours);
        g.d->CreateTexture2D(&td, nullptr, &theirs);
        g.d->CreateTexture2D(&td, nullptr, &dropped);
        g.c->ResolveSubresource(theirs.Get(), 0, pc.t.Get(), 0, DXGI_FORMAT_R16G16B16A16_FLOAT);
        g.c->ResolveSubresource(dropped.Get(), 0, wc.t.Get(), 0, DXGI_FORMAT_R16G16B16A16_FLOAT);
        std::string why;
        const Snapshot s0 = Snapshot::take(g.c.Get());
        const bool ok = copies.resolve_part(g.c.Get(), ours.Get(), 0, wc.t.Get(), 0, DXGI_FORMAT_R16G16B16A16_FLOAT, W, H,
                                            why);
        const bool same = Snapshot::take(g.c.Get()) == s0;
        // Read as half floats (8 bytes a texel): the largest difference in the half's units in the last place.
        const std::vector<float> a = g.read(ours.Get(), 8), b = g.read(theirs.Get(), 8), z = g.read(dropped.Get(), 8);
        const auto* ha = reinterpret_cast<const uint16_t*>(a.data());
        const auto* hb = reinterpret_cast<const uint16_t*>(b.data());
        const auto* hz = reinterpret_cast<const uint16_t*>(z.data());
        const size_t halves = a.size() * 2;
        int maxUlp = 0, ownUlp = 0;
        size_t differHalves = 0;
        for (size_t i = 0; i < halves && i < b.size() * 2; ++i) {
            const int d = std::abs(static_cast<int>(ha[i]) - static_cast<int>(hb[i]));
            maxUlp = std::max(maxUlp, d);
            differHalves += d != 0;
            ownUlp = std::max(ownUlp, std::abs(static_cast<int>(hz[i]) - static_cast<int>(hb[i])));
        }
        std::snprintf(what, sizeof(what), "resolve_part: widened RGBA16F x4 -> asked size against ResolveSubresource of "
                                          "the same scene at the asked size: %zu of %zu halves differ, at most %d ulp "
                                          "(%s); WARP's own ResolveSubresource from the widened source (sizes differ: undefined in D3D11, "
                                          "not refused by the runtime) at most %d ulp from it",
                      differHalves, halves, maxUlp, why.c_str(), ownUlp);
        check(ok && same && !a.empty() && a.size() == b.size() && maxUlp <= 1, what);
        std::printf("measured: %s\n", what);
        // No render target: refused, said.
        D3D11_TEXTURE2D_DESC nd = td;
        nd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> notTarget;
        g.d->CreateTexture2D(&nd, nullptr, &notTarget);
        check(notTarget && !copies.resolve_part(g.c.Get(), notTarget.Get(), 0, wc.t.Get(), 0,
                                                DXGI_FORMAT_R16G16B16A16_FLOAT, W, H, why) &&
                  why.find("destination has bind 0x8") != std::string::npos,
              ("resolve_part into a texture with no render target bind: refused (" + why + ")").c_str());
    }

    // ---- A session's end: every copy let go ----
    {
        AskedCopies::Outcome o = AskedCopies::Outcome::Skipped;
        std::string why;
        ID3D11ShaderResourceView* held = copies.get(g.c.Get(), wide.srv.Get(), W, H, o, why);
        check(held && !copies.empty(), "a copy held");
        copies.release();
        const ULONG left = held ? held->Release() : 1;
        check(copies.empty() && left == 0, "release(): the copies let go (the last reference was ours)");
        copies.set_device(g.d.Get());
        ComPtr<ID3D11ShaderResourceView> again;
        again.Attach(copies.get(g.c.Get(), wide.srv.Get(), W, H, o, why));
        size_t d = 0;
        check(again && o == AskedCopies::Outcome::Copied && samples_equal(g, again.Get(), wide.srv.Get(), W, H, d),
              "the next session: made again, exact");
    }
    return test_result();
}
