// A multi-view twin drawn on a WARP device, for the tests of the twins' remap slots (sdk_abi1_compat_test,
// multi_view_slots_test): a quad over the middle of its view, drawn as two instances into a 64 x 32 target split into
// two 32 x 32 viewports, with the remap in a constant buffer slot of the test's choosing, and which pixels were drawn.
// The eye's quad covers its viewport's pixels 12-19 each way; a focus view remapped by (2, 0, 2, 0) covers 8-23; with
// nothing in the slot the twin reads the remap from, view 1 collapses to a point and draws nothing.
#pragma once

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstring>
#include <vector>

namespace two_view_draw {

inline std::vector<uint8_t> compile(const char* source, const char* profile) {
    Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(source, std::strlen(source), "two_view_draw", nullptr, nullptr, "main", profile, 0, 0, &code,
                          &errors)))
        return {};
    const auto* p = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {p, p + code->GetBufferSize()};
}

// The quad, NDC -0.25..0.25 each way, from SV_VertexID alone (no input layout).
inline constexpr const char* kQuadVs = R"(
float4 main(uint id : SV_VertexID) : SV_Position {
    float x = ((0x34u >> id) & 1u) != 0u ? 0.25 : -0.25;
    float y = ((0x16u >> id) & 1u) != 0u ? 0.25 : -0.25;
    return float4(x, y, 0.5, 1);
})";

struct Drawn {
    bool ok = false;
    std::vector<uint8_t> lit;  // 64 x 32, 1 where drawn
    bool at(int x, int y) const { return ok && lit[static_cast<size_t>(y) * 64 + x] != 0; }
};

// `vs` (an instanced twin) drawn with 2 instances, `remap` (4 floats) in vertex constant buffer `slot` (null: nothing
// bound), and `ps` (null: a pixel shader writing 1).
inline Drawn draw(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11VertexShader* vs, uint32_t slot,
                  const float* remap, ID3D11PixelShader* ps = nullptr) {
    using Microsoft::WRL::ComPtr;
    Drawn d;
    D3D11_TEXTURE2D_DESC td = {64, 32, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                               D3D11_BIND_RENDER_TARGET, 0, 0};
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11PixelShader> white;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11Buffer> cb;
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    if (!ps) {
        const std::vector<uint8_t> code = compile("float4 main() : SV_Target { return 1; }", "ps_4_0");
        if (code.empty() || FAILED(device->CreatePixelShader(code.data(), code.size(), nullptr, &white)))
            return d;
        ps = white.Get();
    }
    if (FAILED(device->CreateTexture2D(&td, nullptr, &target)) ||
        FAILED(device->CreateRenderTargetView(target.Get(), nullptr, &rtv)) ||
        FAILED(device->CreateRasterizerState(&rd, &raster)))
        return d;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device->CreateTexture2D(&td, nullptr, &staging)))
        return d;
    if (remap) {
        const D3D11_BUFFER_DESC bd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        const D3D11_SUBRESOURCE_DATA init = {remap, 0, 0};
        if (FAILED(device->CreateBuffer(&bd, &init, &cb)))
            return d;
    }
    context->ClearState();
    const float black[4] = {0, 0, 0, 0};
    context->ClearRenderTargetView(rtv.Get(), black);
    ID3D11RenderTargetView* rtvs[1] = {rtv.Get()};
    context->OMSetRenderTargets(1, rtvs, nullptr);
    const D3D11_VIEWPORT vps[2] = {{0, 0, 32, 32, 0, 1}, {32, 0, 32, 32, 0, 1}};
    context->RSSetViewports(2, vps);
    context->RSSetState(raster.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs, nullptr, 0);
    if (cb) {
        ID3D11Buffer* buffers[1] = {cb.Get()};
        context->VSSetConstantBuffers(slot, 1, buffers);
    }
    context->PSSetShader(ps, nullptr, 0);
    context->DrawInstanced(6, 2, 0, 0);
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

}  // namespace two_view_draw
