// The multi-view twins' remap slots (engine/multi_view_shaders.h mvr_probe_remap_slots; SqvfrHost::multi_view_shaders_slots):
// at the defaults every twin the service makes is byte for byte the converters' default (what LMU, rFactor 2, the SCS
// games, ACC and every mod built before got); a chosen slot gives a different, valid twin that reads its remap from
// there (declared, created and drawn on WARP); the slots are refused outside 0-13 and once the service is installed.
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdio>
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
    return test_result();
}
