// SqvfrHost::compare_regions (mod_api/compare_regions.h) on a WARP device through the host table: identical regions
// (brightness 1, nothing differs), a known brightness scale, a known 2-pixel shift, regions of different sizes, a
// multisampled source resolved, the 8-bit formats decoded; refused on a context that isn't the hooked one and when 8
// compares wait; what waits let go at the hooks' uninstall.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "log.h"
#include "mod_api/compare_regions.h"
#include "mod_api/host_services.h"
#include "mod_api/mod.hpp"
#include "test_util.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr char kPattern[] = R"(
cbuffer Pattern : register(b0) { float4 p; };  // x: pixels per pattern unit, y: brightness, zw: offset (pattern units)
float4 VS(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 PS(float4 pos : SV_Position) : SV_Target {
    float2 q = pos.xy / p.x + p.zw;
    float v = 0.5 + 0.3 * sin(q.x * 0.19) * cos(q.y * 0.23) + 0.15 * sin((q.x - q.y) * 0.07);
    return float4(v * p.y, v * p.y * 0.9, v * p.y * 0.8, 1);
}
)";

std::vector<uint8_t> compile(const char* entry, const char* profile) {
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(kPattern, sizeof(kPattern) - 1, "pattern", nullptr, nullptr, entry, profile, 0, 0, &code, &errors)))
        return {};
    const auto* b = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {b, b + code->GetBufferSize()};
}

struct Painter {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> cb;
    bool make(ID3D11Device* d) {
        const auto v = compile("VS", "vs_5_0"), p = compile("PS", "ps_5_0");
        D3D11_BUFFER_DESC b = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        return !v.empty() && !p.empty() && SUCCEEDED(d->CreateVertexShader(v.data(), v.size(), nullptr, &vs)) &&
               SUCCEEDED(d->CreatePixelShader(p.data(), p.size(), nullptr, &ps)) && SUCCEEDED(d->CreateBuffer(&b, nullptr, &cb));
    }
    // A texture of w x h (format, samples) with the pattern drawn in it.
    ComPtr<ID3D11Texture2D> paint(ID3D11Device* d, ID3D11DeviceContext* c, UINT w, UINT h, DXGI_FORMAT f, UINT samples,
                                  float unit, float brightness, float offX = 0, float offY = 0) {
        D3D11_TEXTURE2D_DESC t = {};
        t.Width = w;
        t.Height = h;
        t.MipLevels = t.ArraySize = 1;
        t.Format = f;
        t.SampleDesc.Count = samples;
        t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(d->CreateTexture2D(&t, nullptr, &tex)) || FAILED(d->CreateRenderTargetView(tex.Get(), nullptr, &rtv)))
            return nullptr;
        const float p[4] = {unit, brightness, offX, offY};
        c->UpdateSubresource(cb.Get(), 0, nullptr, p, 0, 0);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(vs.Get(), nullptr, 0);
        c->PSSetShader(ps.Get(), nullptr, 0);
        c->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
        c->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        const D3D11_VIEWPORT v = {0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        c->RSSetViewports(1, &v);
        c->Draw(3, 0);
        c->OMSetRenderTargets(0, nullptr, nullptr);
        return tex;
    }
};

