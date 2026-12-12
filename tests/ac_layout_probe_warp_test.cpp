// Assetto Corsa's mod 0.8.1: input layouts made BEFORE the service adopted the device (as Assetto Corsa's are: its device
// and some layouts exist before the layer loads), measured by the mod's layout probe (src/games/ac/mod_layout_probe.h)
// with the core's input echoes (SQVFR_MVS_INPUT_ECHO, sqvfr::kMultiViewInputEcho*), on WARP. The W5 run
// (session-20261208-191557) redrew 91% of instancing's scene draws because such a layout carries no kind mark.
//
// Reproduced: a WARP device and five layouts made before the service installs; the device adopted at the game's first
// later call; vertex shaders made since carry their echo (stride 0 for one that reads nothing from its layout), one made
// before carries none; the early layouts carry no kMultiViewLayoutKind (a later one does). Measured: a per-vertex layout
// -> per-vertex; per-instance data at step rate 1 and 2 -> per-instance; a per-instance element the shader doesn't read
// -> per-vertex (the draw doesn't depend on it); a shader reading only SV_VertexID -> per-vertex with no probe; a shader
// made before the adoption -> no echo. The game's state (vertex buffers, topology, vertex and geometry shader, stream
// output, input layout) exactly as it was after each probe; a doubled draw (twice its instances, as instancing draws)
// through the per-vertex early layout gives the second instance the first's inputs (checked by streaming the game
// shader's own inputs out), through the per-instance one it doesn't (why it stays redrawn). The option off (the default):
// no echo on any shader.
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
#include "games/ac/mod_layout_probe.h"
#include "mod_api/host_services.h"
#include "mod_api/mod.hpp"
#include "mod_api/mod_api.h"
#include "test_util.h"

using Microsoft::WRL::ComPtr;
using acmod::LayoutProbe;
namespace mvs = simqvfr::mvs;

namespace {

std::vector<uint8_t> compile(const char* source, const char* profile) {
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(source, std::strlen(source), "test", nullptr, nullptr, "main", profile, 0, 0, &code, &errors))) {
        if (errors)
            std::printf("%s\n", static_cast<const char*>(errors->GetBufferPointer()));
        return {};
    }
    const auto* p = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {p, p + code->GetBufferSize()};
}

// The game's vertex shaders: A reads POSITION and TEXCOORD0; B reads POSITION and INST (an instance's offset); N reads
// nothing from its layout (SV_VertexID only). `salt` makes distinct bytecode.
std::vector<uint8_t> shader_a(int salt) {
    char s[512];
    std::snprintf(s, sizeof(s),
                  "struct O { float4 p : SV_Position; float2 t : TEXCOORD0; };"
                  "O main(float4 p : POSITION, float2 t : TEXCOORD0) { O o; o.p = p * %d.0; o.t = t; return o; }",
                  salt + 1);
    return compile(s, "vs_5_0");
}
std::vector<uint8_t> shader_b(int salt) {
    char s[512];
    std::snprintf(s, sizeof(s),
                  "float4 main(float4 p : POSITION, float4 i : INST) : SV_Position { return p * %d.0 + i; }", salt + 1);
    return compile(s, "vs_5_0");
}
std::vector<uint8_t> shader_n() {
    return compile("float4 main(uint id : SV_VertexID) : SV_Position { return float4(id, 0, 0, 1); }", "vs_5_0");
}

ComPtr<ID3D11Device> warp(ComPtr<ID3D11DeviceContext>& context) {
    ComPtr<ID3D11Device> d;
    D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &context);
    return d;
}

ComPtr<ID3D11InputLayout> layout(ID3D11Device* d, const std::vector<D3D11_INPUT_ELEMENT_DESC>& e,
                                 const std::vector<uint8_t>& vs) {
    ComPtr<ID3D11InputLayout> l;
    if (d && !vs.empty())
        d->CreateInputLayout(e.data(), static_cast<UINT>(e.size()), vs.data(), vs.size(), &l);
    return l;
}

bool has_kind(ID3D11InputLayout* l) {
    UINT kind = 0, size = sizeof(kind);
    return l && SUCCEEDED(l->GetPrivateData(sqvfr::kMultiViewLayoutKind, &size, &kind)) && size == sizeof(kind);
}

