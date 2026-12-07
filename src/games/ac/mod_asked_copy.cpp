// Assetto Corsa's mod: asked-size copies of widened multisampled textures (mod_asked_copy.h). Direct3D 11 only: every call
// here goes straight to D3D11 (made inside the core's observers, or by a test).
#include "mod_asked_copy.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace acmod {

namespace {

// The mod's stamp on a source texture (8 bytes): which texture a copy was made of, without a reference on it.
constexpr GUID kCopyStamp = {0x6e3b9a14, 0x2d7c, 0x4f58, {0xa1, 0x09, 0x3c, 0xe4, 0x7b, 0x52, 0x91, 0xd6}};
constexpr size_t kMaxCopies = 16;
constexpr size_t kMaxTimings = 4;

template <class T> void let_go(T*& p) {
    if (p)
        p->Release();
    p = nullptr;
}

// A full-screen triangle; the game's view's sample loaded at the pixel, at sample frequency, as colour or as depth.
constexpr char kShaders[] = R"(
float4 VS(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0.5, 1);
}
Texture2DMS<float4> source : register(t0);
float4 Colour(float4 p : SV_Position, uint s : SV_SampleIndex) : SV_Target { return source.Load(int2(p.xy), s); }
float Depth(float4 p : SV_Position, uint s : SV_SampleIndex) : SV_Depth { return source.Load(int2(p.xy), s).x; }
// The stretched copy: the pixel's source pixel floor((x + 0.5) * asked / stretched) (p.xy is the pixel's centre).
cbuffer Stretch : register(b0) { float4 scale; };
float4 StretchColour(float4 p : SV_Position, uint s : SV_SampleIndex) : SV_Target {
    return source.Load(int2(floor(p.xy * scale.xy)), s);
}
float StretchDepth(float4 p : SV_Position, uint s : SV_SampleIndex) : SV_Depth {
    return source.Load(int2(floor(p.xy * scale.xy)), s).x;
}
// ResolveSubresource's work: the pixel's samples averaged (the sample count asked of the texture).
float4 Average(float4 p : SV_Position) : SV_Target {
    uint w, h, n;
    source.GetDimensions(w, h, n);
    float4 sum = 0;
    for (uint i = 0; i < n; ++i)
        sum += source.Load(int2(p.xy), i);
    return sum / n;
}
)";

bool compile(const char* entry, const char* profile, ID3DBlob** out) {
    ID3DBlob* errors = nullptr;
    const HRESULT hr = D3DCompile(kShaders, sizeof(kShaders) - 1, "ac_asked_copy", nullptr, nullptr, entry, profile, 0, 0,
                                  out, &errors);
    let_go(errors);
    return SUCCEEDED(hr) && *out;
}

bool integer_view(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT: case DXGI_FORMAT_R32G32B32_UINT:
        case DXGI_FORMAT_R32G32B32_SINT: case DXGI_FORMAT_R16G16B16A16_UINT: case DXGI_FORMAT_R16G16B16A16_SINT:
        case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_SINT: case DXGI_FORMAT_R10G10B10A2_UINT:
        case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R8G8B8A8_SINT: case DXGI_FORMAT_R16G16_UINT:
        case DXGI_FORMAT_R16G16_SINT: case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R32_SINT: case DXGI_FORMAT_R8G8_UINT:
        case DXGI_FORMAT_R8G8_SINT: case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R16_SINT: case DXGI_FORMAT_R8_UINT:
        case DXGI_FORMAT_R8_SINT: case DXGI_FORMAT_X24_TYPELESS_G8_UINT: case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
            return true;
        default: return false;
    }
}

// A depth-stencil texture's depth-stencil view format, from its (typeless or typed) format and the game's view of it:
// UNKNOWN when the view reads the stencil plane, or the pair isn't one D3D11 has.
DXGI_FORMAT depth_view_format(DXGI_FORMAT texture, DXGI_FORMAT view) {
    switch (texture) {
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT: return view == DXGI_FORMAT_R32_FLOAT ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN;
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
            return view == DXGI_FORMAT_R24_UNORM_X8_TYPELESS ? DXGI_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_UNKNOWN;
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            return view == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_UNKNOWN;
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_D16_UNORM: return view == DXGI_FORMAT_R16_UNORM ? DXGI_FORMAT_D16_UNORM : DXGI_FORMAT_UNKNOWN;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}

// A texture format as a shader reads and a render target writes it (typeless: its float / unorm member; a depth format:
// its depth plane as R*); UNKNOWN for an integer-only or block format, or one not listed.
DXGI_FORMAT typed_of(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R32G32_TYPELESS: return DXGI_FORMAT_R32G32_FLOAT;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_FLOAT;
        case DXGI_FORMAT_R8G8_TYPELESS: return DXGI_FORMAT_R8G8_UNORM;
        case DXGI_FORMAT_R8_TYPELESS: return DXGI_FORMAT_R8_UNORM;
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        default: break;
    }
    return integer_view(f) ? DXGI_FORMAT_UNKNOWN : f;  // a typed float / unorm / snorm format as it is
}

