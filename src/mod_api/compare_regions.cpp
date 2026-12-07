// SqvfrHost::compare_regions (compare_regions.h).
#include "compare_regions.h"

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "../engine/context_hooks.h"
#include "../engine/image_compare.h"
#include "../engine/texture_widen_record.h"
#include "../log.h"
#include "../probe/d3d11_capture.h"

namespace simqvfr::mod_api {

namespace {

using Microsoft::WRL::ComPtr;
namespace ch = simqvfr::context_hooks;

// A full-screen triangle; each output pixel the mean of taps x taps points over its footprint in the source region
// (linear filtered, or a multisampled source's samples averaged at the nearest texel), gamma-encoded 8-bit decoded.
// At one source pixel per output pixel and one tap, each output pixel is its source texel exactly.
constexpr char kShader[] = R"(
cbuffer Region : register(b0) {
    float4 rect;   // the source region: x, y, width, height (pixels)
    float4 sizes;  // the source texture's width, height; the output's width, height
    uint taps;
    uint decode;
    uint samples;
    uint unused;
};
float3 to_linear(float3 c) {
    float3 low = c / 12.92, high = pow((c + 0.055) / 1.055, 2.4);
    return float3(c.r <= 0.04045 ? low.r : high.r, c.g <= 0.04045 ? low.g : high.g, c.b <= 0.04045 ? low.b : high.b);
}
float4 VS(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
#ifdef MS
Texture2DMS<float4> source : register(t0);
float4 fetch(float2 p) {
    int2 q = clamp(int2(floor(p)), int2(0, 0), int2(sizes.xy) - 1);
    float4 sum = 0;
    for (uint s = 0; s < samples; ++s) {
        float4 v = source.Load(q, s);
        if (decode != 0) v.rgb = to_linear(saturate(v.rgb));
        sum += v;
    }
    return sum / samples;
}
#else
Texture2D<float4> source : register(t0);
SamplerState linearClamp : register(s0);
float4 fetch(float2 p) {
    float4 v = source.SampleLevel(linearClamp, p / sizes.xy, 0);
    if (decode != 0) v.rgb = to_linear(saturate(v.rgb));
    return v;
}
#endif
float4 PS(float4 position : SV_Position) : SV_Target {
    float2 scale = rect.zw / sizes.zw;
    float4 sum = 0;
    for (uint j = 0; j < taps; ++j)
        for (uint i = 0; i < taps; ++i)
            sum += fetch(rect.xy + (floor(position.xy) + (float2(i, j) + 0.5) / taps) * scale);
    return sum / (taps * taps);
}
)";

struct Constants {
    float rect[4];
    float sizes[4];
    uint32_t taps, decode, samples, unused;
};

// The format a shader reads a game texture's colour through; `decode`: gamma-encoded 8-bit, decoded in the shader.
DXGI_FORMAT view_format(DXGI_FORMAT f, bool& decode) {
    decode = false;
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
            decode = true;
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
            decode = true;
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
            decode = true;
            return DXGI_FORMAT_B8G8R8X8_UNORM;
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
        case DXGI_FORMAT_R11G11B10_FLOAT: return DXGI_FORMAT_R11G11B10_FLOAT;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_UNORM: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}

const char* format_name(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return "R8G8B8A8_TYPELESS";
        case DXGI_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "R8G8B8A8_UNORM_SRGB";
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return "B8G8R8A8_TYPELESS";
        case DXGI_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return "B8G8R8A8_UNORM_SRGB";
        case DXGI_FORMAT_R11G11B10_FLOAT: return "R11G11B10_FLOAT";
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return "R16G16B16A16_TYPELESS";
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return "R16G16B16A16_FLOAT";
        default: return "other";
    }
}

struct Waiting {
    std::string tag;
    std::string sources;  // "A 2595x2084 R8G8B8A8_UNORM x1, B ..."
    int width = 0, height = 0;
    ComPtr<ID3D11Texture2D> staging[2];
    int calls = 0;
    bool save = false;    // save_region's: staging[0] only, written as a PNG
    bool decoded = false; // (a save) the source was gamma-encoded 8-bit, decoded in the shader: encoded back as it is
};

struct Result {
    std::string tag;
    SqvfrCompareResult r = {};
};

struct State {
    std::mutex mutex;
    ComPtr<ID3D11Device> device;
    ID3D11DeviceContext* context = nullptr;  // the immediate context the objects are for (compared only)
    ComPtr<ID3D11DeviceContext> deferred;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps, psMs;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11SamplerState> sampler;
    bool failed = false;  // the objects couldn't be made on this device (logged)
    std::deque<Waiting> waiting;
    std::deque<Result> results;  // compare_result's, the last kCompareResultsKept
    uint64_t dropped = 0, lost = 0, logged = 0;
    uint32_t saves = 0;  // save_region's files written or queued, the process's
    std::vector<std::string> refusedSaid;  // the refusals logged once each
};

State& state() {
    static State s;
    return s;
}

void say_once(State& s, const std::string& line) {
    if (std::find(s.refusedSaid.begin(), s.refusedSaid.end(), line) != s.refusedSaid.end() || s.refusedSaid.size() > 64)
        return;
    s.refusedSaid.push_back(line);
    log_line(line.c_str());
}

std::vector<uint8_t> compile(const char* entry, const char* profile, bool ms) {
    const D3D_SHADER_MACRO defines[] = {{"MS", "1"}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "compare_regions", ms ? defines : nullptr, nullptr, entry, profile,
                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
        return {};
    const auto* p = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {p, p + code->GetBufferSize()};
}

void release_locked(State& s) {
    s.waiting.clear();
    s.results.clear();
    s.deferred.Reset();
    s.vs.Reset();
    s.ps.Reset();
    s.psMs.Reset();
    s.constants.Reset();
    s.sampler.Reset();
    s.device.Reset();
    s.context = nullptr;
    s.failed = false;
}

// The objects for `context`'s device, made once per device. False: none (logged once).
bool ready_locked(State& s, ID3D11DeviceContext* context) {
    if (s.context == context && (s.failed || s.deferred))
        return !s.failed;
    if (!s.waiting.empty()) {
        s.lost += s.waiting.size();
        logf("compare: %zu waiting compare%s dropped: another context", s.waiting.size(), s.waiting.size() == 1 ? "" : "s");
    }
    release_locked(s);
    s.context = context;
    context->GetDevice(&s.device);
    const std::vector<uint8_t> vs = compile("VS", "vs_5_0", false), ps = compile("PS", "ps_5_0", false),
                               psMs = compile("PS", "ps_5_0", true);
    D3D11_BUFFER_DESC cb = {};
    cb.ByteWidth = sizeof(Constants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    const bool ok = s.device && !vs.empty() && !ps.empty() && !psMs.empty() &&
                    SUCCEEDED(s.device->CreateVertexShader(vs.data(), vs.size(), nullptr, &s.vs)) &&
                    SUCCEEDED(s.device->CreatePixelShader(ps.data(), ps.size(), nullptr, &s.ps)) &&
                    SUCCEEDED(s.device->CreatePixelShader(psMs.data(), psMs.size(), nullptr, &s.psMs)) &&
                    SUCCEEDED(s.device->CreateBuffer(&cb, nullptr, &s.constants)) &&
                    SUCCEEDED(s.device->CreateSamplerState(&sd, &s.sampler)) &&
                    SUCCEEDED(s.device->CreateDeferredContext(0, &s.deferred));
    if (!ok) {
        const ComPtr<ID3D11Device> device = s.device;
        release_locked(s);
        s.context = context;
        s.device = device;
        s.failed = true;
        log_line("compare: the service's shaders or deferred context couldn't be made on this device: no compares");
    }
    return ok;
}

// Region `r` of `texture` drawn into a new outW x outH RGBA16F texture of ours (recorded on the deferred context), copied
// to `staging`. False: `why` says what it can't read.
bool record_region(State& s, ID3D11Texture2D* texture, const int32_t r[4], int outW, int outH,
                   ComPtr<ID3D11Texture2D>& staging, std::string& label, std::string& why, bool* decoded = nullptr) {
    D3D11_TEXTURE2D_DESC d = {};
    simqvfr::widen::real_texture_desc(texture, d);  // a widened texture's real size (texture_widen.h)
    char text[128];
    std::snprintf(text, sizeof(text), "%dx%d of %ux%u %s x%u", r[2], r[3], d.Width, d.Height, format_name(d.Format),
                  d.SampleDesc.Count);
    label = text;
    bool decode = false;
    const DXGI_FORMAT viewFormat = view_format(d.Format, decode);
    if (decoded)  // decoded by the shader, or by an _SRGB view
        *decoded = decode || viewFormat == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || viewFormat == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
                   viewFormat == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
    if (r[0] < 0 || r[1] < 0 || r[2] <= 0 || r[3] <= 0 || static_cast<int64_t>(r[0]) + r[2] > d.Width ||
        static_cast<int64_t>(r[1]) + r[3] > d.Height) {
        why = "a region outside its texture (" + label + ")";
        return false;
    }
    if (viewFormat == DXGI_FORMAT_UNKNOWN) {
        why = std::string("a format it doesn't read (") + label + ")";
        return false;
    }
    if (!(d.BindFlags & D3D11_BIND_SHADER_RESOURCE)) {
        why = "a texture shaders can't read (" + label + ")";
        return false;
    }
    ComPtr<ID3D11Device> device;
    texture->GetDevice(&device);
    if (device.Get() != s.device.Get()) {
        why = "a texture of another device";
        return false;
    }
    const bool ms = d.SampleDesc.Count > 1;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.Format = viewFormat;
    if (ms) {
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
    } else if (d.ArraySize > 1) {
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        sv.Texture2DArray.MipLevels = 1;
        sv.Texture2DArray.ArraySize = 1;
    } else {
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = 1;
    }
    if (ms && d.ArraySize > 1) {
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY;
        sv.Texture2DMSArray.ArraySize = 1;
    }
    ComPtr<ID3D11ShaderResourceView> srv;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = static_cast<UINT>(outW);
    td.Height = static_cast<UINT>(outH);
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target;
    ComPtr<ID3D11RenderTargetView> rtv;
    D3D11_TEXTURE2D_DESC st = td;
    st.Usage = D3D11_USAGE_STAGING;
    st.BindFlags = 0;
    st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(s.device->CreateShaderResourceView(texture, &sv, &srv)) ||
        FAILED(s.device->CreateTexture2D(&td, nullptr, &target)) ||
        FAILED(s.device->CreateRenderTargetView(target.Get(), nullptr, &rtv)) ||
        FAILED(s.device->CreateTexture2D(&st, nullptr, &staging))) {
        why = "its views or our textures couldn't be made (" + label + ")";
        return false;
    }
    Constants c = {};
    c.rect[0] = static_cast<float>(r[0]);
    c.rect[1] = static_cast<float>(r[1]);
    c.rect[2] = static_cast<float>(r[2]);
    c.rect[3] = static_cast<float>(r[3]);
    c.sizes[0] = static_cast<float>(d.Width);
    c.sizes[1] = static_cast<float>(d.Height);
    c.sizes[2] = static_cast<float>(outW);
    c.sizes[3] = static_cast<float>(outH);
    const double footprint = std::max(static_cast<double>(r[2]) / outW, static_cast<double>(r[3]) / outH);
    c.taps = static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(footprint - 1e-6)), 1, 8));
    c.decode = decode ? 1u : 0u;
    c.samples = std::max(1u, d.SampleDesc.Count);
    ID3D11DeviceContext* dc = s.deferred.Get();
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(dc->Map(s.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        why = "its constants couldn't be written";
        return false;
    }
    std::memcpy(m.pData, &c, sizeof(c));
    dc->Unmap(s.constants.Get(), 0);
    dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    dc->VSSetShader(s.vs.Get(), nullptr, 0);
    dc->PSSetShader(ms ? s.psMs.Get() : s.ps.Get(), nullptr, 0);
    ID3D11ShaderResourceView* views[] = {srv.Get()};
    dc->PSSetShaderResources(0, 1, views);
    ID3D11SamplerState* samplers[] = {s.sampler.Get()};
    dc->PSSetSamplers(0, 1, samplers);
    ID3D11Buffer* buffers[] = {s.constants.Get()};
    dc->PSSetConstantBuffers(0, 1, buffers);
    ID3D11RenderTargetView* targets[] = {rtv.Get()};
    dc->OMSetRenderTargets(1, targets, nullptr);
    const D3D11_VIEWPORT viewport = {0, 0, static_cast<float>(outW), static_cast<float>(outH), 0, 1};
    dc->RSSetViewports(1, &viewport);
    dc->Draw(3, 0);
    ID3D11ShaderResourceView* none[] = {nullptr};
    dc->PSSetShaderResources(0, 1, none);
    dc->OMSetRenderTargets(0, nullptr, nullptr);
    dc->CopyResource(staging.Get(), target.Get());
    return true;
}