bool echo_stride(ID3D11VertexShader* vs, UINT& stride) {
    UINT size = sizeof(stride);
    stride = 0;
    return vs && SUCCEEDED(vs->GetPrivateData(sqvfr::kMultiViewInputEchoStride, &size, &stride)) && size == sizeof(stride);
}

ComPtr<ID3D11VertexShader> make_vs(ID3D11Device* d, const std::vector<uint8_t>& code) {
    ComPtr<ID3D11VertexShader> vs;
    if (d && !code.empty())
        d->CreateVertexShader(code.data(), code.size(), nullptr, &vs);
    return vs;
}

// The game's state the probe touches, as bound.
struct State {
    ID3D11Buffer* vbs[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT] = {};
    UINT strides[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT] = {}, offsets[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT] = {};
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11VertexShader* vs = nullptr;
    ID3D11GeometryShader* gs = nullptr;
    ID3D11InputLayout* layout = nullptr;
    ID3D11Buffer* so[D3D11_SO_BUFFER_SLOT_COUNT] = {};
    explicit State(ID3D11DeviceContext* c) {
        c->IAGetVertexBuffers(0, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT, vbs, strides, offsets);
        c->IAGetPrimitiveTopology(&topology);
        c->VSGetShader(&vs, nullptr, nullptr);
        c->GSGetShader(&gs, nullptr, nullptr);
        c->IAGetInputLayout(&layout);
        c->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, so);
    }
    ~State() {
        for (ID3D11Buffer* b : vbs)
            if (b)
                b->Release();
        for (ID3D11Buffer* b : so)
            if (b)
                b->Release();
        if (vs)
            vs->Release();
        if (gs)
            gs->Release();
        if (layout)
            layout->Release();
    }
    bool same(const State& o) const {
        return std::memcmp(vbs, o.vbs, sizeof(vbs)) == 0 && std::memcmp(strides, o.strides, sizeof(strides)) == 0 &&
               std::memcmp(offsets, o.offsets, sizeof(offsets)) == 0 && topology == o.topology && vs == o.vs &&
               gs == o.gs && layout == o.layout && std::memcmp(so, o.so, sizeof(so)) == 0;
    }
};

// Polls until the probe's verdict for (layout, vs) comes back (at most ~2 s).
LayoutProbe::Kind measure(LayoutProbe& probe, ID3D11DeviceContext* c, ID3D11InputLayout* l, ID3D11VertexShader* vs,
                          uint64_t key) {
    LayoutProbe::Kind k = probe.check(c, l, vs, key);
    for (int i = 0; i < 200 && (k == LayoutProbe::Kind::Pending || k == LayoutProbe::Kind::Unknown); ++i) {
        c->Flush();
        Sleep(10);
        probe.poll(c);
        k = probe.check(c, l, vs, key);
    }
    return k;
}