// A depth-stencil texture's depth-stencil view format (UNKNOWN: not a depth format).
DXGI_FORMAT dsv_of(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_D32_FLOAT;
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_D24_UNORM_S8_UINT;
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_D16_UNORM;
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}

bool texture_desc(ID3D11Resource* r, D3D11_TEXTURE2D_DESC& d) {
    ID3D11Texture2D* t = nullptr;
    if (!r || FAILED(r->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&t))) || !t)
        return false;
    t->GetDesc(&d);  // (a widened texture's asked size with GetDesc answering it: only formats, samples, binds read here)
    t->Release();
    return true;
}

double ms_since(const LARGE_INTEGER& from) {
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return static_cast<double>(now.QuadPart - from.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
}

}  // namespace

void AskedCopies::set_device(ID3D11Device* device) {
    if (device == device_)
        return;
    release();
    device_ = device;
}

bool AskedCopies::tools(std::string& why) {
    if (toolsTried_) {
        why = toolsWhy_;
        return toolsOk_;
    }
    toolsTried_ = true;
    ID3DBlob *vs = nullptr, *colour = nullptr, *depth = nullptr, *average = nullptr, *stretchColour = nullptr,
             *stretchDepth = nullptr;
    const D3D11_BUFFER_DESC cbd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    D3D11_DEPTH_STENCIL_DESC dd = {};
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    toolsOk_ = device_ && compile("VS", "vs_4_1", &vs) && compile("Colour", "ps_4_1", &colour) &&
               compile("Depth", "ps_4_1", &depth) && compile("Average", "ps_4_1", &average) &&
               SUCCEEDED(device_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vs_)) &&
               SUCCEEDED(device_->CreatePixelShader(colour->GetBufferPointer(), colour->GetBufferSize(), nullptr,
                                                    &colourPs_)) &&
               SUCCEEDED(device_->CreatePixelShader(depth->GetBufferPointer(), depth->GetBufferSize(), nullptr,
                                                    &depthPs_)) &&
               SUCCEEDED(device_->CreatePixelShader(average->GetBufferPointer(), average->GetBufferSize(), nullptr,
                                                    &averagePs_)) &&
               compile("StretchColour", "ps_4_1", &stretchColour) && compile("StretchDepth", "ps_4_1", &stretchDepth) &&
               SUCCEEDED(device_->CreatePixelShader(stretchColour->GetBufferPointer(), stretchColour->GetBufferSize(),
                                                    nullptr, &stretchColourPs_)) &&
               SUCCEEDED(device_->CreatePixelShader(stretchDepth->GetBufferPointer(), stretchDepth->GetBufferSize(),
                                                    nullptr, &stretchDepthPs_)) &&
               SUCCEEDED(device_->CreateBuffer(&cbd, nullptr, &stretchCb_)) &&
               SUCCEEDED(device_->CreateDepthStencilState(&dd, &depthAlways_)) &&
               SUCCEEDED(device_->CreateDeferredContext(0, &deferred_));
    let_go(vs);
    let_go(colour);
    let_go(depth);
    let_go(average);
    let_go(stretchColour);
    let_go(stretchDepth);
    if (!toolsOk_)
        toolsWhy_ = "the copy's shaders, state or deferred context couldn't be made";
    why = toolsWhy_;
    return toolsOk_;
}

void AskedCopies::free(Copy& c) {
    let_go(c.srv);
    let_go(c.rtv);
    let_go(c.dsv);
    let_go(c.texture);
}