// A staging texture's halves (RGBA16F), without waiting: false while the GPU isn't done.
bool read_halves(ID3D11DeviceContext* context, ID3D11Texture2D* staging, int w, int h, std::vector<uint16_t>& out,
                 HRESULT& hr) {
    D3D11_MAPPED_SUBRESOURCE m = {};
    hr = context->Map(staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
    if (hr != S_OK || !m.pData)
        return false;
    out.resize(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y)
        std::memcpy(out.data() + static_cast<size_t>(y) * w * 4, static_cast<const uint8_t*>(m.pData) + y * m.RowPitch,
                    static_cast<size_t>(w) * 8);
    context->Unmap(staging, 0);
    return true;
}

// The luminance's mean and its 10th, 50th and 90th percentiles.
void luminance_stats(const std::vector<float>& l, double& mean, double& p10, double& p50, double& p90) {
    mean = p10 = p50 = p90 = 0;
    if (l.empty())
        return;
    std::vector<float> v(l);
    double sum = 0;
    for (float x : v)
        sum += x;
    mean = sum / static_cast<double>(v.size());
    const auto at = [&](double q) {
        const size_t k = std::min(v.size() - 1, static_cast<size_t>(q * static_cast<double>(v.size() - 1) + 0.5));
        std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
        return static_cast<double>(v[k]);
    };
    p10 = at(0.10);
    p50 = at(0.50);
    p90 = at(0.90);
}

uint8_t to_srgb8(float linear) {
    const double c = std::clamp(static_cast<double>(linear), 0.0, 1.0);
    const double e = c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1 / 2.4) - 0.055;
    return static_cast<uint8_t>(std::clamp(std::lround(e * 255.0), 0L, 255L));
}

