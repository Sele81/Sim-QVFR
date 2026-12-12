// The sample-scale twin (dxbc::add_sample_scale; the multi-view service's SQVFR_MVS_SAMPLE_SCALE_TWINS, mod_multi_view.hpp
// kMultiViewSampleScaleTwin) and the resource record (dxbc::shader_resources; SQVFR_MVS_SHADER_RESOURCES,
// kMultiViewShaderResources) on synthetic shaders compiled here and on WARP. Checked: the patch on sample_l, sample (its
// implicit gradients), sample_c_lz and gather on a Texture2D, several registers, a shader with no temps; refusals
// (sample_d, the slot declared, no Texture2D sample, a vertex shader); Assetto Corsa's side-pass pattern (a multisampled
// view bound where the shader declares a Texture2D, sampled at TEXCOORD: read as a texture of the REAL width) on a
// WIDENED texture: the original squeezes the eye, the twin with asked / real in its row gives the unwidened result
// exactly, texel for texel (sample and sample_l; gather too but in the eye's last column, which gathers the room's first
// texel); the record's declared and multisampled registers; the service: off, no work and no mark; on, marked and
// twinned at the pixel slot, shaders without the pattern untouched. With SIM_QVFR_AC_SHADER_DUMPS naming a folder of the
// game's dumped shaders (kept local, never in the repository): its side passes convert at slot 9, the depth copy's twin
// on WARP reproduces the unwidened copy exactly, and the post pass that leaves a widened depth bound doesn't declare it.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "engine/dxbc_patch.h"
#include "engine/multi_view_shaders.h"
#include "mod_api/host_services.h"
#include "mod_api/mod_api.h"
#include "mod_api/mod_multi_view.hpp"
#include "test_util.h"

using Microsoft::WRL::ComPtr;
namespace dxbc = simqvfr::dxbc;
namespace mvs = simqvfr::mvs;

namespace {

std::vector<uint8_t> compile(const char* source, const char* entry, const char* profile) {
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(source, std::strlen(source), "sample_scale", nullptr, nullptr, entry, profile, 0, 0, &code,
                          &errors))) {
        if (errors)
            std::printf("compile %s: %s\n", entry, static_cast<const char*>(errors->GetBufferPointer()));
        return {};
    }
    const auto* b = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {b, b + code->GetBufferSize()};
}

// Full-screen: TEXCOORD0 0..1 over the viewport (a pixel's centre / the viewport's size), as the game's side passes.
constexpr char kShaders[] = R"(
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V VS(uint id : SV_VertexID) {
    float2 uv = float2((id << 1) & 2, id & 2);
    V v;
    v.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0.5, 1);
    v.uv = uv;
    return v;
}
// The scene: a pattern by pixel, different in every texel (drawn at the eye's viewport into the multisampled target).
float4 Pattern(V v) : SV_Target {
    float2 p = v.pos.xy;
    float a = frac(p.x * 0.0371 + p.y * 0.0113) + floor(p.y) * 0.001;
    return float4(a, p.x, p.y, 1);
}
Texture2D<float4> src : register(t0);
SamplerState lin : register(s5);
// The game's side pass (its PS 6acbc1cc / 14376b0f's first tap): sample_l at TEXCOORD on a Texture2D.
float4 CopyL(V v) : SV_Target { return src.SampleLevel(lin, v.uv, 0); }
// Implicit gradients (sample), and a gather.
float4 CopyImplicit(V v) : SV_Target { return src.Sample(lin, v.uv); }
float4 CopyGather(V v) : SV_Target { return src.GatherRed(lin, v.uv); }
// No temps at all: the address straight from the input to the output's sample.
// Two registers sampled, a cube beside them (candidate 3's shape), the second at offsets in UV.
Texture2D<float2> mask : register(t1);
TextureCube<float4> cube : register(t13);
SamplerState clampS : register(s8);
float4 Two(V v) : SV_Target {
    float4 c = src.SampleLevel(lin, v.uv, 0);
    float2 m = 0;
    [unroll] for (int i = 0; i < 4; ++i) m += mask.SampleLevel(clampS, v.uv + float2(i, -i) * 0.005, 0);
    return c * m.x + cube.SampleLevel(lin, float3(v.uv, 1), 0) * m.y;
}
Texture2D<float> depthTex : register(t2);
SamplerComparisonState cmp : register(s1);
float Compare(V v) : SV_Target { return depthTex.SampleCmpLevelZero(cmp, v.uv, 0.5); }
float4 Grad(V v) : SV_Target { return src.SampleGrad(lin, v.uv, ddx(v.uv), ddy(v.uv)); }
cbuffer Used : register(b12) { float4 used; };
float4 SlotUsed(V v) : SV_Target { return src.SampleLevel(lin, v.uv, 0) * used; }
float4 LoadOnly(V v) : SV_Target { return src.Load(int3(v.pos.xy, 0)); }
Texture2DMS<float4> ms : register(t3);
float4 MsLoad(V v) : SV_Target { return ms.Load(int2(v.pos.xy), 0) + src.Load(int3(0, 0, 0)); }
// Declares t0 alone (candidate 2's shape: whatever the game leaves bound at t1 isn't read).
float4 OnlyT0(V v) : SV_Target { return src.SampleLevel(lin, v.uv, 0) * 45; }
)";