const char* kind_name(LayoutProbe::Kind k) {
    switch (k) {
        case LayoutProbe::Kind::Unknown: return "unknown";
        case LayoutProbe::Kind::Pending: return "pending";
        case LayoutProbe::Kind::PerVertex: return "per-vertex";
        case LayoutProbe::Kind::PerInstance: return "per-instance";
        case LayoutProbe::Kind::NoEcho: return "no echo";
        case LayoutProbe::Kind::Failed: return "failed";
    }
    return "?";
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    // Pure parts: the pattern (every byte non-zero, every 16- and 32-bit float normal), the verdict.
    {
        bool ok = true;
        for (uint32_t j = 0; j < 200000 && ok; ++j) {
            const uint32_t w = acmod::layout_probe_word(j);
            for (int b = 0; b < 4; ++b)
                ok = ok && ((w >> (8 * b)) & 0xff) != 0;
            const uint32_t e32 = (w >> 23) & 0xff, e0 = (w >> 10) & 0x1f, e1 = (w >> 26) & 0x1f;
            ok = ok && e32 != 0 && e32 != 0xff && e0 != 0 && e0 != 0x1f && e1 != 0 && e1 != 0x1f;
        }
        check(ok, "the pattern: every byte non-zero, every 16- and 32-bit float of it normal (200000 words)");
        uint32_t same = 0;
        for (uint32_t j = 0; j < 100000; ++j)
            same += acmod::layout_probe_word(j) == acmod::layout_probe_word(j + acmod::kLayoutProbeStep / 4) ? 1 : 0;
        check(same == 0, "the pattern: a word never equal to the next step's");
        const uint8_t rows[12] = {1, 2, 3, 4, 1, 2, 3, 4, 1, 2, 3, 4}, rows2[12] = {1, 2, 3, 4, 1, 2, 3, 4, 1, 2, 3, 5};
        check(acmod::layout_probe_verdict(rows, 4) == 0 && acmod::layout_probe_verdict(rows2, 4) == 1,
              "the verdict: three equal vertices per-vertex, one differing per-instance");
        const std::vector<uint8_t> n = shader_n(), a = shader_a(0);
        const simqvfr::dxbc::InputEcho en = simqvfr::dxbc::make_input_echo(n.data(), n.size()),
                                       ea = simqvfr::dxbc::make_input_echo(a.data(), a.size());
        check(en.readsNothing && en.bytecode.empty() && !ea.readsNothing && ea.fields.size() == 2 && ea.stride == 24 &&
                  !ea.bytecode.empty() && simqvfr::dxbc::checksum_ok(ea.bytecode.data(), ea.bytecode.size()),
              "make_input_echo: SV_VertexID only reads nothing; POSITION + TEXCOORD0 -> 2 fields, 24 bytes, signed");
    }

    // The game's device and its early layouts, made before the service exists.
    ComPtr<ID3D11DeviceContext> c;
    ComPtr<ID3D11Device> game = warp(c);
    check(game && c, "a WARP device made before the service");
    const std::vector<uint8_t> aCode = shader_a(0), bCode = shader_b(0), nCode = shader_n();
    check(!aCode.empty() && !bCode.empty() && !nCode.empty(), "the game's vertex shaders compiled");
    const D3D11_INPUT_ELEMENT_DESC pos = {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0};
    const D3D11_INPUT_ELEMENT_DESC tex = {"TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0};
    const D3D11_INPUT_ELEMENT_DESC inst1 = {"INST", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1};
    const D3D11_INPUT_ELEMENT_DESC inst2 = {"INST", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 0, D3D11_INPUT_PER_INSTANCE_DATA, 2};
    const D3D11_INPUT_ELEMENT_DESC extra = {"INST", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1};
    const D3D11_INPUT_ELEMENT_DESC instV = {"INST", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0};
    ComPtr<ID3D11InputLayout> early[5] = {
        layout(game.Get(), {pos, tex}, aCode),          // 0: per-vertex
        layout(game.Get(), {pos, inst1}, bCode),        // 1: per-instance, step rate 1
        layout(game.Get(), {pos, inst2}, bCode),        // 2: per-instance, step rate 2
        layout(game.Get(), {pos, tex, extra}, aCode),   // 3: a per-instance element shader A doesn't read
        layout(game.Get(), {pos, instV}, bCode)};       // 4: B's INST per-vertex
    bool made = true;
    for (const auto& l : early)
        made = made && l;
    check(made, "five input layouts made before the service (as Assetto Corsa's first ones are)");
    ComPtr<ID3D11VertexShader> earlyVs = make_vs(game.Get(), shader_a(9));
    check(earlyVs != nullptr, "a vertex shader made before the service");

    const SqvfrHost& host = simqvfr::mod_api::host_table();
    host.multi_view_shaders_option(SQVFR_MVS_KEEP_DEVICE_HOOKS, 1);
    host.multi_view_shaders_option(SQVFR_MVS_ADOPT_EXISTING_DEVICE, 1);
    host.multi_view_shaders_option(SQVFR_MVS_MARK_SEEN, 1);
    check(mvs::mvr_probe_install(nullptr, true), "the service installed (twins attached)");

    // The option off (the default): the device adopted at this shader, no echo on it.
    ComPtr<ID3D11VertexShader> offVs = make_vs(game.Get(), shader_a(7));
    UINT stride = 0;
    check(offVs && mvs::mvr_probe_adopted_devices() == 1 && !echo_stride(offVs.Get(), stride) &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_INPUT_ECHOES) == 0,
          "SQVFR_MVS_INPUT_ECHO off (the default): the device adopted, no echo on its shader, none counted");
    host.multi_view_shaders_option(SQVFR_MVS_INPUT_ECHO, 1);
    ComPtr<ID3D11VertexShader> vsA = make_vs(game.Get(), aCode), vsB = make_vs(game.Get(), bCode),
                               vsN = make_vs(game.Get(), nCode);
    UINT sa = 0, sb = 0, sn = 1;
    check(echo_stride(vsA.Get(), sa) && sa == 24 && echo_stride(vsB.Get(), sb) && sb == 32 && echo_stride(vsN.Get(), sn) &&
              sn == 0 && host.multi_view_shaders_count(SQVFR_MVS_COUNT_INPUT_ECHOES) == 3,
          "SQVFR_MVS_INPUT_ECHO on: shaders made since carry their echo's stride (A 24: POSITION a float4, TEXCOORD0 a "
          "float2; B 32; N 0: it reads nothing from its layout)");
    check(!echo_stride(earlyVs.Get(), stride), "a vertex shader made before the adoption carries no echo");
    bool unmarked = true;
    for (const auto& l : early)
        unmarked = unmarked && !has_kind(l.Get());
    ComPtr<ID3D11InputLayout> later = layout(game.Get(), {pos, tex}, aCode);
    check(unmarked && later && has_kind(later.Get()),
          "the early layouts carry no kind mark (made before the device was seen); one made now does");

    // The game's state at its draw: its layout, its vertex shader, a vertex buffer, a topology.
    D3D11_BUFFER_DESC vbd = {256, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    ComPtr<ID3D11Buffer> gameVb;
    game->CreateBuffer(&vbd, nullptr, &gameVb);
    ID3D11Buffer* vb = gameVb.Get();
    const UINT vbStride = 16, vbOffset = 0;
    c->IASetVertexBuffers(3, 1, &vb, &vbStride, &vbOffset);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    LayoutProbe probe;
    struct Case {
        int layout;
        ID3D11VertexShader* vs;
        uint64_t key;
        LayoutProbe::Kind want;
        const char* what;
    } cases[] = {
        {0, vsA.Get(), 1, LayoutProbe::Kind::PerVertex, "per-vertex layout, shader A"},
        {1, vsB.Get(), 2, LayoutProbe::Kind::PerInstance, "per-instance INST at step rate 1 (an R8G8B8A8_UNORM), shader B"},
        {2, vsB.Get(), 2, LayoutProbe::Kind::PerInstance, "per-instance INST at step rate 2, shader B"},
        {3, vsA.Get(), 1, LayoutProbe::Kind::PerVertex, "a per-instance element shader A doesn't read"},
        {4, vsB.Get(), 2, LayoutProbe::Kind::PerVertex, "INST per-vertex, shader B"},
        {0, vsN.Get(), 3, LayoutProbe::Kind::PerVertex, "shader N reads nothing from its layout (no probe)"},
        {0, earlyVs.Get(), 4, LayoutProbe::Kind::NoEcho, "a shader made before the adoption: no echo"},
    };
    for (const Case& k : cases) {
        c->IASetInputLayout(early[k.layout].Get());
        c->VSSetShader(k.vs, nullptr, 0);
        const State before(c.Get());
        const uint64_t probes = probe.counts().probes;
        const LayoutProbe::Kind first = probe.check(c.Get(), early[k.layout].Get(), k.vs, k.key);
        const State after(c.Get());
        const LayoutProbe::Kind got = measure(probe, c.Get(), early[k.layout].Get(), k.vs, k.key);
        char what[400];
        std::snprintf(what, sizeof(what), "%s: %s (wanted %s); the game's state as it was after the probe%s", k.what,
                      kind_name(got), kind_name(k.want),
                      k.vs == vsN.Get() ? "; answered at once, nothing drawn" : "");
        check(got == k.want && before.same(after) &&
                  (k.vs != vsN.Get() || (first == LayoutProbe::Kind::PerVertex && probe.counts().probes == probes)),
              what);
    }
    const LayoutProbe::Counts& n = probe.counts();
    char line[300];
    std::snprintf(line, sizeof(line), "the counts: %llu probes, %llu per-vertex, %llu per-instance, %llu reads nothing, %llu "
                                      "no echo, %llu failed; %zu pairs known",
                  static_cast<unsigned long long>(n.probes), static_cast<unsigned long long>(n.perVertex),
                  static_cast<unsigned long long>(n.perInstance), static_cast<unsigned long long>(n.readsNothing),
                  static_cast<unsigned long long>(n.noEcho), static_cast<unsigned long long>(n.failed), probe.known());
    check(n.probes == 5 && n.perVertex == 3 && n.perInstance == 2 && n.readsNothing == 1 && n.noEcho == 1 &&
              n.failed == 0 && probe.known() == 7,
          line);
    check(probe.news().size() == 7, "each verdict said once (news)");

    // Why it matters: the doubled draw (twice its instances, as instancing draws a scene draw) through the early
    // per-vertex layout gives instance 1 instance 0's inputs; through the per-instance one it doesn't. Streamed out with
    // shader B's own echo, drawn as the game would be: one point, 2 instances, the game's own buffers.
    {
        ID3D11VertexShader* echo = nullptr;
        ID3D11GeometryShader* so = nullptr;
        UINT size = sizeof(IUnknown*);
        IUnknown* raw = nullptr;
        if (SUCCEEDED(vsB->GetPrivateData(sqvfr::kMultiViewInputEcho, &size, &raw)) && raw) {
            raw->QueryInterface(__uuidof(ID3D11VertexShader), reinterpret_cast<void**>(&echo));
            raw->Release();
        }
        raw = nullptr;
        size = sizeof(IUnknown*);
        if (SUCCEEDED(vsB->GetPrivateData(sqvfr::kMultiViewInputEchoStreamOut, &size, &raw)) && raw) {
            raw->QueryInterface(__uuidof(ID3D11GeometryShader), reinterpret_cast<void**>(&so));
            raw->Release();
        }
        check(echo && so, "shader B's echo and its stream-output shader attached");
        std::vector<float> data(64);
        for (size_t i = 0; i < data.size(); ++i)
            data[i] = 1.0f + static_cast<float>(i);
        D3D11_BUFFER_DESC bd = {static_cast<UINT>(data.size() * 4), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
        D3D11_SUBRESOURCE_DATA init = {data.data(), 0, 0};
        ComPtr<ID3D11Buffer> buf;
        game->CreateBuffer(&bd, &init, &buf);
        D3D11_BUFFER_DESC sd = {64, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0},
                          rd = {64, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
        ComPtr<ID3D11Buffer> out, read;
        game->CreateBuffer(&sd, nullptr, &out);
        game->CreateBuffer(&rd, nullptr, &read);
        const auto doubled = [&](int which) {
            ID3D11Buffer* bufs[2] = {buf.Get(), buf.Get()};
            const UINT st[2] = {16, 16}, of[2] = {0, 0}, zero = 0;
            c->IASetVertexBuffers(0, 2, bufs, st, of);
            c->IASetInputLayout(early[which].Get());
            c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
            c->VSSetShader(echo, nullptr, 0);
            c->GSSetShader(so, nullptr, 0);
            ID3D11Buffer* target = out.Get();
            c->SOSetTargets(1, &target, &zero);
            c->DrawInstanced(1, 2, 0, 0);  // the game's one instance, doubled
            ID3D11Buffer* none = nullptr;
            c->SOSetTargets(1, &none, &zero);
            c->GSSetShader(nullptr, nullptr, 0);
            c->CopyResource(read.Get(), out.Get());
            D3D11_MAPPED_SUBRESOURCE m = {};
            int differs = -1;
            if (SUCCEEDED(c->Map(read.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                differs = std::memcmp(m.pData, static_cast<const uint8_t*>(m.pData) + 32, 32) != 0 ? 1 : 0;
                c->Unmap(read.Get(), 0);
            }
            return differs;
        };
        check(echo && so && doubled(4) == 0 && doubled(1) == 1,
              "a doubled draw through the early per-vertex layout: instance 1 reads instance 0's inputs (doubling is "
              "right); through the per-instance one it reads the next instance's (why it stays redrawn)");
        if (echo)
            echo->Release();
        if (so)
            so->Release();
    }
    probe.release();
    check(probe.known() == 0 && probe.counts().probes == 0, "release: the probe's objects and verdicts let go");
    return test_result();
}
