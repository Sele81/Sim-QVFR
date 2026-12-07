// Texture widening (texture_widen.h).
#include "texture_widen.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#include "multi_view_shaders.h"
#include "object_vtable.h"
#include "../log.h"

namespace simqvfr::widen {
namespace {

using Record = WidenedRecord;

std::mutex ruleMutex;
Rule rule;  // under ruleMutex
std::atomic<bool> ruleActive{false};
std::atomic<uint32_t> offeredW{0}, offeredH{0};
std::atomic<uint64_t> widenedCount{0}, extraByteCount{0};
std::atomic<int> refusedLogged{0}, widenedLogged{0};
std::atomic<int64_t> firstMatchQpc{0};  // first_match_qpc

std::mutex ownMutex;
std::vector<HMODULE> ownModules;  // the mods' DLLs (own_module)

HMODULE module_at(const void* address) {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       static_cast<LPCWSTR>(address), &m);
    return m;
}

thread_local int ownDepth = 0;  // OwnScope

// The core's own code (this module, when it is a DLL of its own) or a mod's made the call, or an OwnScope is held.
bool own_caller(const void* caller) {
    if (ownDepth > 0)
        return true;
    if (!caller)
        return false;
    const HMODULE m = module_at(caller);
    if (!m)
        return false;
    static const HMODULE self = module_at(reinterpret_cast<const void*>(&own_caller));
    if (m == self && self != GetModuleHandleW(nullptr))
        return true;
    std::lock_guard guard(ownMutex);
    return std::find(ownModules.begin(), ownModules.end(), m) != ownModules.end();
}

// ---- GetDesc answering the asked size (reportAskedDesc) ----

using GetDescFn = void(STDMETHODCALLTYPE*)(ID3D11Texture2D*, D3D11_TEXTURE2D_DESC*);
using GetDesc1Fn = void(STDMETHODCALLTYPE*)(ID3D11Texture2D1*, D3D11_TEXTURE2D_DESC1*);
constexpr std::size_t kGetDescSlot = 10, kGetDesc1Slot = 11;
constexpr int kMaxClasses = 4;  // distinct texture vtables (d3d11's one class in practice)

struct ClassCopy {
    simqvfr::ObjectVtable vtable;  // installed on the first texture of the class; the others adopt it
    GetDescFn getDesc = nullptr;
    GetDesc1Fn getDesc1 = nullptr;
};
ClassCopy classes[kMaxClasses];
int classCount = 0;  // under classMutex
std::mutex classMutex;

bool record_of(ID3D11DeviceChild* object, Record& r) { return widened_record(object, r); }

template <int I> void STDMETHODCALLTYPE get_desc(ID3D11Texture2D* self, D3D11_TEXTURE2D_DESC* desc) {
    classes[I].getDesc(self, desc);
    Record r;
    if (desc && record_of(self, r) && r.reportAsked) {
        desc->Width = r.askedWidth;
        desc->Height = r.askedHeight;
    }
}
template <int I> void STDMETHODCALLTYPE get_desc1(ID3D11Texture2D1* self, D3D11_TEXTURE2D_DESC1* desc) {
    classes[I].getDesc1(self, desc);
    Record r;
    if (desc && record_of(self, r) && r.reportAsked) {
        desc->Width = r.askedWidth;
        desc->Height = r.askedHeight;
    }
}
void* const kGetDesc[kMaxClasses] = {reinterpret_cast<void*>(&get_desc<0>), reinterpret_cast<void*>(&get_desc<1>),
                                     reinterpret_cast<void*>(&get_desc<2>), reinterpret_cast<void*>(&get_desc<3>)};
void* const kGetDesc1[kMaxClasses] = {reinterpret_cast<void*>(&get_desc1<0>), reinterpret_cast<void*>(&get_desc1<1>),
                                      reinterpret_cast<void*>(&get_desc1<2>), reinterpret_cast<void*>(&get_desc1<3>)};

// The texture pointed at its class's copy (made with its first texture). False: it couldn't be.
bool report_asked(ID3D11Texture2D* texture) {
    void* const* own = *reinterpret_cast<void* const* const*>(texture);
    std::lock_guard guard(classMutex);
    for (int i = 0; i < classCount; ++i)
        if (classes[i].vtable.own() == own)
            return classes[i].vtable.adopt(texture);
    if (classCount >= kMaxClasses)
        return false;
    ClassCopy& c = classes[classCount];
    if (!c.vtable.install(texture, kGetDescSlot + 1,
                          {{kGetDescSlot, kGetDesc[classCount], reinterpret_cast<void**>(&c.getDesc)}}))
        return false;
    // GetDesc1 where the class has it (ID3D11Texture2D1: every D3D11.3 runtime).
    if (c.vtable.slots() > kGetDesc1Slot)
        c.vtable.add({{kGetDesc1Slot, kGetDesc1[classCount], reinterpret_cast<void**>(&c.getDesc1)}});
    ++classCount;
    return true;
}

uint64_t extra_of(const Record& r) {
    const uint64_t bits = format_bits(r.format);
    const uint64_t texels = static_cast<uint64_t>(r.width) * r.height - static_cast<uint64_t>(r.askedWidth) * r.askedHeight;
    return texels * bits / 8 * std::max(1u, r.samples);
}

const char* bind_text(uint32_t bind) {
    return (bind & D3D11_BIND_DEPTH_STENCIL)      ? "depth"
           : (bind & D3D11_BIND_RENDER_TARGET)    ? "render target"
           : bind == D3D11_BIND_SHADER_RESOURCE ? "shader-read-only texture"
                                                  : "other";
}

// After a widened creation: the record, the counts, the GetDesc copy.
void widened_made(ID3D11Texture2D* texture, uint32_t askedW, uint32_t askedH, uint32_t w, uint32_t h, uint32_t format,
                  uint32_t samples, uint32_t bind, uint32_t usage, bool reportAsked) {
    Record r = {askedW, askedH, w, h, format, samples, reportAsked ? 1 : 0};
    texture->SetPrivateData(kWidenedGuid, sizeof(r), &r);
    bool reported = false;
    if (reportAsked && !(reported = report_asked(texture))) {
        r.reportAsked = 0;  // GetDesc answers the real size: say so in its record
        texture->SetPrivateData(kWidenedGuid, sizeof(r), &r);
    }
    widenedCount.fetch_add(1, std::memory_order_relaxed);
    const uint64_t extra = extra_of(r);
    extraByteCount.fetch_add(extra, std::memory_order_relaxed);
    if (widenedLogged.fetch_add(1, std::memory_order_relaxed) < 24)
        logf("texture widen: a %s (bind 0x%x, usage %u), format %u x%u, asked %ux%u, made %ux%u (+%.1f MB)%s",
             bind_text(bind), bind, usage, format, samples,
             askedW, askedH, w, h, extra / (1024.0 * 1024.0),
             !reportAsked ? "; GetDesc answers the real size"
             : reported   ? "; GetDesc answers the asked size"
                          : "; GetDesc answers the real size (its vtable couldn't be copied)");
}

bool rule_for(const Desc& d, uint32_t& w, uint32_t& h, bool& reportAsked) {
    Rule r;
    {
        std::lock_guard guard(ruleMutex);
        r = rule;
    }
    if (!matches(r, d, offeredW.load(std::memory_order_relaxed), offeredH.load(std::memory_order_relaxed)))
        return false;
    if (firstMatchQpc.load(std::memory_order_relaxed) == 0) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        int64_t none = 0;
        firstMatchQpc.compare_exchange_strong(none, now.QuadPart, std::memory_order_relaxed);
    }
    Desc sized = d;
    if (!widened_size(r, sized, w, h)) {
        if (refusedLogged.fetch_add(1, std::memory_order_relaxed) < 4)
            logf("texture widen: a %ux%u texture matched, but %u x %u more is past D3D11's %u: made as asked", d.width,
                 d.height, r.extraWidth, r.extraHeight, D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION);
        return false;
    }
    reportAsked = r.reportAskedDesc;
    return true;
}

}  // namespace