bool bit(const uint32_t (&m)[4], uint32_t t) { return ((m[t / 32] >> (t % 32)) & 1) != 0; }

struct Gpu {
    ComPtr<ID3D11Device> d;
    ComPtr<ID3D11DeviceContext> c;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11SamplerState> linear;
    ComPtr<ID3D11RasterizerState> noCull;  // the game's full-screen triangle winds the other way
    bool make(const std::vector<uint8_t>& vsCode = {}) {
        D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &c);
        const auto v = vsCode.empty() ? compile(kShaders, "VS", "vs_5_0") : vsCode;
        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        return d && !v.empty() && SUCCEEDED(d->CreateVertexShader(v.data(), v.size(), nullptr, &vs)) &&
               SUCCEEDED(d->CreateSamplerState(&sd, &linear)) && make_rasterizer();
    }
    bool make_rasterizer() {
        D3D11_RASTERIZER_DESC rd = {};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        return SUCCEEDED(d->CreateRasterizerState(&rd, &noCull));
    }
    ComPtr<ID3D11PixelShader> ps(const std::vector<uint8_t>& code) {
        ComPtr<ID3D11PixelShader> p;
        if (!code.empty())
            d->CreatePixelShader(code.data(), code.size(), nullptr, &p);
        return p;
    }
    struct Target {
        ComPtr<ID3D11Texture2D> t;
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11ShaderResourceView> srv;
    };
    Target target(UINT w, UINT h, DXGI_FORMAT f, UINT samples) {
        Target r;
        D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, f, {samples, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
        if (SUCCEEDED(d->CreateTexture2D(&td, nullptr, &r.t))) {
            d->CreateRenderTargetView(r.t.Get(), nullptr, &r.rtv);
            d->CreateShaderResourceView(r.t.Get(), nullptr, &r.srv);  // a Texture2DMS view of a multisampled one
        }
        return r;
    }
    void draw(ID3D11RenderTargetView* rtv, UINT vw, UINT vh, ID3D11PixelShader* p, ID3D11ShaderResourceView* srv = nullptr,
              ID3D11Buffer* cb = nullptr, UINT cbSlot = 12) {
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->RSSetState(noCull.Get());
        c->VSSetShader(vs.Get(), nullptr, 0);
        c->PSSetShader(p, nullptr, 0);
        c->PSSetShaderResources(0, 1, &srv);
        ID3D11SamplerState* s = linear.Get();
        c->PSSetSamplers(5, 1, &s);
        c->PSSetConstantBuffers(cbSlot, 1, &cb);
        const D3D11_VIEWPORT v = {0, 0, static_cast<float>(vw), static_cast<float>(vh), 0, 1};
        c->RSSetViewports(1, &v);
        c->OMSetRenderTargets(1, &rtv, nullptr);
        c->Draw(3, 0);
        ID3D11ShaderResourceView* none = nullptr;
        c->PSSetShaderResources(0, 1, &none);
        c->OMSetRenderTargets(0, nullptr, nullptr);
    }
    std::vector<float> read(ID3D11Texture2D* t, UINT texelFloats) {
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
        out.resize(static_cast<size_t>(td.Width) * td.Height * texelFloats);
        for (UINT y = 0; y < td.Height; ++y)
            std::memcpy(out.data() + static_cast<size_t>(y) * td.Width * texelFloats,
                        static_cast<uint8_t*>(m.pData) + y * m.RowPitch, td.Width * texelFloats * 4);
        c->Unmap(s.Get(), 0);
        return out;
    }
    // The pixel slot's buffer: register `reg` read at asked / real.
    ComPtr<ID3D11Buffer> scale_buffer(UINT reg, UINT askedW, UINT askedH, UINT w, UINT h) {
        sqvfr::MultiViewPixelConstantsScaled k = {};
        sqvfr::multi_view_sample_scale(k, reg, askedW, askedH, w, h);
        D3D11_BUFFER_DESC bd = {sizeof(k), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        D3D11_SUBRESOURCE_DATA init = {&k, 0, 0};
        ComPtr<ID3D11Buffer> b;
        d->CreateBuffer(&bd, &init, &b);
        return b;
    }
};

std::vector<uint8_t> file_bytes(const std::wstring& path) {
    const std::string s = read_text(path);
    return {s.begin(), s.end()};
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    const auto copyL = compile(kShaders, "CopyL", "ps_5_0"), implicit = compile(kShaders, "CopyImplicit", "ps_5_0"),
               gather = compile(kShaders, "CopyGather", "ps_5_0"), two = compile(kShaders, "Two", "ps_5_0"),
               compare = compile(kShaders, "Compare", "ps_5_0"), grad = compile(kShaders, "Grad", "ps_5_0"),
               slotUsed = compile(kShaders, "SlotUsed", "ps_5_0"), loadOnly = compile(kShaders, "LoadOnly", "ps_5_0"),
               msLoad = compile(kShaders, "MsLoad", "ps_5_0"), onlyT0 = compile(kShaders, "OnlyT0", "ps_5_0"),
               copyL41 = compile(kShaders, "CopyL", "ps_4_1"), vs = compile(kShaders, "VS", "vs_5_0");
    check(!copyL.empty() && !implicit.empty() && !gather.empty() && !two.empty() && !compare.empty() && !grad.empty() &&
              !slotUsed.empty() && !loadOnly.empty() && !msLoad.empty() && !onlyT0.empty() && !copyL41.empty() &&
              !vs.empty(),
          "the synthetic shaders compiled");

    // ---- The patch ----
    const dxbc::SampleScale l = dxbc::add_sample_scale(copyL.data(), copyL.size());
    const dxbc::SampleScale i = dxbc::add_sample_scale(implicit.data(), implicit.size());
    const dxbc::SampleScale g = dxbc::add_sample_scale(gather.data(), gather.size());
    const dxbc::SampleScale t = dxbc::add_sample_scale(two.data(), two.size());
    const dxbc::SampleScale c = dxbc::add_sample_scale(compare.data(), compare.size());
    const dxbc::SampleScale l41 = dxbc::add_sample_scale(copyL41.data(), copyL41.size());
    char what[320];
    std::snprintf(what, sizeof(what), "converted: sample_l (%d, t0, rows %u), sample (%d), gather (%d), two registers "
                                      "(%d samples, registers 0x%x: the cube left alone), sample_c_lz (%d, t2), ps_4_1 (%d)",
                  l.samples, l.rows, i.samples, g.samples, t.samples, t.registers[0], c.samples, l41.samples);
    check(!l.bytecode.empty() && l.samples == 1 && l.registers[0] == 0x1 && l.rows == 133 && !i.bytecode.empty() &&
              !g.bytecode.empty() && !t.bytecode.empty() && t.samples == 5 && t.registers[0] == 0x3 &&
              !c.bytecode.empty() && c.registers[0] == 0x4 && !l41.bytecode.empty() &&
              dxbc::checksum_ok(l.bytecode.data(), l.bytecode.size()),
          what);
    const dxbc::SampleScale gr = dxbc::add_sample_scale(grad.data(), grad.size());
    const dxbc::SampleScale used = dxbc::add_sample_scale(slotUsed.data(), slotUsed.size());
    const dxbc::SampleScale lo = dxbc::add_sample_scale(loadOnly.data(), loadOnly.size());
    const dxbc::SampleScale msl = dxbc::add_sample_scale(msLoad.data(), msLoad.size());
    const dxbc::SampleScale vsR = dxbc::add_sample_scale(vs.data(), vs.size());
    check(gr.bytecode.empty() && gr.error == "sample_d on a Texture2D (explicit gradients not scaled)" &&
              used.bytecode.empty() && used.samples == 1 && used.error == "the remap's constant buffer slot is in use" &&
              lo.bytecode.empty() && lo.error == "no sample on a Texture2D" && msl.bytecode.empty() &&
              msl.samples == 0 && vsR.bytecode.empty() && vsR.error == "not a pixel shader",
          "refused: sample_d; the pixel slot declared (the pattern still found); loads alone; a multisampled load; a "
          "vertex shader");
    dxbc::SampleScaleOptions at9;
    at9.cbSlot = 9;
    check(!dxbc::add_sample_scale(slotUsed.data(), slotUsed.size(), at9).bytecode.empty(),
          "at another slot (9, Assetto Corsa's) the same shader converts");

    // The resource record.
    const dxbc::ShaderResources rTwo = dxbc::shader_resources(two.data(), two.size()),
                                rMs = dxbc::shader_resources(msLoad.data(), msLoad.size()),
                                rOnly = dxbc::shader_resources(onlyT0.data(), onlyT0.size()),
                                rVs = dxbc::shader_resources(vs.data(), vs.size());
    check(rTwo.ok && rTwo.declared[0] == ((1u << 0) | (1u << 1) | (1u << 13)) && rTwo.multisampled[0] == 0 && rMs.ok &&
              rMs.declared[0] == 0x9 && rMs.multisampled[0] == 0x8 && rOnly.ok && rOnly.declared[0] == 0x1 &&
              !bit(rOnly.declared, 1) && rVs.ok && rVs.declared[0] == 0,
          "the resource record: t0, t1, t13 declared (no MS); t0 and the MS t3; t0 alone (t1 not declared); a vertex "
          "shader with none");

    // ---- On WARP: a multisampled view bound where the shader declares a Texture2D ----
    Gpu gpu;
    check(gpu.make(), "a WARP device");
    const UINT W = 96, H = 64, E = 80;  // the eye, and the room beside it
    const auto pattern = gpu.ps(compile(kShaders, "Pattern", "ps_5_0"));
    check(pattern != nullptr, "the pattern shader");
    Gpu::Target plain = gpu.target(W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, 4),
                wide = gpu.target(W + E, H, DXGI_FORMAT_R32G32B32A32_FLOAT, 4);
    const float roomColour[4] = {7, 7, 7, 7};  // the room as the game's clear leaves it (finite)
    gpu.c->ClearRenderTargetView(plain.rtv.Get(), roomColour);
    gpu.c->ClearRenderTargetView(wide.rtv.Get(), roomColour);
    gpu.draw(plain.rtv.Get(), W, H, pattern.Get());
    gpu.draw(wide.rtv.Get(), W, H, pattern.Get());
    const ComPtr<ID3D11Buffer> rows = gpu.scale_buffer(0, W, H, W + E, H);
    const auto run = [&](const std::vector<uint8_t>& game, const std::vector<uint8_t>& twinCode, std::vector<float>& ref,
                         std::vector<float>& squeezed, std::vector<float>& twinned) {
        const auto original = gpu.ps(game), twin = gpu.ps(twinCode);
        Gpu::Target out = gpu.target(W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, 1);
        if (!original || !twin || !out.rtv)
            return false;
        gpu.draw(out.rtv.Get(), W, H, original.Get(), plain.srv.Get());
        ref = gpu.read(out.t.Get(), 4);
        gpu.draw(out.rtv.Get(), W, H, original.Get(), wide.srv.Get());
        squeezed = gpu.read(out.t.Get(), 4);
        gpu.draw(out.rtv.Get(), W, H, twin.Get(), wide.srv.Get(), rows.Get());
        twinned = gpu.read(out.t.Get(), 4);
        return !ref.empty() && ref.size() == squeezed.size() && ref.size() == twinned.size();
    };
    const auto differing = [](const std::vector<float>& a, const std::vector<float>& b) {
        size_t n = 0;
        for (size_t k = 0; k < a.size() && k < b.size(); ++k)
            n += a[k] != b[k];
        return n;
    };
    std::vector<float> ref, squeezed, twinned;
    check(run(copyL, l.bytecode, ref, squeezed, twinned), "sample_l: the game's pass and its twin drawn");
    std::snprintf(what, sizeof(what), "sample_l on the widened texture: the game's shader differs at %zu of %zu values "
                                      "(it maps UV over the real width: squeezed); the twin at %zu",
                  differing(ref, squeezed), ref.size(), differing(ref, twinned));
    check(differing(ref, squeezed) > ref.size() / 2 && twinned == ref, what);
    check(run(implicit, i.bytecode, ref, squeezed, twinned) && differing(ref, squeezed) > ref.size() / 2 && twinned == ref,
          "sample (implicit gradients): the twin gives the unwidened result exactly");
    check(run(copyL41, l41.bytecode, ref, squeezed, twinned) && twinned == ref, "ps_4_1: the same, exactly");
    // A gather returns the 2x2 texels around the address: in the eye's last column that quad reaches the room's first
    // texel (the unwidened texture clamps to its own last column): everywhere else exact.
    check(run(gather, g.bytecode, ref, squeezed, twinned), "gather: drawn");
    size_t gatherOff = 0, gatherOffEdge = 0;
    for (UINT y = 0; y < H; ++y)
        for (UINT x = 0; x < W; ++x)
            for (UINT k = 0; k < 4; ++k) {
                const size_t at = (static_cast<size_t>(y) * W + x) * 4 + k;
                if (ref[at] != twinned[at])
                    (x == W - 1 ? gatherOffEdge : gatherOff) += 1;
            }
    std::snprintf(what, sizeof(what), "gather: the twin exact but in the eye's last column (%zu values off there, %zu "
                                      "elsewhere)",
                  gatherOffEdge, gatherOff);
    check(gatherOff == 0 && gatherOffEdge > 0, what);
    // Scale 1 in the row (no repair): the twin is the game's shader.
    {
        const ComPtr<ID3D11Buffer> ones = gpu.scale_buffer(0, 1, 1, 1, 1);
        const auto twin = gpu.ps(l.bytecode), original = gpu.ps(copyL);
        Gpu::Target out = gpu.target(W, H, DXGI_FORMAT_R32G32B32A32_FLOAT, 1);
        gpu.draw(out.rtv.Get(), W, H, original.Get(), wide.srv.Get());
        const std::vector<float> a = gpu.read(out.t.Get(), 4);
        gpu.draw(out.rtv.Get(), W, H, twin.Get(), wide.srv.Get(), ones.Get());
        const std::vector<float> b = gpu.read(out.t.Get(), 4);
        check(!a.empty() && a == b, "rows of 1 (a buffer as default-made): the twin draws exactly what the game's does");
    }

    // ---- The service ----
    const SqvfrHost& host = simqvfr::mod_api::host_table();
    mvs::mvr_probe_install(nullptr, true);
    ComPtr<ID3D11Device> d;
    D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, nullptr);
    struct Seen {
        bool mark = false, twin = false, record = false;
        sqvfr::MultiViewShaderResources resources;
    };
    const auto made = [&](const std::vector<uint8_t>& code) {
        Seen s;
        ComPtr<ID3D11PixelShader> p;
        if (!d || FAILED(d->CreatePixelShader(code.data(), code.size(), nullptr, &p)))
            return s;
        uint32_t regs[4] = {};
        UINT size = sizeof(regs);
        s.mark = SUCCEEDED(p->GetPrivateData(sqvfr::kMultiViewSampleScaleRegisters, &size, regs)) && regs[0];
        IUnknown* u = nullptr;
        UINT us = sizeof(u);
        s.twin = SUCCEEDED(p->GetPrivateData(sqvfr::kMultiViewSampleScaleTwin, &us, &u)) && u;
        if (u)
            u->Release();
        UINT rs = sizeof(s.resources);
        s.record = SUCCEEDED(p->GetPrivateData(sqvfr::kMultiViewShaderResources, &rs, &s.resources)) &&
                   rs == sizeof(s.resources);
        return s;
    };
    Seen off = made(copyL);
    check(!off.mark && !off.twin && !off.record && host.multi_view_shaders_count(SQVFR_MVS_COUNT_SAMPLE_SCALE_SHADERS) == 0 &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_SHADER_RESOURCES) == 0,
          "SQVFR_MVS_SAMPLE_SCALE_TWINS and SQVFR_MVS_SHADER_RESOURCES off (the default): no mark, no twin, no record, no "
          "work");
    host.multi_view_shaders_option(SQVFR_MVS_SAMPLE_SCALE_TWINS, 1);
    const Seen on = made(copyL);
    check(on.mark && on.twin && !on.record, "twins on: the sample_l copy marked with t0 and given its sample-scale twin "
                                            "(no record: that option still off)");
    const Seen lo2 = made(loadOnly), used2 = made(slotUsed);
    check(!lo2.mark && !lo2.twin && used2.mark && !used2.twin,
          "a shader that only loads: neither; one declaring the pixel slot: marked, no twin");
    check(host.multi_view_shaders_count(SQVFR_MVS_COUNT_SAMPLE_SCALE_SHADERS) == 2 &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_SAMPLE_SCALE_TWINS) == 1,
          "the counts: 2 shaders sampling a Texture2D, 1 twinned");
    host.multi_view_shaders_option(SQVFR_MVS_SHADER_RESOURCES, 1);
    const Seen rec = made(onlyT0);
    check(rec.record && rec.resources.size == sizeof(rec.resources) && rec.resources.declared[0] == 0x1 &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_SHADER_RESOURCES) == 1,
          "records on: a shader carries the registers it declares (t0 alone)");
    std::string why;
    int samples = 0;
    check(mvs::mvr_sample_scale_twin_code(copyL.data(), copyL.size(), &why, &samples) == l.bytecode && samples == 1,
          "the service's twin is the converter's at the default slot, byte for byte");
    host.multi_view_shaders_option(SQVFR_MVS_SAMPLE_SCALE_TWINS, 0);
    host.multi_view_shaders_option(SQVFR_MVS_SHADER_RESOURCES, 0);
    const Seen offAgain = made(two);
    check(!offAgain.mark && !offAgain.twin && !offAgain.record, "both off again: nothing on a new shader");

    // The game's own dumps, where a developer keeps them (never in the repository): SIM_QVFR_AC_SHADER_DUMPS names the
    // folder of ps-/vs-<hash>.dxbc (ac_dump_shaders=1). Skipped without it.
    wchar_t folder[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"SIM_QVFR_AC_SHADER_DUMPS", folder, MAX_PATH);
    if (!n || n >= MAX_PATH) {
        std::printf("skip the game's dumps: SIM_QVFR_AC_SHADER_DUMPS not set\n");
        return test_result();
    }
    const std::wstring dir(folder);
    const auto copyPs = file_bytes(dir + L"\\ps-6acbc1cc7c9d0c54.dxbc"), tonePs = file_bytes(dir + L"\\ps-14376b0f08cba78b.dxbc"),
               postPs = file_bytes(dir + L"\\ps-1e3ccbec12f04e48.dxbc"),
               resolvePs = file_bytes(dir + L"\\ps-2852c53ef0bde843.dxbc"),
               sideVs = file_bytes(dir + L"\\vs-90b55ef35605346c.dxbc");
    if (copyPs.empty() || tonePs.empty() || postPs.empty() || resolvePs.empty() || sideVs.empty()) {
        std::printf("skip the game's dumps: the candidates' shaders aren't all there\n");
        return test_result();
    }
    const dxbc::SampleScale gc = dxbc::add_sample_scale(copyPs.data(), copyPs.size(), at9),
                            gt = dxbc::add_sample_scale(tonePs.data(), tonePs.size(), at9),
                            gp = dxbc::add_sample_scale(postPs.data(), postPs.size(), at9),
                            gr2 = dxbc::add_sample_scale(resolvePs.data(), resolvePs.size(), at9);
    std::snprintf(what, sizeof(what), "the game's side passes at slot 9: the depth copy %d sample (registers 0x%x), the "
                                      "tone pass %d (0x%x); the post %d; the resolve %d (%s)",
                  gc.samples, gc.registers[0], gt.samples, gt.registers[0], gp.samples, gr2.samples, gr2.error.c_str());
    check(gc.samples == 1 && gc.registers[0] == 0x1 && gt.samples == 2 && gt.registers[0] == 0x3 &&
              gpu.ps(gc.bytecode) != nullptr && gpu.ps(gt.bytecode) != nullptr && gr2.samples == 0,
          what);
    const dxbc::ShaderResources postR = dxbc::shader_resources(postPs.data(), postPs.size()),
                                resolveR = dxbc::shader_resources(resolvePs.data(), resolvePs.size());
    check(postR.ok && postR.declared[0] == 0x1 && resolveR.ok && resolveR.multisampled[0] == 0x1,
          "the game's post pass declares t0 alone (the widened depth it leaves bound at t1 is never read); the resolve "
          "declares t0 multisampled");
    // The game's depth copy on WARP with the game's vertex shader: its twin on the widened depth = the unwidened copy.
    Gpu game;
    check(game.make(sideVs), "WARP with the game's full-screen vertex shader");
    Gpu::Target plainD = game.target(W, H, DXGI_FORMAT_R32_FLOAT, 4), wideD = game.target(W + E, H, DXGI_FORMAT_R32_FLOAT, 4);
    const auto pat = game.ps(compile(kShaders, "Pattern", "ps_5_0"));
    game.c->ClearRenderTargetView(plainD.rtv.Get(), roomColour);
    game.c->ClearRenderTargetView(wideD.rtv.Get(), roomColour);
    game.draw(plainD.rtv.Get(), W, H, pat.Get());
    game.draw(wideD.rtv.Get(), W, H, pat.Get());
    const auto original = game.ps(copyPs), twin = game.ps(gc.bytecode);
    const ComPtr<ID3D11Buffer> rows9 = game.scale_buffer(0, W, H, W + E, H);
    Gpu::Target out = game.target(W, H, DXGI_FORMAT_R32_FLOAT, 1);
    game.draw(out.rtv.Get(), W, H, original.Get(), plainD.srv.Get());
    const std::vector<float> gref = game.read(out.t.Get(), 1);
    game.draw(out.rtv.Get(), W, H, original.Get(), wideD.srv.Get());
    const std::vector<float> gsq = game.read(out.t.Get(), 1);
    game.draw(out.rtv.Get(), W, H, twin.Get(), wideD.srv.Get(), rows9.Get(), 9);
    const std::vector<float> gtw = game.read(out.t.Get(), 1);
    std::snprintf(what, sizeof(what), "the game's depth copy (PS 6acbc1cc, VS 90b55ef3) on a widened depth: squeezed at "
                                      "%zu of %zu texels; its twin at slot 9 off at %zu",
                  differing(gref, gsq), gref.size(), differing(gref, gtw));
    check(!gref.empty() && differing(gref, gsq) > gref.size() / 2 && gtw == gref, what);
    return test_result();
}