std::string file_safe(const std::string& tag) {
    std::string out;
    for (char ch : tag)
        out += (std::isalnum(static_cast<unsigned char>(ch)) || ch == '-' || ch == '_') ? ch : '_';
    return out.empty() ? std::string("region") : out.substr(0, 96);
}

// A save's read-back, as a PNG in the captures folder (logged).
void write_save(const Waiting& w, const std::vector<uint16_t>& px, uint32_t n) {
    std::vector<uint8_t> bgra(static_cast<size_t>(w.width) * w.height * 4);
    for (size_t i = 0; i < static_cast<size_t>(w.width) * w.height; ++i) {
        float c[3];
        for (int k = 0; k < 3; ++k) {
            float v = std::max(0.0f, compare_half_to_float(px[i * 4 + k]));
            if (!w.decoded)
                v = v / (1.0f + v);  // float colour: tonemapped simply
            c[k] = v;
        }
        bgra[i * 4 + 0] = to_srgb8(c[2]);
        bgra[i * 4 + 1] = to_srgb8(c[1]);
        bgra[i * 4 + 2] = to_srgb8(c[0]);
        bgra[i * 4 + 3] = 255;
    }
    const std::wstring dir = captures_directory();
    const std::string name = file_safe(w.tag) + "-" + std::to_string(n) + ".png";
    const std::filesystem::path path = std::filesystem::path(dir) / std::filesystem::path(name);
    const bool ok = write_png_bgra(path.wstring(), bgra, static_cast<unsigned>(w.width), static_cast<unsigned>(w.height));
    logf("save %s: %s %ls (%dx%d, from %s; %s)", w.tag.c_str(), ok ? "written" : "NOT written", path.c_str(), w.width,
         w.height, w.sources.c_str(), w.decoded ? "8-bit as it is" : "float, tonemapped x / (1 + x)");
}