bool AskedCopies::make(Copy& c, ID3D11Resource* source, ID3D11ShaderResourceView* gameSrv, uint32_t width,
                       uint32_t height, std::string& why) {
    ID3D11Texture2D* texture = nullptr;
    if (FAILED(source->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture))) || !texture) {
        why = "not a 2D texture";
        return false;
    }
    D3D11_TEXTURE2D_DESC td = {};
    texture->GetDesc(&td);  // its format, samples and binds as made (the size: the asked one, given)
    texture->Release();
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    gameSrv->GetDesc(&sd);
    const bool depth = (td.BindFlags & D3D11_BIND_DEPTH_STENCIL) != 0;
    DXGI_FORMAT dsvFormat = DXGI_FORMAT_UNKNOWN;
    if (depth) {
        dsvFormat = depth_view_format(td.Format, sd.Format);
        if (dsvFormat == DXGI_FORMAT_UNKNOWN) {
            char line[96];
            std::snprintf(line, sizeof(line), "a depth texture (format %u) read through view format %u (its stencil "
                                              "plane, or a pair not copied)",
                          static_cast<unsigned>(td.Format), static_cast<unsigned>(sd.Format));
            why = line;
            return false;
        }
    }
    D3D11_TEXTURE2D_DESC cd = {};
    cd.Width = width;
    cd.Height = height;
    cd.MipLevels = 1;
    cd.ArraySize = 1;
    cd.Format = td.Format;
    cd.SampleDesc = td.SampleDesc;
    cd.Usage = D3D11_USAGE_DEFAULT;
    cd.BindFlags = D3D11_BIND_SHADER_RESOURCE | (depth ? D3D11_BIND_DEPTH_STENCIL : D3D11_BIND_RENDER_TARGET);
    if (FAILED(device_->CreateTexture2D(&cd, nullptr, &c.texture)) ||
        FAILED(device_->CreateShaderResourceView(c.texture, &sd, &c.srv))) {
        free(c);
        why = "D3D11 refused the copy's texture or its view";
        return false;
    }
    if (depth) {
        D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
        dd.Format = dsvFormat;
        dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
        if (FAILED(device_->CreateDepthStencilView(c.texture, &dd, &c.dsv))) {
            free(c);
            why = "D3D11 refused the copy's depth-stencil view";
            return false;
        }
    } else {
        D3D11_RENDER_TARGET_VIEW_DESC rd = {};
        rd.Format = sd.Format;
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
        if (FAILED(device_->CreateRenderTargetView(c.texture, &rd, &c.rtv))) {
            free(c);
            why = "D3D11 refused the copy's render target view (the view format can't be drawn into)";
            return false;
        }
    }
    c.width = width;
    c.height = height;
    c.samples = td.SampleDesc.Count;
    c.depth = depth;
    c.viewFormat = sd.Format;
    c.dirty = true;
    return true;
}

bool AskedCopies::draw(ID3D11DeviceContext* context, Copy& c, ID3D11ShaderResourceView* gameSrv) {
    const D3D11_VIEWPORT vp = {0, 0, static_cast<float>(c.width), static_cast<float>(c.height), 0, 1};
    deferred_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    deferred_->VSSetShader(vs_, nullptr, 0);
    if (c.stretched) {
        const float scale[4] = {static_cast<float>(c.askedW) / static_cast<float>(c.width),
                                static_cast<float>(c.askedH) / static_cast<float>(c.height), 0, 0};
        deferred_->UpdateSubresource(stretchCb_, 0, nullptr, scale, 0, 0);
        deferred_->PSSetConstantBuffers(0, 1, &stretchCb_);
        deferred_->PSSetShader(c.depth ? stretchDepthPs_ : stretchColourPs_, nullptr, 0);
    } else {
        deferred_->PSSetShader(c.depth ? depthPs_ : colourPs_, nullptr, 0);
    }
    deferred_->PSSetShaderResources(0, 1, &gameSrv);
    deferred_->RSSetViewports(1, &vp);
    if (c.depth) {
        deferred_->OMSetRenderTargets(0, nullptr, c.dsv);
        deferred_->OMSetDepthStencilState(depthAlways_, 0);
    } else {
        deferred_->OMSetRenderTargets(1, &c.rtv, nullptr);
    }
    deferred_->Draw(3, 0);
    ID3D11CommandList* list = nullptr;
    if (FAILED(deferred_->FinishCommandList(FALSE, &list)) || !list)
        return false;
    Timing t;
    if (timeNext_ && timings_.size() < kMaxTimings) {
        D3D11_QUERY_DESC qd = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        D3D11_QUERY_DESC qt = {D3D11_QUERY_TIMESTAMP, 0};
        if (FAILED(device_->CreateQuery(&qd, &t.disjoint)) || FAILED(device_->CreateQuery(&qt, &t.begin)) ||
            FAILED(device_->CreateQuery(&qt, &t.end))) {
            let_go(t.disjoint);
            let_go(t.begin);
            let_go(t.end);
        }
    }
    timeNext_ = false;
    if (t.disjoint) {
        context->Begin(t.disjoint);
        context->End(t.begin);
    }
    context->ExecuteCommandList(list, TRUE);  // the game's state as it was
    list->Release();
    if (t.disjoint) {
        context->End(t.end);
        context->End(t.disjoint);
        t.depth = c.depth;
        timings_.push_back(t);
    }
    return true;
}

