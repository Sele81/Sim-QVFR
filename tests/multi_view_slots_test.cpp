// The multi-view twins' remap slots (engine/multi_view_shaders.h mvr_probe_remap_slots; SqvfrHost::multi_view_shaders_slots):
// at the defaults every twin the service makes is byte for byte the converters' default (what LMU, rFactor 2, the SCS
// games, ACC and every mod built before got); a chosen slot gives a different, valid twin that reads its remap from
// there (declared, created and drawn on WARP); the slots are refused outside 0-13 and once the service is installed.
#include <windows.h>
#include <d3d11.h>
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
#include "two_view_draw.h"

using Microsoft::WRL::ComPtr;
namespace dxbc = simqvfr::dxbc;
namespace mvs = simqvfr::mvs;

namespace {

// Vertex shaders of the shapes games have: the quad, outputs beside the position, the instance read, a constant buffer
// at slot 0 (a camera), one at slot 8, shader model 5.
struct Shader {
    const char* name;
    std::vector<uint8_t> code;
};
std::vector<Shader> corpus() {
    const auto c = [](const char* source, const char* profile) { return two_view_draw::compile(source, profile); };
    return {
        {"the quad", c(two_view_draw::kQuadVs, "vs_4_0")},
        {"texcoords", c("struct O { float4 p : SV_Position; float2 t : TEXCOORD0; float3 n : NORMAL; };"
                        "O main(float4 p : POSITION, float2 t : TEXCOORD0) { O o; o.p = p; o.t = t; o.n = p.xyz; return o; }",
                        "vs_4_0")},
        {"instances", c("float4 main(float4 p : POSITION, uint i : SV_InstanceID) : SV_Position { return p + i * 0.1; }",
                        "vs_4_0")},
        {"camera at slot 0", c("cbuffer Cam : register(b0) { float4x4 m; };"
                               "float4 main(float4 p : POSITION) : SV_Position { return mul(p, m); }",
                               "vs_5_0")},
        {"a buffer at slot 8", c("cbuffer Obj : register(b8) { float4 off; };"
                                 "float4 main(float4 p : POSITION) : SV_Position { return p + off; }",
                                 "vs_5_0")},
    };
}

// A full-screen triangle into a 64 x 32 target with `ps`, `remap` (MultiViewPixelRemap) in pixel constant buffer `slot`
// (null: none): which pixels came out lit.
two_view_draw::Drawn draw_full(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11PixelShader* ps, uint32_t slot,
                               const sqvfr::MultiViewPixelRemap* remap) {
    two_view_draw::Drawn d;
    const std::vector<uint8_t> vsCode = two_view_draw::compile(
        "float4 main(uint id : SV_VertexID) : SV_Position { float2 t = float2((id << 1) & 2, id & 2);"
        " return float4(t * float2(2, -2) + float2(-1, 1), 0.5, 1); }",
        "vs_4_0");
    ComPtr<ID3D11VertexShader> vs;
    D3D11_TEXTURE2D_DESC td = {64, 32, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                               D3D11_BIND_RENDER_TARGET, 0, 0};
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11Buffer> cb;
    if (vsCode.empty() || FAILED(device->CreateVertexShader(vsCode.data(), vsCode.size(), nullptr, &vs)) ||
        FAILED(device->CreateTexture2D(&td, nullptr, &target)) ||
        FAILED(device->CreateRenderTargetView(target.Get(), nullptr, &rtv)))
        return d;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device->CreateTexture2D(&td, nullptr, &staging)))
        return d;
    if (remap) {
        const D3D11_BUFFER_DESC bd = {sizeof(*remap), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        const D3D11_SUBRESOURCE_DATA init = {remap, 0, 0};
        if (FAILED(device->CreateBuffer(&bd, &init, &cb)))
            return d;
    }
    context->ClearState();
    const float black[4] = {0, 0, 0, 0};
    context->ClearRenderTargetView(rtv.Get(), black);
    ID3D11RenderTargetView* rtvs[1] = {rtv.Get()};
    context->OMSetRenderTargets(1, rtvs, nullptr);
    const D3D11_VIEWPORT vp = {0, 0, 64, 32, 0, 1};
    context->RSSetViewports(1, &vp);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs.Get(), nullptr, 0);
    context->PSSetShader(ps, nullptr, 0);
    if (cb) {
        ID3D11Buffer* buffers[1] = {cb.Get()};
        context->PSSetConstantBuffers(slot, 1, buffers);
    }
    context->Draw(3, 0);
    context->CopyResource(staging.Get(), target.Get());
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return d;
    d.lit.resize(64 * 32);
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 64; ++x)
            d.lit[static_cast<size_t>(y) * 64 + x] = static_cast<const uint8_t*>(m.pData)[y * m.RowPitch + x * 4] ? 1 : 0;
    context->Unmap(staging.Get(), 0);
    context->ClearState();
    d.ok = true;
    return d;
}