int poll_locked(State& s, ID3D11DeviceContext* context) {
    int logged = 0;
    for (auto it = s.waiting.begin(); it != s.waiting.end();) {
        Waiting& w = *it;
        if (++w.calls < kCompareReadAfter) {
            ++it;
            continue;
        }
        std::vector<uint16_t> a, b;
        HRESULT ha = S_OK, hb = S_OK;
        const bool gotA = read_halves(context, w.staging[0].Get(), w.width, w.height, a, ha);
        const bool gotB = gotA && (w.save || read_halves(context, w.staging[1].Get(), w.width, w.height, b, hb));
        if (!gotA || !gotB) {
            const HRESULT hr = gotA ? hb : ha;
            if ((hr == DXGI_ERROR_WAS_STILL_DRAWING || hr == S_OK) && w.calls < kCompareGiveUpAfter) {
                ++it;
                continue;
            }
            ++s.lost;
            logf("%s %s: not read back (%s after %d calls): dropped", w.save ? "save" : "compare", w.tag.c_str(),
                 hr == DXGI_ERROR_WAS_STILL_DRAWING ? "still drawing" : "the read failed", w.calls);
            it = s.waiting.erase(it);
            continue;
        }
        if (w.save) {
            write_save(w, a, ++s.saves);
            it = s.waiting.erase(it);
            continue;
        }
        const std::vector<float> la = luminance_rgba16f(a, static_cast<unsigned>(w.width), static_cast<unsigned>(w.height));
        const std::vector<float> lb = luminance_rgba16f(b, static_cast<unsigned>(w.width), static_cast<unsigned>(w.height));
        CellDiffering cells;
        const ImageComparison c = compare_luminance_levelled(la, lb, static_cast<unsigned>(w.width),
                                                             static_cast<unsigned>(w.height), 4, kCompareCellTolerance, cells);
        Result res;
        res.tag = w.tag;
        SqvfrCompareResult& r = res.r;
        r.size = sizeof(r);
        r.width = w.width;
        r.height = w.height;
        luminance_stats(la, r.meanA, r.p10A, r.p50A, r.p90A);
        luminance_stats(lb, r.meanB, r.p10B, r.p50B, r.p90B);
        r.tolerance = kCompareCellTolerance;
        const auto ratio = [](double b, double a) { return a > 1e-9 ? b / a : 0.0; };
        if (c.ok) {
            r.dx = c.shiftX;
            r.dy = c.shiftY;
            r.brightness = c.brightness;
            r.cellMedian = c.cellMedian;
            r.differingPct = cells.pct;
            logf("compare %s: %dx%d (%s), best alignment %+d,%+d, brightness ratio %.4f, cell median ratio %.4f, "
                 "differing %.1f%% of %d cells (cells whose B / A is off the brightness ratio by more than %.0f%%); "
                 "luminance A mean %.4g p10 %.4g p50 %.4g p90 %.4g, B mean %.4g p10 %.4g p50 %.4g p90 %.4g; B / A mean "
                 "%.4f p10 %.4f p50 %.4f p90 %.4f",
                 w.tag.c_str(), w.width, w.height, w.sources.c_str(), c.shiftX, c.shiftY, c.brightness, c.cellMedian,
                 cells.pct, cells.cells, kCompareCellTolerance * 100, r.meanA, r.p10A, r.p50A, r.p90A, r.meanB, r.p10B,
                 r.p50B, r.p90B, ratio(r.meanB, r.meanA), ratio(r.p10B, r.p10A), ratio(r.p50B, r.p50A),
                 ratio(r.p90B, r.p90A));
            if (s.results.size() >= static_cast<size_t>(kCompareResultsKept))
                s.results.pop_front();
            s.results.push_back(std::move(res));
        } else
            logf("compare %s: %dx%d (%s): too small to compare (64 x 64 at least)", w.tag.c_str(), w.width, w.height,
                 w.sources.c_str());
        ++s.logged;
        ++logged;
        it = s.waiting.erase(it);
    }
    return logged;
}

