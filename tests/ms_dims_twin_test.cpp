// The MS-dims twin (dxbc::add_ms_dims; the multi-view service's SQVFR_MVS_MS_DIMS_TWINS, mod_multi_view.hpp
// kMultiViewMsDimsTwin) on synthetic pixel shaders compiled here and on WARP. Checked: the patch on resinfo_uint, float
// resinfo and resinfo_rcpFloat on a Texture2DMS, other swizzles, a Texture2DMSArray, refusals (a non-multisampled
// texture's resinfo is no pattern; the slot declared; not a pixel shader); Assetto Corsa's depth-copy pattern (resinfo_uint
// x TEXCOORD, ftoi, ldms: its PS_361) reading a WIDENED multisampled depth: the original squashes the eye, the twin with
// the asked size in its row reproduces the unwidened result exactly; the service: off, no work and no mark; on, the
// pattern marked and twinned at the pixel slot, shaders without it untouched.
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
    if (FAILED(D3DCompile(source, std::strlen(source), "ms_dims", nullptr, nullptr, entry, profile, 0, 0, &code, &errors))) {
        if (errors)
            std::printf("compile %s: %s\n", entry, static_cast<const char*>(errors->GetBufferPointer()));
        return {};
    }
    const auto* b = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {b, b + code->GetBufferSize()};
}

// The shaders. Full-screen: TEXCOORD0 0..1 over the target (the pixel's centre / the target's size).
constexpr char kShaders[] = R"(
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V VS(uint id : SV_VertexID) {
    float2 uv = float2((id << 1) & 2, id & 2);
    V v;
    v.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0.5, 1);
    v.uv = uv;
    return v;
}
// The scene's depth: a pattern by pixel (drawn at the eye's viewport into the multisampled target).
float Pattern(V v) : SV_Target {
    float2 p = v.pos.xy;
    return frac(p.x * 0.0371 + p.y * 0.0113) + floor(p.y) * 0.001;
}
Texture2DMS<float> depth : register(t1);
// Assetto Corsa's depth copy (PS_361_2, ps_4_1): resinfo_uint, utof, times TEXCOORD, ftoi, ldms sample 0.
float Copy(V v) : SV_Target {
    uint w, h, s;
    depth.GetDimensions(w, h, s);
    return depth.Load(int2(float2(w, h) * v.uv), 0);
}
// Float sizes, swizzled the other way round.
Texture2DMS<float4> colour : register(t3);
float4 FloatSwap(V v) : SV_Target {
    float w, h, s;
    colour.GetDimensions(w, h, s);
    return float4(h, w, h * 2, 1);
}
Texture2DMSArray<float4> layers : register(t2);
float4 ArrayDims(V v) : SV_Target {
    uint w, h, e, s;
    layers.GetDimensions(w, h, e, s);
    return float4(w, h, e, s);
}
Texture2D<float4> flat : register(t0);
float4 FlatDims(V v) : SV_Target {
    uint w, h;
    flat.GetDimensions(w, h);
    return float4(w, h, 0, 1);
}
cbuffer Used : register(b12) { float4 used; };
float4 SlotUsed(V v) : SV_Target {
    uint w, h, s;
    colour.GetDimensions(w, h, s);
    return float4(w, h, 0, 1) * used;
}
float4 Plain(V v) : SV_Target { return float4(v.uv, 0, 1); }
)";