ComPtr<ID3D11PixelShader> pixel_twin(ID3D11PixelShader* ps) {
    ComPtr<ID3D11PixelShader> twin;
    ID3D11PixelShader* raw = nullptr;
    UINT size = sizeof(raw);
    if (ps && SUCCEEDED(ps->GetPrivateData(sqvfr::kMultiViewPixelPositionTwin, &size, &raw)))
        twin.Attach(raw);
    return twin;
}

// SQVFR_MVS_PIXEL_POSITION_TWINS (the service installed, pixel slot 9): off, nothing; on, a pixel shader reading
// SV_Position gets its twin, which reads the remap at slot 9 laid out as MultiViewPixelRemap; one that doesn't, none.
void pixel_position_twins(ID3D11Device* device, ID3D11DeviceContext* context, const SqvfrHost& host) {
    char what[300];
    // Lit where its pixel's x is in the left half: a twin moving the right half's pixels to the left lights them too.
    const std::vector<uint8_t> reads = two_view_draw::compile(
        "float4 main(float4 p : SV_Position) : SV_Target { return p.x < 32 ? 1 : 0; }", "ps_4_0");
    const std::vector<uint8_t> readsToo = two_view_draw::compile(
        "float4 main(float4 p : SV_Position) : SV_Target { return p.x < 32 ? float4(1, 1, 1, 1) : float4(0, 1, 0, 1); }",
        "ps_4_0");
    const std::vector<uint8_t> plain = two_view_draw::compile("float4 main() : SV_Target { return 1; }", "ps_4_0");
    ComPtr<ID3D11PixelShader> offReads, onReads, onPlain;
    check(!reads.empty() && !readsToo.empty() && !plain.empty() &&
              SUCCEEDED(device->CreatePixelShader(reads.data(), reads.size(), nullptr, &offReads)),
          "pixel shaders compiled, one made with the option off");
    const mvs::MvrProbeStats off = mvs::mvr_probe_stats();
    check(!pixel_twin(offReads.Get()) && off.pixelPositionTwins == 0 && off.pixelPositionRefused.empty() &&
              off.pixelPositionFailed == 0 && host.multi_view_shaders_count(SQVFR_MVS_COUNT_PIXEL_POSITION_TWINS) == 0,
          "option off (the default): no pixel twin, nothing tried");
    host.multi_view_shaders_option(SQVFR_MVS_PIXEL_POSITION_TWINS, 1);
    check(SUCCEEDED(device->CreatePixelShader(readsToo.data(), readsToo.size(), nullptr, &onReads)) &&
              SUCCEEDED(device->CreatePixelShader(plain.data(), plain.size(), nullptr, &onPlain)),
          "pixel shaders made with the option on");
    const mvs::MvrProbeStats on = mvs::mvr_probe_stats();
    std::snprintf(what, sizeof(what), "option on: %llu twinned, refused %zu kinds (%s)",
                  static_cast<unsigned long long>(on.pixelPositionTwins), on.pixelPositionRefused.size(),
                  on.pixelPositionRefused.empty() ? "" : on.pixelPositionRefused.begin()->first.c_str());
    check(pixel_twin(onReads.Get()) && !pixel_twin(onPlain.Get()) && on.pixelPositionTwins == 1 &&
              on.pixelPositionRefused.size() == 1 && on.pixelPositionRefused.count("no SV_Position input") &&
              host.multi_view_shaders_count(SQVFR_MVS_COUNT_PIXEL_POSITION_TWINS) == 1,
          what);
    int twinReads = 0;
    const std::vector<uint8_t> code = mvs::mvr_pixel_twin_code(readsToo.data(), readsToo.size(), nullptr, &twinReads);
    check(!code.empty() && twinReads >= 1 && dxbc::constant_buffer_vectors(code.data(), code.size(), 9) == 4 &&
              dxbc::constant_buffer_vectors(code.data(), code.size(), 12) == 0,
          "its twin reads four vectors of pixel slot 9, nothing of 12");
    // The helpers: the right half's pixels to the eye's left half, by rectangles and by tangents (the same here).
    sqvfr::MultiViewPixelRemap byRect, byTan;
    const float focusViewport[4] = {32, 0, 32, 32}, onEye[4] = {0, 0, 32, 32}, eyeViewport[4] = {0, 0, 32, 32};
    const float tan[4] = {-1, 1, 1, -1};
    sqvfr::multi_view_pixel_remap(byRect, 0, focusViewport, onEye);
    sqvfr::multi_view_pixel_remap(byTan, 0, eyeViewport, tan, focusViewport, tan);
    sqvfr::MultiViewPixelRemap half;  // a focus box over the middle half of the eye: scale 0.5, the eye's 8-24
    const float halfTan[4] = {-0.5f, 0.5f, 0.5f, -0.5f};
    sqvfr::multi_view_pixel_remap(half, 1, eyeViewport, tan, focusViewport, halfTan);
    check(std::memcmp(&byRect, &byTan, sizeof(byRect)) == 0 && byRect.area[0].rect[0] == 32 && byRect.area[0].rect[2] == 64 &&
              byRect.area[0].scaleOffset[0] == 1 && byRect.area[0].scaleOffset[2] == -32 &&
              half.area[1].scaleOffset[0] == 0.5f && half.area[1].scaleOffset[2] == -8 &&
              half.area[1].scaleOffset[3] == 8 && half.area[0].rect[2] == 0,
          "multi_view_pixel_remap: by rectangles and by tangents");
    const ComPtr<ID3D11PixelShader> twin = pixel_twin(onReads.Get());
    const two_view_draw::Drawn game = draw_full(device, context, onReads.Get(), 9, &byRect);
    const two_view_draw::Drawn remapped = draw_full(device, context, twin.Get(), 9, &byRect);
    const two_view_draw::Drawn elsewhere = draw_full(device, context, twin.Get(), 12, &byRect);
    check(game.at(10, 10) && !game.at(50, 10), "the game's pixel shader: its left half");
    check(remapped.at(10, 10) && remapped.at(50, 10) && remapped.at(33, 1) && remapped.at(63, 31),
          "its twin with the remap in slot 9: the right half's pixels read where they lie on the eye (lit too)");
    check(elsewhere.at(10, 10) && !elsewhere.at(50, 10),
          "the remap in slot 12 instead: the twin reads its pixels as they are (slot 9 alone)");
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    char what[400];
    check(mvs::mvr_probe_vertex_remap_slot() == sqvfr::kMultiViewRemapSlot && sqvfr::kMultiViewRemapSlot == 13 &&
              mvs::mvr_probe_pixel_remap_slot() == sqvfr::kMultiViewPixelRemapSlot,
          "the defaults: vertex slot 13 (kMultiViewRemapSlot, unchanged), pixel slot 12");
    const std::vector<Shader> shaders = corpus();
    bool compiled = true;
    for (const Shader& s : shaders)
        compiled = compiled && !s.code.empty();
    check(compiled, "the corpus compiled");

    // At the defaults: the service's twins are the converters' own default twins, byte for byte (the call the service
    // made before the slots could be chosen).
    int same = 0, made = 0;
    for (const Shader& s : shaders) {
        const dxbc::SecondView before = dxbc::add_second_view(s.code.data(), s.code.size());
        const dxbc::InstancedView beforeInstanced = dxbc::add_instanced_view(s.code.data(), s.code.size());
        const std::vector<uint8_t> now = mvs::mvr_twin_code(s.code.data(), s.code.size(), mvs::MvrTwinKind::nvidia);
        const std::vector<uint8_t> nowInstanced =
            mvs::mvr_twin_code(s.code.data(), s.code.size(), mvs::MvrTwinKind::instanced);
        made += !now.empty() + !nowInstanced.empty();
        same += (now == before.bytecode) + (nowInstanced == beforeInstanced.bytecode);
    }
    std::snprintf(what, sizeof(what), "defaults: %d of %zu twins byte-identical to the converters' defaults (%d made)", same,
                  2 * shaders.size(), made);
    check(same == static_cast<int>(2 * shaders.size()) && made == static_cast<int>(2 * shaders.size()), what);

    // Refused: slots outside D3D11's 0-13 (the slots stay as they were).
    const SqvfrHost& host = simqvfr::mod_api::host_table();
    check(host.multi_view_shaders_slots(14, 12) == 0 && host.multi_view_shaders_slots(8, 14) == 0 &&
              mvs::mvr_probe_vertex_remap_slot() == 13 && mvs::mvr_probe_pixel_remap_slot() == 12,
          "a slot outside 0-13: refused, the defaults kept");

    // Slot 8 for the vertex twins, 9 for the pixel ones, through the host entry before the install.
    check(host.multi_view_shaders_slots(8, 9) == 1 && mvs::mvr_probe_vertex_remap_slot() == 8 &&
              mvs::mvr_probe_pixel_remap_slot() == 9,
          "slots 8 and 9 taken before the install");
    int differ = 0, reads8 = 0, refused8 = 0;
    std::string why8;
    for (const Shader& s : shaders) {
        const std::vector<uint8_t> before = dxbc::add_second_view(s.code.data(), s.code.size()).bytecode;
        for (const mvs::MvrTwinKind kind : {mvs::MvrTwinKind::nvidia, mvs::MvrTwinKind::instanced}) {
            std::string why;
            const std::vector<uint8_t> twin = mvs::mvr_twin_code(s.code.data(), s.code.size(), kind, &why);
            if (twin.empty()) {
                refused8 += 1;
                why8 = why;
                continue;
            }
            differ += kind == mvs::MvrTwinKind::nvidia && twin != before;
            reads8 += dxbc::constant_buffer_vectors(twin.data(), twin.size(), 8) == 1 &&
                      dxbc::constant_buffer_vectors(twin.data(), twin.size(), 13) == 0 &&
                      dxbc::checksum_ok(twin.data(), twin.size());
        }
    }
    std::snprintf(what, sizeof(what),
                  "slot 8: %d NVIDIA twins differ from slot 13's, %d twins declare cb8 (one vector) and not cb13 with a "
                  "valid checksum, %d refused (%s)",
                  differ, reads8, refused8, why8.c_str());
    check(differ == static_cast<int>(shaders.size()) - 1 && reads8 == 2 * static_cast<int>(shaders.size()) - 2 &&
              refused8 == 2 && why8 == "the remap's constant buffer slot is in use",
          what);

    // The service installed (attached twins, as for multi-view): the slots can't change any more.
    check(mvs::mvr_probe_install(nullptr, true), "the service installed");
    check(host.multi_view_shaders_slots(13, 12) == 0 && mvs::mvr_probe_vertex_remap_slot() == 8,
          "after the install: refused, slot 8 kept");
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device,
                                 nullptr, &context))) {
        check(false, "a WARP device");
        return test_result();
    }
    mvs::mvr_probe_device(device.Get());
    ComPtr<ID3D11VertexShader> vs;
    check(SUCCEEDED(device->CreateVertexShader(shaders[0].code.data(), shaders[0].code.size(), nullptr, &vs)) && vs,
          "the game's vertex shader created as before");
    ComPtr<ID3D11VertexShader> twin;
    UINT size = sizeof(ID3D11VertexShader*);
    ID3D11VertexShader* raw = nullptr;
    if (vs && SUCCEEDED(vs->GetPrivateData(sqvfr::kMultiViewInstancedTwin, &size, &raw)))
        twin.Attach(raw);
    check(twin != nullptr, "its instanced twin attached (WARP)");
    if (!twin)
        return test_result();
    const float remap[4] = {2, 0, 2, 0};
    const two_view_draw::Drawn at8 = two_view_draw::draw(device.Get(), context.Get(), twin.Get(), 8, remap);
    const two_view_draw::Drawn at13 = two_view_draw::draw(device.Get(), context.Get(), twin.Get(), 13, remap);
    check(at8.at(16, 16) && at8.at(32 + 16, 16) && at8.at(32 + 9, 9) && !at8.at(32 + 6, 6),
          "drawn with the remap in slot 8: the focus view twice as large in viewport 1");
    check(at13.at(16, 16) && !at13.at(32 + 16, 16) && !at13.at(32 + 9, 9),
          "the remap in slot 13 instead: view 1 draws nothing (the twin reads slot 8 alone)");
    pixel_position_twins(device.Get(), context.Get(), host);
    return test_result();
}