size_t count_waiting(const State& s, bool saves) {
    size_t n = 0;
    for (const Waiting& w : s.waiting)
        n += w.save == saves ? 1 : 0;
    return n;
}

}  // namespace

void compare_size(int w, int h, int& outW, int& outH) {
    const int longer = std::max(w, h);
    const double scale = longer > kCompareMaxSide ? static_cast<double>(kCompareMaxSide) / longer : 1.0;
    outW = std::max(1, static_cast<int>(std::lround(w * scale)));
    outH = std::max(1, static_cast<int>(std::lround(h * scale)));
}

int32_t compare_regions(void* contextPointer, void* textureA, const int32_t rectA[4], void* textureB,
                        const int32_t rectB[4], const char* tag) {
    auto* context = static_cast<ID3D11DeviceContext*>(contextPointer);
    if (!context || context != ch::observed_context() || !ch::installed())
        return 0;
    State& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    const std::string name = tag && *tag ? tag : "(untagged)";
    if (!textureA) {
        if (s.context != context || s.waiting.empty())
            return 0;
        const ch::Bypass ours;
        return poll_locked(s, context);
    }
    if (!rectA || !textureB || !rectB)
        return 0;
    if (!ready_locked(s, context))
        return 0;
    if (count_waiting(s, false) >= static_cast<size_t>(kCompareMaxWaiting)) {
        ++s.dropped;
        if (s.dropped <= 3 || s.dropped % 100 == 0)
            logf("compare %s: not queued: %d compares already waiting to be read back (%llu dropped so far)", name.c_str(),
                 kCompareMaxWaiting, static_cast<unsigned long long>(s.dropped));
        return 0;
    }
    ComPtr<ID3D11Texture2D> a, b;
    if (FAILED(static_cast<IUnknown*>(textureA)->QueryInterface(IID_PPV_ARGS(&a))) ||
        FAILED(static_cast<IUnknown*>(textureB)->QueryInterface(IID_PPV_ARGS(&b)))) {
        say_once(s, "compare " + name + ": not queued: a resource that isn't a 2D texture");
        return 0;
    }
    Waiting w;
    w.tag = name;
    compare_size(rectA[2], rectA[3], w.width, w.height);
    std::string labelA, labelB, why;
    if (!record_region(s, a.Get(), rectA, w.width, w.height, w.staging[0], labelA, why) ||
        !record_region(s, b.Get(), rectB, w.width, w.height, w.staging[1], labelB, why)) {
        ComPtr<ID3D11CommandList> discard;
        s.deferred->FinishCommandList(FALSE, &discard);  // what was recorded goes nowhere
        say_once(s, "compare " + name + ": not queued: " + why);
        return 0;
    }
    ComPtr<ID3D11CommandList> list;
    if (FAILED(s.deferred->FinishCommandList(FALSE, &list)) || !list) {
        say_once(s, "compare " + name + ": not queued: the command list couldn't be finished");
        return 0;
    }
    {
        const ch::Bypass ours;
        context->ExecuteCommandList(list.Get(), TRUE);  // the game's state as it was
    }
    w.sources = "A " + labelA + ", B " + labelB;
    s.waiting.push_back(std::move(w));
    return 1;
}