// The float variant's resinfo turned into resinfo_rcpFloat (its return type bits), the container signed again: the
// compiler doesn't emit that form from HLSL.
std::vector<uint8_t> as_rcp_float(std::vector<uint8_t> code) {
    if (code.size() < 32)
        return {};
    uint32_t count = 0;
    std::memcpy(&count, code.data() + 28, 4);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t at = 0, cc = 0, len = 0;
        std::memcpy(&at, code.data() + 32 + i * 4, 4);
        std::memcpy(&cc, code.data() + at, 4);
        std::memcpy(&len, code.data() + at + 4, 4);
        if (cc != 0x52444853 && cc != 0x58454853)  // SHDR, SHEX
            continue;
        auto* t = reinterpret_cast<uint32_t*>(code.data() + at + 8);
        const uint32_t n = t[1];
        for (uint32_t k = 2; k < n;) {
            const uint32_t op = t[k] & 0x7ff, l = op == 53 ? t[k + 1] : (t[k] >> 24) & 0x7f;
            if (op == 61)
                t[k] = (t[k] & ~(3u << 11)) | (1u << 11);
            if (!l)
                break;
            k += l;
        }
    }
    dxbc::sign(code);
    return code;
}

struct Gpu {
    ComPtr<ID3D11Device> d;
    ComPtr<ID3D11DeviceContext> c;
    ComPtr<ID3D11VertexShader> vs;
    bool make() {
        D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &c);
        const auto v = compile(kShaders, "VS", "vs_4_1");
        return d && !v.empty() && SUCCEEDED(d->CreateVertexShader(v.data(), v.size(), nullptr, &vs));
    }
    ComPtr<ID3D11PixelShader> ps(const std::vector<uint8_t>& code) {
        ComPtr<ID3D11PixelShader> p;
        if (!code.empty())
            d->CreatePixelShader(code.data(), code.size(), nullptr, &p);
        return p;
    }
    // A W x H x samples R32 texture (typeless MSAA for depth's shape, here a colour target), its RTV and SRV.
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
            d->CreateShaderResourceView(r.t.Get(), nullptr, &r.srv);
        }
        return r;
    }
    void draw(ID3D11RenderTargetView* rtv, UINT vw, UINT vh, ID3D11PixelShader* p, ID3D11ShaderResourceView* srv = nullptr,
              UINT srvSlot = 1, ID3D11Buffer* cb = nullptr, UINT cbSlot = 12) {
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(vs.Get(), nullptr, 0);
        c->PSSetShader(p, nullptr, 0);
        c->PSSetShaderResources(srvSlot, 1, &srv);
        c->PSSetConstantBuffers(cbSlot, 1, &cb);
        const D3D11_VIEWPORT v = {0, 0, static_cast<float>(vw), static_cast<float>(vh), 0, 1};
        c->RSSetViewports(1, &v);
        c->OMSetRenderTargets(1, &rtv, nullptr);
        c->Draw(3, 0);
        ID3D11ShaderResourceView* none = nullptr;
        c->PSSetShaderResources(srvSlot, 1, &none);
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
    ComPtr<ID3D11Buffer> dims_buffer(UINT reg, UINT w, UINT h) {
        sqvfr::MultiViewPixelConstants k = {};
        sqvfr::multi_view_ms_dims(k, reg, w, h);
        D3D11_BUFFER_DESC bd = {sizeof(k), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        D3D11_SUBRESOURCE_DATA init = {&k, 0, 0};
        ComPtr<ID3D11Buffer> b;
        d->CreateBuffer(&bd, &init, &b);
        return b;
    }
};

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    const auto copy = compile(kShaders, "Copy", "ps_4_1"), floatSwap = compile(kShaders, "FloatSwap", "ps_5_0"),
               arrayDims = compile(kShaders, "ArrayDims", "ps_5_0"), flatDims = compile(kShaders, "FlatDims", "ps_5_0"),
               slotUsed = compile(kShaders, "SlotUsed", "ps_5_0"), plain = compile(kShaders, "Plain", "ps_5_0"),
               vs = compile(kShaders, "VS", "vs_5_0");
    check(!copy.empty() && !floatSwap.empty() && !arrayDims.empty() && !flatDims.empty() && !slotUsed.empty() &&
              !plain.empty() && !vs.empty(),
          "the synthetic shaders compiled");
    const auto rcp = as_rcp_float(floatSwap);

    // ---- The patch ----
    const dxbc::MsDims c = dxbc::add_ms_dims(copy.data(), copy.size());
    const dxbc::MsDims f = dxbc::add_ms_dims(floatSwap.data(), floatSwap.size());
    const dxbc::MsDims r = dxbc::add_ms_dims(rcp.data(), rcp.size());
    const dxbc::MsDims a = dxbc::add_ms_dims(arrayDims.data(), arrayDims.size());
    char what[256];
    std::snprintf(what, sizeof(what), "converted: the depth copy (%d resinfo, t1: rows %u), float swapped (%d, t3), "
                                      "rcpFloat (%d), MS array (%d, t2)",
                  c.reads, c.rows, f.reads, r.reads, a.reads);
    check(!c.bytecode.empty() && c.reads == 1 && c.registers[0] == 0x2 && c.rows == 6 && !f.bytecode.empty() &&
              f.registers[0] == 0x8 && !r.bytecode.empty() && !a.bytecode.empty() && a.registers[0] == 0x4 &&
              dxbc::checksum_ok(c.bytecode.data(), c.bytecode.size()),
          what);
    const dxbc::MsDims flatR = dxbc::add_ms_dims(flatDims.data(), flatDims.size());
    const dxbc::MsDims used = dxbc::add_ms_dims(slotUsed.data(), slotUsed.size());
    const dxbc::MsDims plainR = dxbc::add_ms_dims(plain.data(), plain.size());
    const dxbc::MsDims vsR = dxbc::add_ms_dims(vs.data(), vs.size());
    check(flatR.bytecode.empty() && flatR.reads == 0 && flatR.error == "no resinfo on a multisampled texture" &&
              plainR.bytecode.empty() && plainR.reads == 0,
          "no pattern: a non-multisampled texture's resinfo, or no resinfo at all");
    check(used.bytecode.empty() && used.reads == 1 && used.error == "the remap's constant buffer slot is in use" &&
              vsR.bytecode.empty() && vsR.error == "not a pixel shader",
          "refused: the pixel slot declared (the pattern still found); a vertex shader");
    dxbc::MsDimsOptions at9;
    at9.cbSlot = 9;
    const dxbc::MsDims used9 = dxbc::add_ms_dims(slotUsed.data(), slotUsed.size(), at9);
    check(!used9.bytecode.empty(), "at another slot (9, Assetto Corsa's) the same shader converts");

    // ---- On WARP ----
    Gpu g;
    check(g.make(), "a WARP device");
    const UINT W = 96, H = 64, E = 80;  // the eye, and the room beside it
    const auto pattern = g.ps(compile(kShaders, "Pattern", "ps_4_1"));
    const auto copyPs = g.ps(copy), copyTwin = g.ps(c.bytecode);
    check(pattern && copyPs && copyTwin, "the shaders and the twin created");
    // The depth unwidened and widened, the pattern drawn at the eye's viewport 0,0 W x H into each.
    Gpu::Target plainDepth = g.target(W, H, DXGI_FORMAT_R32_FLOAT, 4), wideDepth = g.target(W + E, H, DXGI_FORMAT_R32_FLOAT, 4);
    const float zero[4] = {};
    g.c->ClearRenderTargetView(plainDepth.rtv.Get(), zero);
    g.c->ClearRenderTargetView(wideDepth.rtv.Get(), zero);
    g.draw(plainDepth.rtv.Get(), W, H, pattern.Get());
    g.draw(wideDepth.rtv.Get(), W, H, pattern.Get());
    // The eye-size R32F copy: the game's shader on each, the twin on the widened one with the asked size in t1's row.
    Gpu::Target outPlain = g.target(W, H, DXGI_FORMAT_R32_FLOAT, 1), outWide = g.target(W, H, DXGI_FORMAT_R32_FLOAT, 1),
                outTwin = g.target(W, H, DXGI_FORMAT_R32_FLOAT, 1);
    const ComPtr<ID3D11Buffer> dims = g.dims_buffer(1, W, H);
    g.draw(outPlain.rtv.Get(), W, H, copyPs.Get(), plainDepth.srv.Get());
    g.draw(outWide.rtv.Get(), W, H, copyPs.Get(), wideDepth.srv.Get());
    g.draw(outTwin.rtv.Get(), W, H, copyTwin.Get(), wideDepth.srv.Get(), 1, dims.Get());
    const std::vector<float> ref = g.read(outPlain.t.Get(), 1), squashed = g.read(outWide.t.Get(), 1),
                             twinned = g.read(outTwin.t.Get(), 1);
    size_t differ = 0;
    for (size_t i = 0; i < ref.size() && i < squashed.size(); ++i)
        differ += ref[i] != squashed[i];
    std::snprintf(what, sizeof(what), "the depth copy on the widened depth: the game's shader differs at %zu of %zu texels "
                                      "(it reads W+E wide: squashed)",
                  differ, ref.size());
    check(!ref.empty() && differ > ref.size() / 2, what);
    check(!twinned.empty() && twinned == ref,
          "its MS-dims twin with the asked size: the unwidened result exactly, texel for texel");

    // The float, rcpFloat and array forms: the twin answers the row's size, through the shader's own swizzle.
    {
        Gpu::Target colour = g.target(W + E, H, DXGI_FORMAT_R32G32B32A32_FLOAT, 4);
        Gpu::Target out = g.target(4, 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1);
        const ComPtr<ID3D11Buffer> d3 = g.dims_buffer(3, W, H);
        const auto twin = g.ps(f.bytecode), rcpTwin = g.ps(r.bytecode), original = g.ps(floatSwap);
        g.draw(out.rtv.Get(), 4, 4, original.Get(), colour.srv.Get(), 3, d3.Get());
        const std::vector<float> o = g.read(out.t.Get(), 4);
        g.draw(out.rtv.Get(), 4, 4, twin.Get(), colour.srv.Get(), 3, d3.Get());
        const std::vector<float> t = g.read(out.t.Get(), 4);
        g.draw(out.rtv.Get(), 4, 4, rcpTwin.Get(), colour.srv.Get(), 3, d3.Get());
        const std::vector<float> rc = g.read(out.t.Get(), 4);
        std::snprintf(what, sizeof(what), "float resinfo, swapped: the game's %.0f,%.0f,%.0f; the twin %.0f,%.0f,%.0f; the "
                                          "rcpFloat twin %.5f,%.5f",
                      o.empty() ? 0 : o[0], o.empty() ? 0 : o[1], o.empty() ? 0 : o[2], t.empty() ? 0 : t[0],
                      t.empty() ? 0 : t[1], t.empty() ? 0 : t[2], rc.empty() ? 0 : rc[0], rc.empty() ? 0 : rc[1]);
        check(o.size() >= 3 && t.size() >= 3 && rc.size() >= 2 && o[0] == H && o[1] == W + E && o[2] == 2 * H &&
                  t[0] == H && t[1] == W && t[2] == 2 * H && close_to(rc[0], 1.0 / H, 1e-7) && close_to(rc[1], 1.0 / W, 1e-7),
              what);
        D3D11_TEXTURE2D_DESC ad = {W + E, H, 1, 3, DXGI_FORMAT_R32G32B32A32_FLOAT, {2, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
        ComPtr<ID3D11Texture2D> arr;
        ComPtr<ID3D11ShaderResourceView> arrSrv;
        g.d->CreateTexture2D(&ad, nullptr, &arr);
        if (arr)
            g.d->CreateShaderResourceView(arr.Get(), nullptr, &arrSrv);
        const ComPtr<ID3D11Buffer> d2 = g.dims_buffer(2, W, H);
        const auto arrTwin = g.ps(a.bytecode);
        g.draw(out.rtv.Get(), 4, 4, arrTwin.Get(), arrSrv.Get(), 2, d2.Get());
        const std::vector<float> at = g.read(out.t.Get(), 4);
        check(at.size() >= 4 && at[0] == W && at[1] == H && at[2] == 3 && at[3] == 2,
              "Texture2DMSArray: width and height from the row, the layer and sample counts as the texture says");
    }

    // ---- The service ----
    const SqvfrHost& host = simqvfr::mod_api::host_table();
    mvs::mvr_probe_install(nullptr, true);
    ComPtr<ID3D11Device> d;
    D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, nullptr);
    const auto marked = [&](const std::vector<uint8_t>& code, bool& twin) {
        ComPtr<ID3D11PixelShader> p;
        twin = false;
        if (!d || FAILED(d->CreatePixelShader(code.data(), code.size(), nullptr, &p)))
            return false;
        uint32_t regs[4] = {};
        UINT size = sizeof(regs);
        const bool mark = SUCCEEDED(p->GetPrivateData(sqvfr::kMultiViewMsDimsRegisters, &size, regs)) && regs[0];
        IUnknown* u = nullptr;
        UINT us = sizeof(u);
        twin = SUCCEEDED(p->GetPrivateData(sqvfr::kMultiViewMsDimsTwin, &us, &u)) && u;
        if (u)
            u->Release();
        return mark;
    };
    bool twin = false;
    check(!marked(copy, twin) && !twin && host.multi_view_shaders_count(SQVFR_MVS_COUNT_MS_DIMS_SHADERS) == 0,
          "SQVFR_MVS_MS_DIMS_TWINS off (the default): no mark, no twin, no work");
    host.multi_view_shaders_option(SQVFR_MVS_MS_DIMS_TWINS, 1);
    check(marked(copy, twin) && twin, "on: the depth copy marked with t1 and given its MS-dims twin");
    bool flatTwin = true, plainTwin = true, usedTwin = true;
    check(!marked(flatDims, flatTwin) && !flatTwin && !marked(plain, plainTwin) && !plainTwin,
          "shaders without the pattern: neither mark nor twin");
    check(marked(slotUsed, usedTwin) && !usedTwin,
          "a shader with the pattern declaring the pixel slot: marked, no twin (refused: the slot in use)");
    check(host.multi_view_shaders_count(SQVFR_MVS_COUNT_MS_DIMS_SHADERS) == 2 &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_MS_DIMS_TWINS) == 1,
          "the counts: 2 shaders with the pattern, 1 twinned");
    std::string why;
    int reads = 0;
    check(mvs::mvr_ms_dims_twin_code(copy.data(), copy.size(), &why, &reads) == c.bytecode && reads == 1,
          "the service's twin is the converter's at the default slot, byte for byte");

    // The game's own dumps, where a developer keeps them (never in the repository): SIM_QVFR_AC_PS_DUMPS names the
    // folder of PS_*.dxbc; its PS_361_2 (the depth copy) converts at slot 9 and its twin creates. Skipped without it.
    wchar_t folder[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"SIM_QVFR_AC_PS_DUMPS", folder, MAX_PATH);
    if (!n || n >= MAX_PATH) {
        std::printf("skip the game's dumps: SIM_QVFR_AC_PS_DUMPS not set\n");
    } else {
        const std::string bytes = read_text(std::wstring(folder) + L"\\PS_361_2.dxbc");
        if (bytes.empty()) {
            std::printf("skip the game's dumps: no PS_361_2.dxbc there\n");
        } else {
            const auto* b = reinterpret_cast<const uint8_t*>(bytes.data());
            const dxbc::MsDims m = dxbc::add_ms_dims(b, bytes.size(), at9);
            check(m.reads == 1 && m.registers[0] == 0x2 && g.ps(m.bytecode).Get() != nullptr,
                  "Assetto Corsa's PS_361_2: one resinfo on t1, its MS-dims twin at slot 9 created");
        }
    }
    return test_result();
}