bool matches(const Rule& r, const Desc& d, uint32_t offeredWidth, uint32_t offeredHeight) {
    const uint32_t w = r.width || r.height ? r.width : offeredWidth;
    const uint32_t h = r.width || r.height ? r.height : offeredHeight;
    return w && h && (r.extraWidth || r.extraHeight) && d.samples >= std::max(1u, r.minSamples) && d.width == w &&
           d.height == h && d.arraySize == 1 && d.mipLevels == 1 && (d.bind & r.bindAny) != 0;
}

bool widened_size(const Rule& r, const Desc& d, uint32_t& width, uint32_t& height) {
    const uint64_t w = static_cast<uint64_t>(d.width) + r.extraWidth, h = static_cast<uint64_t>(d.height) + r.extraHeight;
    if (!d.width || !d.height || w > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || h > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        return false;
    width = static_cast<uint32_t>(w);
    height = static_cast<uint32_t>(h);
    return true;
}

bool set_rule(const Rule* r, std::string* why) {
    const auto refuse = [&](const char* reason) {
        if (why)
            *why = reason;
        logf("texture widen: refused (%s); textures are made as asked", reason);
        return false;
    };
    if (!r) {
        const bool was = ruleActive.exchange(false, std::memory_order_acq_rel);
        if (was)
            log_line("texture widen: the rule cleared: textures made from now on as asked");
        return true;
    }
    if (!mvs::mvr_probe_installed())
        return refuse("the multi-view shader service isn't installed: no device's texture creation is seen");
    if (!mvs::mvr_probe_keeps_device_hooks())
        return refuse("SQVFR_MVS_KEEP_DEVICE_HOOKS is off: the device the game makes after its first session wouldn't "
                      "be seen");
    if ((!r->extraWidth && !r->extraHeight) || !r->bindAny)
        return refuse("a rule that widens nothing (no extra size, or no bind flags)");
    if ((r->width == 0) != (r->height == 0))
        return refuse("a size with one side 0");
    {
        std::lock_guard guard(ruleMutex);
        rule = *r;
    }
    const int devices = mvs::mvr_probe_texture_entries();
    ruleActive.store(true, std::memory_order_release);
    const uint32_t w = r->width ? r->width : offeredW.load(), h = r->width ? r->height : offeredH.load();
    logf("texture widen: textures of %ux%u%s with %u+ samples bound as %s widened by %u x %u%s; texture creation hooked "
         "on %d device%s",
         w, h, r->width ? "" : " (the size offered)", std::max(1u, r->minSamples),
         [&] {
             static thread_local char bound[16];
             if (r->bindAny == 0xFFFFFFFFu)
                 return "anything";
             std::snprintf(bound, sizeof(bound), "0x%x", r->bindAny);
             return static_cast<const char*>(bound);
         }(),
         r->extraWidth,
         r->extraHeight, r->reportAskedDesc ? ", GetDesc answering the asked size" : "", devices,
         devices == 1 ? "" : "s");
    return true;
}

bool active() { return ruleActive.load(std::memory_order_acquire); }

OwnScope::OwnScope() { ++ownDepth; }
OwnScope::~OwnScope() { --ownDepth; }

void note_offered(uint32_t width, uint32_t height) {
    offeredW.store(width, std::memory_order_relaxed);
    offeredH.store(height, std::memory_order_relaxed);
}

void own_module(void* module) {
    if (!module)
        return;
    std::lock_guard guard(ownMutex);
    if (std::find(ownModules.begin(), ownModules.end(), static_cast<HMODULE>(module)) == ownModules.end())
        ownModules.push_back(static_cast<HMODULE>(module));
}

HRESULT create_2d(ID3D11Device* device, const D3D11_TEXTURE2D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init,
                  ID3D11Texture2D** out, Create2DFn original, const void* caller) {
    if (!active() || !desc || !out || init || own_caller(caller))
        return original(device, desc, init, out);
    const Desc d = {desc->Width, desc->Height, desc->MipLevels, desc->ArraySize, desc->SampleDesc.Count, desc->BindFlags};
    uint32_t w = 0, h = 0;
    bool reportAsked = false;
    if (!rule_for(d, w, h, reportAsked))
        return original(device, desc, init, out);
    D3D11_TEXTURE2D_DESC wide = *desc;
    wide.Width = w;
    wide.Height = h;
    const HRESULT hr = original(device, &wide, init, out);
    if (FAILED(hr) || !*out) {
        if (refusedLogged.fetch_add(1, std::memory_order_relaxed) < 4)
            logf("texture widen: D3D11 refused a %ux%u texture (0x%08lx): made as asked (%ux%u)", w, h,
                 static_cast<unsigned long>(hr), desc->Width, desc->Height);
        return original(device, desc, init, out);
    }
    widened_made(*out, desc->Width, desc->Height, w, h, desc->Format, desc->SampleDesc.Count, desc->BindFlags,
                 static_cast<uint32_t>(desc->Usage), reportAsked);
    return hr;
}

HRESULT create_2d1(ID3D11Device3* device, const D3D11_TEXTURE2D_DESC1* desc, const D3D11_SUBRESOURCE_DATA* init,
                   ID3D11Texture2D1** out, Create2D1Fn original, const void* caller) {
    if (!active() || !desc || !out || init || own_caller(caller))
        return original(device, desc, init, out);
    const Desc d = {desc->Width, desc->Height, desc->MipLevels, desc->ArraySize, desc->SampleDesc.Count, desc->BindFlags};
    uint32_t w = 0, h = 0;
    bool reportAsked = false;
    if (!rule_for(d, w, h, reportAsked))
        return original(device, desc, init, out);
    D3D11_TEXTURE2D_DESC1 wide = *desc;
    wide.Width = w;
    wide.Height = h;
    const HRESULT hr = original(device, &wide, init, out);
    if (FAILED(hr) || !*out) {
        if (refusedLogged.fetch_add(1, std::memory_order_relaxed) < 4)
            logf("texture widen: D3D11 refused a %ux%u texture (0x%08lx): made as asked (%ux%u)", w, h,
                 static_cast<unsigned long>(hr), desc->Width, desc->Height);
        return original(device, desc, init, out);
    }
    widened_made(*out, desc->Width, desc->Height, w, h, desc->Format, desc->SampleDesc.Count, desc->BindFlags,
                 static_cast<uint32_t>(desc->Usage), reportAsked);
    return hr;
}

bool widened(void* texture, Widened& out) {
    Record r;
    if (!texture || !record_of(static_cast<ID3D11DeviceChild*>(texture), r))
        return false;
    out = {r.askedWidth, r.askedHeight, r.width, r.height, r.format, r.samples};
    return true;
}

uint64_t textures_widened() { return widenedCount.load(std::memory_order_relaxed); }
int64_t first_match_qpc() { return firstMatchQpc.load(std::memory_order_relaxed); }
uint64_t extra_bytes() { return extraByteCount.load(std::memory_order_relaxed); }

uint32_t format_bits(uint32_t f) {
    switch (static_cast<DXGI_FORMAT>(f)) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: case DXGI_FORMAT_R32G32B32A32_FLOAT: case DXGI_FORMAT_R32G32B32A32_UINT:
        case DXGI_FORMAT_R32G32B32A32_SINT:
            return 128;
        case DXGI_FORMAT_R32G32B32_TYPELESS: case DXGI_FORMAT_R32G32B32_FLOAT: case DXGI_FORMAT_R32G32B32_UINT:
        case DXGI_FORMAT_R32G32B32_SINT:
            return 96;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_UNORM:
        case DXGI_FORMAT_R16G16B16A16_UINT: case DXGI_FORMAT_R16G16B16A16_SNORM: case DXGI_FORMAT_R16G16B16A16_SINT:
        case DXGI_FORMAT_R32G32_TYPELESS: case DXGI_FORMAT_R32G32_FLOAT: case DXGI_FORMAT_R32G32_UINT:
        case DXGI_FORMAT_R32G32_SINT: case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
            return 64;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_UINT:
        case DXGI_FORMAT_R11G11B10_FLOAT: case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R8G8B8A8_SNORM:
        case DXGI_FORMAT_R8G8B8A8_SINT: case DXGI_FORMAT_R16G16_TYPELESS: case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R16G16_UNORM: case DXGI_FORMAT_R16G16_UINT: case DXGI_FORMAT_R16G16_SNORM:
        case DXGI_FORMAT_R16G16_SINT: case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R32_SINT:
        case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        case DXGI_FORMAT_X24_TYPELESS_G8_UINT: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
            return 32;
        case DXGI_FORMAT_R8G8_TYPELESS: case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R8G8_UINT:
        case DXGI_FORMAT_R8G8_SNORM: case DXGI_FORMAT_R8G8_SINT: case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_UINT:
        case DXGI_FORMAT_R16_SNORM: case DXGI_FORMAT_R16_SINT: case DXGI_FORMAT_B5G6R5_UNORM:
        case DXGI_FORMAT_B5G5R5A1_UNORM: case DXGI_FORMAT_B4G4R4A4_UNORM:
            return 16;
        case DXGI_FORMAT_R8_TYPELESS: case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R8_SNORM:
        case DXGI_FORMAT_R8_SINT: case DXGI_FORMAT_A8_UNORM:
            return 8;
        default:
            return 0;
    }
}

}  // namespace simqvfr::widen