int32_t compare_result(void* contextPointer, const char* tag, SqvfrCompareResult* out) {
    if (!contextPointer || !tag || !out || out->size < sizeof(uint32_t))
        return 0;
    State& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    for (auto it = s.results.begin(); it != s.results.end(); ++it) {
        if (it->tag != tag)
            continue;
        const uint32_t size = std::min<uint32_t>(out->size, static_cast<uint32_t>(sizeof(SqvfrCompareResult)));
        SqvfrCompareResult r = it->r;
        r.size = size;
        std::memcpy(out, &r, size);
        s.results.erase(it);
        return 1;
    }
    return 0;
}

int32_t save_region(void* contextPointer, void* texture, const int32_t rect[4], const char* tag) {
    auto* context = static_cast<ID3D11DeviceContext*>(contextPointer);
    if (!context || !texture || !rect || context != ch::observed_context() || !ch::installed())
        return 0;
    State& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    const std::string name = tag && *tag ? tag : "region";
    if (s.saves + count_waiting(s, true) >= static_cast<uint32_t>(kSaveMaxFiles)) {
        say_once(s, "save: not queued: " + std::to_string(kSaveMaxFiles) + " files already written this launch");
        return 0;
    }
    if (count_waiting(s, true) >= static_cast<size_t>(kSaveMaxWaiting)) {
        logf("save %s: not queued: %d saves already waiting to be read back", name.c_str(), kSaveMaxWaiting);
        return 0;
    }
    if (!ready_locked(s, context))
        return 0;
    ComPtr<ID3D11Texture2D> t;
    if (FAILED(static_cast<IUnknown*>(texture)->QueryInterface(IID_PPV_ARGS(&t)))) {
        say_once(s, "save " + name + ": not queued: a resource that isn't a 2D texture");
        return 0;
    }
    Waiting w;
    w.tag = name;
    w.save = true;
    {
        const int longer = std::max(rect[2], rect[3]);
        const double scale = longer > kSaveMaxSide ? static_cast<double>(kSaveMaxSide) / longer : 1.0;
        w.width = std::max(1, static_cast<int>(std::lround(rect[2] * scale)));
        w.height = std::max(1, static_cast<int>(std::lround(rect[3] * scale)));
    }
    std::string label, why;
    if (!record_region(s, t.Get(), rect, w.width, w.height, w.staging[0], label, why, &w.decoded)) {
        ComPtr<ID3D11CommandList> discard;
        s.deferred->FinishCommandList(FALSE, &discard);
        say_once(s, "save " + name + ": not queued: " + why);
        return 0;
    }
    ComPtr<ID3D11CommandList> list;
    if (FAILED(s.deferred->FinishCommandList(FALSE, &list)) || !list) {
        say_once(s, "save " + name + ": not queued: the command list couldn't be finished");
        return 0;
    }
    {
        const ch::Bypass ours;
        context->ExecuteCommandList(list.Get(), TRUE);
    }
    w.sources = label;
    s.waiting.push_back(std::move(w));
    return 1;
}

void compare_regions_release() {
    State& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.waiting.empty()) {
        s.lost += s.waiting.size();
        logf("compare: %zu compare%s not read back before the hooks were removed: dropped", s.waiting.size(),
             s.waiting.size() == 1 ? "" : "s");
    }
    release_locked(s);
    s.refusedSaid.clear();
}

}  // namespace simqvfr::mod_api