// The log's "compare <tag>:" line (the last one), or empty.
std::string line_for(const std::string& tag) {
    const std::string log = read_text(simqvfr::log_file());
    const std::string key = "compare " + tag + ":";
    const size_t at = log.rfind(key);
    if (at == std::string::npos)
        return {};
    const size_t end = log.find('\n', at);
    return log.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

bool parse(const std::string& line, int& dx, int& dy, double& brightness, double& median, double& differing) {
    const size_t at = line.find("best alignment ");
    return at != std::string::npos &&
           sscanf_s(line.c_str() + at, "best alignment %d,%d, brightness ratio %lf, cell median ratio %lf, differing %lf%%",
                       &dx, &dy, &brightness, &median, &differing) == 5;
}

void noop_draw(void*, int32_t, uint32_t, uint32_t) {}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    const SqvfrHost& host = simqvfr::mod_api::host_table();
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device,
                                      nullptr, &context)),
          "a WARP device");
    Painter painter;
    check(device && painter.make(device.Get()), "the pattern's shaders");
    if (!device || !painter.vs)
        return test_result();
    ID3D11DeviceContext* c = context.Get();

    // Before the hooks: refused, nothing done.
    const ComPtr<ID3D11Texture2D> t = painter.paint(device.Get(), c, 256, 200, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 1);
    const int32_t whole[4] = {0, 0, 256, 200};
    check(host.compare_regions(c, t.Get(), whole, t.Get(), whole, "early") == 0, "no hooks installed: not queued");

    SqvfrD3D11Observers o = {};
    o.size = sizeof(o);
    o.draw = noop_draw;
    check(host.d3d11_hooks_install(c, 1u << SQVFR_D3D11_DRAW, &o) == 1, "the hooks on the device's immediate context");

    ComPtr<ID3D11DeviceContext> deferred;
    device->CreateDeferredContext(0, &deferred);
    check(deferred && host.compare_regions(deferred.Get(), t.Get(), whole, t.Get(), whole, "other") == 0,
          "another context than the hooked one: not queued");

    // The cases, each queued now and read back on later calls.
    const ComPtr<ID3D11Texture2D> half = painter.paint(device.Get(), c, 256, 200, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, 1, 1);
    const ComPtr<ID3D11Texture2D> dim = painter.paint(device.Get(), c, 256, 200, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, 1, 0.8f);
    const ComPtr<ID3D11Texture2D> big = painter.paint(device.Get(), c, 512, 400, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, 2, 1);
    const ComPtr<ID3D11Texture2D> ms = painter.paint(device.Get(), c, 256, 200, DXGI_FORMAT_R16G16B16A16_FLOAT, 4, 1, 1);
    const ComPtr<ID3D11Texture2D> r11 = painter.paint(device.Get(), c, 256, 200, DXGI_FORMAT_R11G11B10_FLOAT, 1, 1, 1);
    check(half && dim && big && ms && r11, "the test's textures painted (RGBA16F, R11G11B10F, 4x MSAA)");
    const int32_t inner[4] = {10, 10, 200, 150}, shifted[4] = {12, 10, 200, 150};
    int queued = 0;
    queued += sqvfr::compare_regions(&host, c, t.Get(), whole, t.Get(), whole, "same8") ? 1 : 0;
    queued += sqvfr::compare_regions(&host, c, half.Get(), whole, dim.Get(), whole, "dimmed") ? 1 : 0;
    queued += sqvfr::compare_regions(&host, c, half.Get(), inner, half.Get(), shifted, "shifted") ? 1 : 0;
    queued += sqvfr::compare_regions(&host, c, half.Get(), whole, big.Get(), {0, 0, 512, 400}, "sizes") ? 1 : 0;
    queued += sqvfr::compare_regions(&host, c, half.Get(), whole, ms.Get(), whole, "msaa") ? 1 : 0;
    queued += sqvfr::compare_regions(&host, c, half.Get(), whole, r11.Get(), whole, "r11") ? 1 : 0;
    check(queued == 6, "six compares queued");
    const int32_t outside[4] = {100, 100, 200, 150};
    check(!sqvfr::compare_regions(&host, c, half.Get(), outside, half.Get(), whole, "outside"),
          "a region outside its texture: not queued");
    check(sqvfr::compare_regions_poll(&host, c) == 0, "the first poll reads nothing back (a frame at least)");
    int logged = 0;
    for (int i = 0; i < 50 && logged < 6; ++i) {
        c->Flush();
        logged += sqvfr::compare_regions_poll(&host, c);
        Sleep(5);
    }
    char what[400];
    std::snprintf(what, sizeof(what), "all six read back within a few polls, none at the first (%d)", logged);
    check(logged == 6, what);

    struct Expect {
        const char* tag;
        int dx, dy;
        double brightness, tolerance, differingMax;
    } const expect[] = {
        {"same8", 0, 0, 1.0, 1e-4, 0.0},  {"dimmed", 0, 0, 0.8, 0.002, 0.0}, {"shifted", -2, 0, 1.0, 1e-3, 0.0},
        {"sizes", 0, 0, 1.0, 0.01, 2.0},  {"msaa", 0, 0, 1.0, 1e-4, 0.0},    {"r11", 0, 0, 1.0, 0.01, 0.0},
    };
    for (const Expect& e : expect) {
        const std::string line = line_for(e.tag);
        int dx = 99, dy = 99;
        double b = 0, m = 0, d = 100;
        const bool ok = parse(line, dx, dy, b, m, d);
        std::snprintf(what, sizeof(what), "%s: %s", e.tag, line.empty() ? "(no line)" : line.c_str());
        check(ok && dx == e.dx && dy == e.dy && close_to(b, e.brightness, e.tolerance) &&
                  close_to(m, e.brightness, e.tolerance * 2 + 1e-4) && d <= e.differingMax,
              what);
    }
    check(line_for("same8").find("256x200 of 256x200 R8G8B8A8_UNORM x1") != std::string::npos &&
              line_for("sizes").find("B 512x400 of 512x400") != std::string::npos,
          "the line names each region, its texture's size and format");

    // The numbers back (compare_result): the oldest per tag, taken; the luminance percentiles beside the line's measures.
    {
        SqvfrCompareResult r;
        const bool got = sqvfr::compare_result(&host, c, "dimmed", r);
        std::snprintf(what, sizeof(what),
                      "compare_result(dimmed): brightness %.4f, cell median %.4f, mean B / A %.4f, p10 %.4f, p50 %.4f, "
                      "p90 %.4f, size %u",
                      r.brightness, r.cellMedian, r.meanA > 0 ? r.meanB / r.meanA : 0, r.p10A > 0 ? r.p10B / r.p10A : 0,
                      r.p50A > 0 ? r.p50B / r.p50A : 0, r.p90A > 0 ? r.p90B / r.p90A : 0, r.size);
        check(got && r.size == sizeof(SqvfrCompareResult) && r.width == 256 && r.height == 200 &&
                  close_to(r.brightness, 0.8, 0.002) && close_to(r.meanB / r.meanA, 0.8, 0.002) &&
                  close_to(r.p10B / r.p10A, 0.8, 0.01) && close_to(r.p50B / r.p50A, 0.8, 0.01) &&
                  close_to(r.p90B / r.p90A, 0.8, 0.01) && r.p10A < r.p50A && r.p50A < r.p90A &&
                  close_to(r.tolerance, 0.10, 1e-9),
              what);
        check(!sqvfr::compare_result(&host, c, "dimmed", r), "taken: the same tag again gives none");
        check(!sqvfr::compare_result(&host, c, "never queued", r) && host.compare_result(c, nullptr, &r) == 0,
              "a tag never compared, or none: nothing");
        SqvfrCompareResult shorter = {};
        shorter.size = static_cast<uint32_t>(offsetof(SqvfrCompareResult, tolerance));
        shorter.differingPct = -1;
        check(host.compare_result(c, "same8", &shorter) == 1 && shorter.size == offsetof(SqvfrCompareResult, tolerance) &&
                  close_to(shorter.brightness, 1.0, 1e-4) && shorter.differingPct == 0,
              "an older mod's shorter struct: filled as far as it reaches");
        check(line_for("dimmed").find("luminance A mean") != std::string::npos &&
                  line_for("dimmed").find("B / A mean 0.8") != std::string::npos,
              "the line gives the luminance mean and percentiles of each region and their ratios");
        SqvfrHost oldCore = host;
        oldCore.size = static_cast<uint32_t>(offsetof(SqvfrHost, compare_result));
        check(!sqvfr::compare_result(&oldCore, c, "shifted", r) &&
                  !sqvfr::save_region(&oldCore, c, t.Get(), whole, "old"),
              "a core without the entries: mod.hpp's helpers say no");
    }

    // A region saved as a PNG (save_region): 8-bit as it is, float tonemapped; written at a later poll, named in the log.
    {
        const size_t logStart = read_text(simqvfr::log_file()).size();  // (the log goes on from earlier runs)
        const int32_t corner[4] = {0, 0, 128, 100};
        check(sqvfr::save_region(&host, c, t.Get(), corner, "save test/8bit") &&
                  sqvfr::save_region(&host, c, ms.Get(), whole, "save-test-float"),
              "two saves queued (8-bit, 4x MSAA float)");
        check(!sqvfr::save_region(&host, deferred.Get(), t.Get(), corner, "other"), "another context: not queued");
        const std::wstring dir = simqvfr::captures_directory();
        bool written = false;
        for (int i = 0; i < 50 && !written; ++i) {
            c->Flush();
            sqvfr::compare_regions_poll(&host, c);
            const std::string log = read_text(simqvfr::log_file()).substr(logStart);
            written = log.find("save save test/8bit: written") != std::string::npos &&
                      log.find("save save-test-float: written") != std::string::npos;
            Sleep(5);
        }
        check(written, "both written, each named in the log");
        WIN32_FIND_DATAW f = {};
        int files = 0;
        const HANDLE h = FindFirstFileW((dir + L"\\save*test*.png").c_str(), &f);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                ++files;
                DeleteFileW((dir + L"\\" + f.cFileName).c_str());
            } while (FindNextFileW(h, &f));
            FindClose(h);
        }
        std::snprintf(what, sizeof(what), "two PNG files in the captures folder (removed again): %d found in %ls", files,
                      dir.c_str());
        check(files == 2, what);
        const std::string log = read_text(simqvfr::log_file()).substr(logStart);
        check(log.find("save_test_8bit-") != std::string::npos && log.find("(128x100,") != std::string::npos &&
                  log.find("8-bit as it is") != std::string::npos &&
                  log.find("float, tonemapped x / (1 + x)") != std::string::npos,
              "the file's name made safe, the 8-bit at its size, the float tonemapped");
    }

    // The queue's bound: 8 waiting, the 9th refused with a counted line.
    int accepted = 0;
    for (int i = 0; i < 9; ++i)
        accepted += sqvfr::compare_regions(&host, c, t.Get(), whole, t.Get(), whole, "full") ? 1 : 0;
    check(accepted == 8 && read_text(simqvfr::log_file()).find("compare full: not queued: 8 compares already waiting") !=
                               std::string::npos,
          "8 waiting: the 9th not queued, and the log says so");
    host.d3d11_hooks_uninstall();
    check(read_text(simqvfr::log_file()).find("compare: 8 compares not read back before the hooks were removed: dropped") !=
              std::string::npos,
          "the hooks' uninstall lets the waiting compares go, logged");
    check(sqvfr::compare_regions_poll(&host, c) == 0 &&
              host.compare_regions(c, t.Get(), whole, t.Get(), whole, "after") == 0,
          "after the uninstall: nothing queued, nothing read");
    {
        SqvfrHost oldCore = host;
        oldCore.size = static_cast<uint32_t>(offsetof(SqvfrHost, compare_regions));
        check(!sqvfr::compare_regions(&oldCore, c, t.Get(), whole, t.Get(), whole, "old"),
              "a core without the entry: mod.hpp's helper says no");
    }
    return test_result();
}