bool AskedCopies::pass(ID3D11DeviceContext* context, ID3D11PixelShader* ps, ID3D11ShaderResourceView* srv,
                       ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv, uint32_t w, uint32_t h) {
    const D3D11_VIEWPORT vp = {0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
    deferred_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    deferred_->VSSetShader(vs_, nullptr, 0);
    deferred_->PSSetShader(ps, nullptr, 0);
    deferred_->PSSetShaderResources(0, 1, &srv);
    deferred_->RSSetViewports(1, &vp);
    if (dsv) {
        deferred_->OMSetRenderTargets(0, nullptr, dsv);
        deferred_->OMSetDepthStencilState(depthAlways_, 0);
    } else {
        deferred_->OMSetRenderTargets(1, &rtv, nullptr);
    }
    deferred_->Draw(3, 0);
    ID3D11CommandList* list = nullptr;
    if (FAILED(deferred_->FinishCommandList(FALSE, &list)) || !list)
        return false;
    context->ExecuteCommandList(list, TRUE);  // the game's state as it was
    list->Release();
    return true;
}

bool AskedCopies::copy_part(ID3D11DeviceContext* context, ID3D11Resource* dst, ID3D11Resource* src, uint32_t w,
                            uint32_t h, std::string& why) {
    why.clear();
    D3D11_TEXTURE2D_DESC sd = {}, dd = {};
    if (!device_ || !context || !w || !h || !texture_desc(src, sd) || !texture_desc(dst, dd)) {
        why = "not two 2D textures";
        return false;
    }
    char line[160];
    if (sd.SampleDesc.Count != dd.SampleDesc.Count || sd.ArraySize != 1 || dd.ArraySize != 1) {
        std::snprintf(line, sizeof(line), "samples x%u -> x%u, layers %u -> %u (only single-layer textures of one sample "
                                          "count are copied)",
                      sd.SampleDesc.Count, dd.SampleDesc.Count, sd.ArraySize, dd.ArraySize);
        why = line;
        return false;
    }
    if (!(sd.BindFlags & D3D11_BIND_SHADER_RESOURCE)) {
        std::snprintf(line, sizeof(line), "the source can't be read by a shader (bind 0x%x)", sd.BindFlags);
        why = line;
        return false;
    }
    const bool depth = (dd.BindFlags & D3D11_BIND_DEPTH_STENCIL) != 0;
    if (!depth && !(dd.BindFlags & D3D11_BIND_RENDER_TARGET)) {
        std::snprintf(line, sizeof(line), "destination has bind 0x%x (neither render target nor depth: no draw can write "
                                          "it), widen it",
                      dd.BindFlags);
        why = line;
        return false;
    }
    const DXGI_FORMAT srvFormat = typed_of(sd.Format);
    const DXGI_FORMAT outFormat = depth ? dsv_of(dd.Format) : typed_of(dd.Format);
    if (srvFormat == DXGI_FORMAT_UNKNOWN || outFormat == DXGI_FORMAT_UNKNOWN) {
        std::snprintf(line, sizeof(line), "formats %u -> %u not handled (an integer or block format)",
                      static_cast<unsigned>(sd.Format), static_cast<unsigned>(dd.Format));
        why = line;
        return false;
    }
    if (!tools(why))
        return false;
    const bool ms = sd.SampleDesc.Count > 1;
    D3D11_SHADER_RESOURCE_VIEW_DESC srd = {};
    srd.Format = srvFormat;
    srd.ViewDimension = ms ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
    srd.Texture2D.MipLevels = 1;
    if (!ms) {
        why = "single-sampled textures aren't copied here";
        return false;
    }
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    bool ok = SUCCEEDED(device_->CreateShaderResourceView(src, &srd, &srv));
    if (ok && depth) {
        D3D11_DEPTH_STENCIL_VIEW_DESC v = {};
        v.Format = outFormat;
        v.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
        ok = SUCCEEDED(device_->CreateDepthStencilView(dst, &v, &dsv));
    } else if (ok) {
        D3D11_RENDER_TARGET_VIEW_DESC v = {};
        v.Format = outFormat;
        v.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
        ok = SUCCEEDED(device_->CreateRenderTargetView(dst, &v, &rtv));
    }
    if (!ok)
        why = "D3D11 refused a view of the source or the destination";
    else if (!pass(context, depth ? depthPs_ : colourPs_, srv, rtv, dsv, w, h)) {
        ok = false;
        why = "the copy's command list couldn't be made";
    }
    let_go(srv);
    let_go(rtv);
    let_go(dsv);
    return ok;
}

bool AskedCopies::resolve_part(ID3D11DeviceContext* context, ID3D11Resource* dst, uint32_t dstSub, ID3D11Resource* src,
                               uint32_t srcSub, uint32_t format, uint32_t w, uint32_t h, std::string& why) {
    why.clear();
    D3D11_TEXTURE2D_DESC sd = {}, dd = {};
    if (!device_ || !context || !w || !h || !texture_desc(src, sd) || !texture_desc(dst, dd)) {
        why = "not two 2D textures";
        return false;
    }
    char line[160];
    if (sd.SampleDesc.Count < 2 || dd.SampleDesc.Count != 1 || sd.ArraySize != 1 || srcSub != 0 ||
        dstSub % std::max(1u, dd.MipLevels) != 0) {
        std::snprintf(line, sizeof(line), "x%u sub %u -> x%u sub %u (only a single-layer multisampled source into a "
                                          "single-sampled destination's mip 0)",
                      sd.SampleDesc.Count, srcSub, dd.SampleDesc.Count, dstSub);
        why = line;
        return false;
    }
    if (!(sd.BindFlags & D3D11_BIND_SHADER_RESOURCE)) {
        std::snprintf(line, sizeof(line), "the source can't be read by a shader (bind 0x%x)", sd.BindFlags);
        why = line;
        return false;
    }
    if (!(dd.BindFlags & D3D11_BIND_RENDER_TARGET)) {
        std::snprintf(line, sizeof(line), "destination has bind 0x%x (no render target: no draw can write it)",
                      dd.BindFlags);
        why = line;
        return false;
    }
    const auto f = static_cast<DXGI_FORMAT>(format);
    if (integer_view(f) || typed_of(f) != f) {
        std::snprintf(line, sizeof(line), "format %u not resolved here (integer, typeless or depth)", format);
        why = line;
        return false;
    }
    if (!tools(why))
        return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC srd = {};
    srd.Format = f;
    srd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
    D3D11_RENDER_TARGET_VIEW_DESC rd = {};
    rd.Format = f;
    const uint32_t slice = dstSub / std::max(1u, dd.MipLevels);
    if (dd.ArraySize > 1) {
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        rd.Texture2DArray.FirstArraySlice = slice;
        rd.Texture2DArray.ArraySize = 1;
    } else {
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    }
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    bool ok = SUCCEEDED(device_->CreateShaderResourceView(src, &srd, &srv)) &&
              SUCCEEDED(device_->CreateRenderTargetView(dst, &rd, &rtv));
    if (!ok)
        why = "D3D11 refused a view of the source or the destination in that format";
    else if (!pass(context, averagePs_, srv, rtv, nullptr, w, h)) {
        ok = false;
        why = "the resolve's command list couldn't be made";
    }
    let_go(srv);
    let_go(rtv);
    return ok;
}

ID3D11ShaderResourceView* AskedCopies::get(ID3D11DeviceContext* context, ID3D11ShaderResourceView* gameSrv,
                                           uint32_t askedW, uint32_t askedH, Outcome& outcome, std::string& why,
                                           uint32_t stretchW, uint32_t stretchH) {
    outcome = Outcome::Skipped;
    why.clear();
    if (!device_ || !context || !gameSrv || !askedW || !askedH) {
        why = "nothing to copy";
        return nullptr;
    }
    const bool stretched = stretchW && stretchH;
    if (stretched && (stretchW < askedW || stretchH < askedH)) {
        why = "a stretch to a size smaller than the eye's part";
        return nullptr;
    }
    const uint32_t width = stretched ? stretchW : askedW, height = stretched ? stretchH : askedH;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    gameSrv->GetDesc(&sd);
    if (sd.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2DMS) {
        why = "not a single-layer multisampled view (an array view isn't copied)";
        return nullptr;
    }
    if (integer_view(sd.Format)) {
        why = "an integer or stencil view (not copied)";
        return nullptr;
    }
    if (!tools(why))
        return nullptr;
    ID3D11Resource* source = nullptr;
    gameSrv->GetResource(&source);
    if (!source) {
        why = "a view without a resource";
        return nullptr;
    }
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    // The source's stamp: which texture sits at this address now.
    uint64_t stamp = 0;
    UINT size = sizeof(stamp);
    if (FAILED(source->GetPrivateData(kCopyStamp, &size, &stamp)) || size != sizeof(stamp))
        stamp = 0;
    auto it = std::find_if(copies_.begin(), copies_.end(), [&](const Copy& c) {
        return c.source == source && c.viewFormat == static_cast<uint32_t>(sd.Format) && c.stretched == stretched;
    });
    if (it != copies_.end() && (it->stamp != stamp || !stamp || it->width != width || it->height != height ||
                                it->askedW != askedW || it->askedH != askedH)) {
        free(*it);  // another texture at the same address (or the asked size changed): made again
        copies_.erase(it);
        it = copies_.end();
    }
    if (it == copies_.end()) {
        if (copies_.size() >= kMaxCopies) {
            free(copies_.front());
            copies_.erase(copies_.begin());
        }
        Copy c;
        if (!make(c, source, gameSrv, width, height, why)) {
            source->Release();
            return nullptr;
        }
        if (!stamp) {
            stamp = nextStamp_++;
            source->SetPrivateData(kCopyStamp, sizeof(stamp), &stamp);
        }
        c.source = source;
        c.stamp = stamp;
        c.askedW = askedW;
        c.askedH = askedH;
        c.stretched = stretched;
        copies_.push_back(c);
        it = copies_.end() - 1;
    }
    source->Release();  // compared only from here
    if (it->dirty) {
        if (!draw(context, *it, gameSrv)) {
            why = "the copy's command list couldn't be made";
            return nullptr;
        }
        it->dirty = false;
        outcome = Outcome::Copied;
        issueMs_ = ms_since(start);
    } else {
        outcome = Outcome::Reused;
    }
    it->srv->AddRef();
    return it->srv;
}

void AskedCopies::written(const void* resource) {
    if (!resource)
        return;
    for (Copy& c : copies_)
        if (c.source == resource)
            c.dirty = true;
}

void AskedCopies::all_written() {
    for (Copy& c : copies_)
        c.dirty = true;
}

bool AskedCopies::tracks(const void* resource) const {
    return resource && std::any_of(copies_.begin(), copies_.end(), [&](const Copy& c) { return c.source == resource; });
}

void AskedCopies::poll(ID3D11DeviceContext* context) {
    for (auto it = timings_.begin(); it != timings_.end();) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d = {};
        if (context->GetData(it->disjoint, &d, sizeof(d), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
            ++it;
            continue;
        }
        UINT64 a = 0, b = 0;
        if (!d.Disjoint && d.Frequency && context->GetData(it->begin, &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
            context->GetData(it->end, &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && b >= a) {
            gpuMs_ = static_cast<double>(b - a) * 1000.0 / static_cast<double>(d.Frequency);
            (it->depth ? gpuMsDepth_ : gpuMsColour_) = gpuMs_;
            ++gpuTimings_;
        }
        let_go(it->disjoint);
        let_go(it->begin);
        let_go(it->end);
        it = timings_.erase(it);
    }
}

void AskedCopies::release() {
    for (Copy& c : copies_)
        free(c);
    copies_.clear();
    for (Timing& t : timings_) {
        let_go(t.disjoint);
        let_go(t.begin);
        let_go(t.end);
    }
    timings_.clear();
    let_go(deferred_);
    let_go(vs_);
    let_go(colourPs_);
    let_go(depthPs_);
    let_go(averagePs_);
    let_go(stretchColourPs_);
    let_go(stretchDepthPs_);
    let_go(stretchCb_);
    let_go(depthAlways_);
    toolsTried_ = toolsOk_ = false;
    toolsWhy_.clear();
    timeNext_ = false;
    device_ = nullptr;
}

}  // namespace acmod
