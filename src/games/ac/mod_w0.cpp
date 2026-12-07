// Assetto Corsa's mod: W0 (mod_w0.h). Built with the SDK alone: the game's calls come through the core's D3D11 hooks;
// what the observers don't hand over (a view's texture, the bound shaders, cbCamera) is asked of D3D11 itself, inside an
// observer, where our calls go straight to D3D11 and aren't observed.
#include "mod_w0.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "mod.hpp"
#include "mod_multi_view.hpp"

namespace acmod {

namespace {

constexpr uint64_t kSummaryEvery = 600;
constexpr uint64_t kVerdictAt = 600;            // scene frames of a session before its verdict line
constexpr uint64_t kSelfCheckAt[] = {300, 900};  // the process's scene frames the depth copy is checked at
constexpr uint32_t kSampledFrames = 3;          // the first scene frames of a session sampled for the twins' census
constexpr uint64_t kCameraGiveUp = 300;
constexpr uint32_t kPixelSlot = 9;              // the pixel twins' constant buffer (mod_main.cpp's kPixelRemapSlot)
constexpr size_t kCacheMax = 8192;
constexpr const char* kCheckTag = "ac W0 depth copy (A the MSAA depth's sample 0 at the eye, B the game's copy)";
// cbCamera's fields W0 reads (mod_probe_logic.h has the layout): its near and far planes, the screen size, the four
// floats at +304 (an alternate camera position and a threshold, the review's reading).
constexpr uint32_t kNearOffset = 208, kFarOffset = 212, kAltOffset = 304;

template <class T> void release(T*& p) {
    if (p)
        p->Release();
    p = nullptr;
}

double ms_since(const LARGE_INTEGER& from) {
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return static_cast<double>(now.QuadPart - from.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
}

uint64_t count(const SqvfrHost* h, int32_t what) {
    return h && h->size >= offsetof(SqvfrHost, multi_view_shaders_count) + sizeof(void*) && h->multi_view_shaders_count
               ? h->multi_view_shaders_count(what)
               : 0;
}

// The self-check's shaders: a full-screen triangle; the multisampled depth's sample 0 at the pixel; a single-sampled
// R32F's texel at the pixel; each as grey in an RGBA16F target (compare_regions reads that).
constexpr char kCheckShaders[] = R"(
float4 VS(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0.5, 1);
}
Texture2DMS<float> ms : register(t0);
float4 FromMs(float4 p : SV_Position) : SV_Target { float d = ms.Load(int2(p.xy), 0); return float4(d, d, d, 1); }
Texture2D<float> flat : register(t0);
float4 FromFlat(float4 p : SV_Position) : SV_Target { float d = flat.Load(int3(p.xy, 0)); return float4(d, d, d, 1); }
)";

bool compile(const char* entry, const char* profile, ID3DBlob** out) {
    ID3DBlob* errors = nullptr;
    const HRESULT hr = D3DCompile(kCheckShaders, sizeof(kCheckShaders) - 1, "ac_w0_check", nullptr, nullptr, entry, profile,
                                  0, 0, out, &errors);
    release(errors);
    return SUCCEEDED(hr) && *out;
}

}  // namespace

void W0::log(const std::string& line) const {
    if (host_ && host_->log)
        host_->log(SQVFR_LOG_INFO, ("ac mvr: " + line).c_str());
}

void W0::started(const LayoutScales& layout) {
    layout_ = layout;
    layoutKnown_ = layout.outer > 0;
    started_.store(true);
}

std::string W0::offered(uint32_t width, uint32_t height) {
    offeredW_.store(width);
    offeredH_.store(height);
    if (!settings_.widen) {
        sqvfr::texture_widen(host_, nullptr);
        armed_.store(false);
        return printf_string("ac_widen 0: the eye-size multisampled textures made as the game asks (%ux%u)", width, height);
    }
    room_ = room_for(width, height, layoutKnown_ ? layout_ : LayoutScales{}, settings_.roomPercent);
    SqvfrTextureWidenRule rule = {sizeof(SqvfrTextureWidenRule)};
    rule.minSamples = 2;
    rule.width = width;
    rule.height = height;
    rule.bindAny = D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL;
    rule.extraWidth = room_.width;
    rule.extraHeight = room_.height;
    rule.reportAskedDesc = settings_.reportAsked ? 1 : 0;
    const bool ok = sqvfr::texture_widen(host_, &rule);
    armed_.store(ok);
    return printf_string("the eye-size multisampled textures (%ux%u, 2+ samples, render target or depth) made %u wider "
                         "and %u taller (%ux%u: ac_room_percent %u%% of the eye, the focus view %ux%u at the launch's "
                         "layout needing %u beside it with the margin), GetDesc answering %s: %s",
                         width, height, room_.width, room_.height, width + room_.width, height + room_.height,
                         settings_.roomPercent, room_.focusW, room_.focusH, room_.neededW,
                         settings_.reportAsked ? "the asked size" : "the real size",
                         ok ? "armed" : "REFUSED by the core (its log says why): the session runs stock");
}

void W0::attach(ID3D11Device* device, ID3D11DeviceContext* context) {
    ++sessions_;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    sessionQpc_ = now.QuadPart;
    device_ = device;
    device_->AddRef();
    context_ = context;
    context_->AddRef();
    current_ = UINT64_MAX;
    boundKind_ = BindKind::None;
    boundRtv_ = boundResource_ = nullptr;
    sceneResource_ = depthResource_ = nullptr;
    sceneWide_ = depthWide_ = Widened();
    sceneSaid_ = false;
    widenedSaid_.clear();
    finalResource_ = nullptr;
    finalPending_ = false;
    swapped_ = false;
    counts_ = sinceSummary_ = Counts();
    verdictSaid_ = false;
    cameraRead_ = false;
    summaryFrame_ = frame_.load();
    summaryTime_ = std::chrono::steady_clock::now();
    sampledLast_ = UINT64_MAX;
    psGeneration_ = vsGeneration_ = UINT64_MAX;
}

void W0::release_caches() {
    for (auto& [ps, info] : psInfo_)
        release(info.twin);
    psInfo_.clear();
    vsInfo_.clear();
}

void W0::detach() {
    if (!device_)
        return;
    if (counts_.sceneFrames)
        summary();
    release_caches();
    release(prevPs_);
    for (uint32_t i = 0; i < prevInstanceCount_ && i < 16; ++i)
        release(prevInstances_[i]);
    prevInstanceCount_ = 0;
    release(prevCb_);
    release(swapDepthSrv_);
    release(dimsCb_);
    dimsUploaded_.clear();
    for (CameraRead& r : cameraReads_)
        release(r.staging);
    cameraReads_.clear();
    release(checkArtv_);
    release(checkBrtv_);
    release(checkA_);
    release(checkB_);
    release(checkVs_);
    release(checkMs_);
    release(checkFlat_);
    release(deferred_);
    checkTried_ = false;
    release(context_);
    release(device_);
    log(printf_string("session %u ended: W0's objects let go", sessions_));
}

void W0::frame_end() { frame_.fetch_add(1, std::memory_order_acq_rel); }

void W0::fault(const char* where) {
    if (!faultSaid_) {
        faultSaid_ = true;
        log(printf_string("an exception in the %s observer: W0's observing stops (the game's picture is its own)", where));
    }
    off_.store(true);
}

// ---- The render thread ----

Target W0::describe(void* view, bool depth) const {
    Target t;
    if (!view)
        return t;
    ID3D11Resource* resource = nullptr;
    static_cast<ID3D11View*>(view)->GetResource(&resource);
    uint32_t mip = 0;
    if (depth) {
        D3D11_DEPTH_STENCIL_VIEW_DESC d = {};
        static_cast<ID3D11DepthStencilView*>(view)->GetDesc(&d);
        t.format = d.Format;
        if (d.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D)
            mip = d.Texture2D.MipSlice;
    } else {
        D3D11_RENDER_TARGET_VIEW_DESC d = {};
        static_cast<ID3D11RenderTargetView*>(view)->GetDesc(&d);
        t.format = d.Format;
        if (d.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D)
            mip = d.Texture2D.MipSlice;
    }
    if (resource) {
        t.resource = resource;  // compared only (the view keeps it alive while bound)
        ID3D11Texture2D* texture = nullptr;
        if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture))) && texture) {
            D3D11_TEXTURE2D_DESC d = {};
            texture->GetDesc(&d);  // a widened texture's asked size (ac_widen_report_asked): the eye's
            t.width = std::max(1u, d.Width >> std::min(mip, 31u));
            t.height = std::max(1u, d.Height >> std::min(mip, 31u));
            t.samples = d.SampleDesc.Count;
            texture->Release();
        }
        resource->Release();
    }
    return t;
}

// Whether a resource was widened (SqvfrHost::texture_widened: its private data, asked each time: a game target made
// again may sit at the address of one before).
W0::Widened W0::widened_of(void* resource) {
    if (!resource)
        return {};
    Widened w;
    w.known = true;
    SqvfrTextureWidened t;
    if (sqvfr::texture_widened(host_, resource, t)) {
        w.widened = true;
        w.askedW = t.askedWidth;
        w.askedH = t.askedHeight;
        w.w = t.width;
        w.h = t.height;
        w.format = t.format;
        w.samples = t.samples;
    }
    return w;
}

void W0::sync(void* context) { tick(static_cast<ID3D11DeviceContext*>(context)); }

void W0::tick(ID3D11DeviceContext* context) {
    const uint64_t frame = frame_.load(std::memory_order_acquire);
    if (frame == current_)
        return;
    if (current_ != UINT64_MAX)
        finish_frame();
    begin_frame(frame, context);
}

void W0::begin_frame(uint64_t frame, ID3D11DeviceContext* context) {
    current_ = frame;
    tracker_.set_size(offeredW_.load(), offeredH_.load());
    tracker_.begin_frame();
    finalResource_ = nullptr;
    finalPending_ = false;
    sqvfr::compare_regions_poll(host_, context);
    collect_results(context);
    if (!cameraReads_.empty())
        read_cameras(context);
    if (frame && frame % kSummaryEvery == 0)
        summary();
    // The service's shaders made since the caches were filled: an address may hold a new shader now.
    const uint64_t psGen = count(host_, SQVFR_MVS_COUNT_PIXEL_SHADER_GENERATION),
                   vsGen = count(host_, SQVFR_MVS_COUNT_SHADER_GENERATION);
    if (psGen != psGeneration_) {
        for (auto& [ps, info] : psInfo_)
            release(info.twin);
        psInfo_.clear();
        psGeneration_ = psGen;
    }
    if (vsGen != vsGeneration_) {
        vsInfo_.clear();
        vsGeneration_ = vsGen;
    }
}

void W0::finish_frame() {
    tracker_.end_frame();
    const FrameResult& r = tracker_.last();
    if (!r.hadSpan) {
        ++counts_.framesNoEyes;
        return;
    }
    ++counts_.sceneFrames;
    ++sinceSummary_.sceneFrames;
    ++sceneFramesTotal_;
    if (tracker_.shape_changes() != shapeChangesSaid_ && shapeChangesSaid_ < 8) {
        shapeChangesSaid_ = tracker_.shape_changes();
        log(printf_string("shape: %s (frame %llu)", tracker_.shape_text().c_str(), static_cast<unsigned long long>(current_)));
    }
    if (counts_.sceneFrames == kVerdictAt && !verdictSaid_) {
        verdictSaid_ = true;
        bool pass = false;
        const std::string line = w0_verdict(tally(), pass);
        log(line);
    }
}

W0Tally W0::tally() const {
    W0Tally t;
    t.texturesWidened = count(host_, SQVFR_MVS_COUNT_TEXTURES_WIDENED);
    t.extraBytes = count(host_, SQVFR_MVS_COUNT_WIDENED_EXTRA_BYTES);
    t.sceneWidened = sceneWide_.widened;
    t.depthWidened = depthWide_.widened;
    t.sceneFrames = counts_.sceneFrames;
    t.sceneViewports = counts_.sceneViewports;
    t.sceneViewportsOther = counts_.sceneViewportsOther;
    t.dimsDraws = counts_.dimsDraws;
    t.unhandled = counts_.unhandled;
    t.sceneDraws = counts_.sceneDraws;
    t.sceneDrawsVsTwin = counts_.sceneDrawsVsTwin;
    t.resolvesWidened = counts_.resolvesWidened;
    t.cameraRead = cameraRead_;
    t.cameraScreen[0] = cameraScreen_[0];
    t.cameraScreen[1] = cameraScreen_[1];
    t.offeredW = offeredW_.load();
    t.offeredH = offeredH_.load();
    return t;
}

std::string W0::device_note() const {
    const uint64_t kind = count(host_, SQVFR_MVS_COUNT_SESSION_DEVICE);
    const auto u = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    const char* how = kind == SQVFR_MVS_DEVICE_ADOPTED            ? "adopted"
                      : kind == SQVFR_MVS_DEVICE_HOOKED_AT_CREATION ? "hooked at creation"
                      : kind == SQVFR_MVS_DEVICE_HOOKED_LATE        ? "hooked late (at its session)"
                                                                    : nullptr;
    const uint64_t adoption = count(host_, SQVFR_MVS_COUNT_ADOPTION);
    const uint64_t patched = count(host_, SQVFR_MVS_COUNT_ADOPTION_PATCHED_ENTRIES);
    const std::string hooks = adoption == 1   ? printf_string("adoption hooks in%s", patched ? printf_string(
                                                    " (%llu of d3d11's entries overwritten by another hooker: its own "
                                                    "functions hooked)", u(patched)).c_str() : "")
                              : adoption == 2 ? std::string("adoption REFUSED (the core's log says which function and module)")
                                              : std::string("adoption not asked");
    if (!how)
        return "device: not known to the multi-view service (an older core, or not hooked); " + hooks;
    std::string when;
    const int64_t at = static_cast<int64_t>(count(host_, SQVFR_MVS_COUNT_SESSION_DEVICE_QPC));
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    if (at && sessionQpc_ && freq.QuadPart)
        when = printf_string(" %.3f s %s the session's start", std::abs(static_cast<double>(sessionQpc_ - at)) / freq.QuadPart,
                             at <= sessionQpc_ ? "before" : "after");
    return printf_string("device: %s%s, seen since: VS %llu / PS %llu / layouts %llu, textures %llu%s; %s", how, when.c_str(),
                         u(count(host_, SQVFR_MVS_COUNT_SESSION_VERTEX_SHADERS)),
                         u(count(host_, SQVFR_MVS_COUNT_SESSION_PIXEL_SHADERS)),
                         u(count(host_, SQVFR_MVS_COUNT_SESSION_INPUT_LAYOUTS)),
                         u(count(host_, SQVFR_MVS_COUNT_SESSION_TEXTURES)),
                         kind == SQVFR_MVS_DEVICE_HOOKED_AT_CREATION ? "" : " (those made before: not known)",
                         hooks.c_str());
}

std::string W0::not_widened_note() const {
    if (!settings_.widen || !armed_.load() || count(host_, SQVFR_MVS_COUNT_SESSION_DEVICE) != SQVFR_MVS_DEVICE_ADOPTED)
        return "";
    const int64_t adopted = static_cast<int64_t>(count(host_, SQVFR_MVS_COUNT_SESSION_DEVICE_QPC));
    const int64_t match = static_cast<int64_t>(count(host_, SQVFR_MVS_COUNT_FIRST_WIDEN_MATCH_QPC));
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    const auto ago = [&](int64_t t) {
        return printf_string("%.3f s before the session's start", static_cast<double>(sessionQpc_ - t) / freq.QuadPart);
    };
    if (!match)
        return printf_string("; the device was adopted %s, and no eye-size multisampled creation (the rule's) was seen on "
                             "it since: its eye targets were made before its adoption (before the first call of the "
                             "game's own code the hooks saw), or before the rule was armed",
                             ago(adopted).c_str());
    return printf_string("; the device was adopted %s, the rule's first eye-size multisampled creation seen %s%s",
                         ago(adopted).c_str(), ago(match).c_str(),
                         match < adopted ? " (on another device, before the adoption)"
                                         : ": these targets aren't the ones seen (made before the adoption, or again "
                                           "since with another size)");
}

void W0::summary() {
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - summaryTime_).count();
    const uint64_t frames = current_ != UINT64_MAX && current_ >= summaryFrame_ ? current_ - summaryFrame_ : 0;
    const auto u = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    const Counts& s = sinceSummary_;
    log(printf_string("summary frame %llu (session %u): %.1f fps over %llu frames (%llu with the eyes drawn); offered %ux%u; "
                      "widened: %llu textures, +%.1f MB (the process's); the scene target %s, the depth %s; eye-scene "
                      "viewports %llu, not 0,0 WxH %llu%s%s; ResolveSubresource on a widened texture %llu (copies: the SDK "
                      "observes none); dims twin on %llu draws (%.2f a frame%s%s); draws reading a widened texture's size "
                      "without a twin %llu; the draw observer's own time %.3f ms a frame",
                      u(current_), sessions_, seconds > 0 ? frames / seconds : 0.0, u(frames), u(s.sceneFrames),
                      offeredW_.load(), offeredH_.load(), u(count(host_, SQVFR_MVS_COUNT_TEXTURES_WIDENED)),
                      count(host_, SQVFR_MVS_COUNT_WIDENED_EXTRA_BYTES) / (1024.0 * 1024.0),
                      sceneWide_.widened ? printf_string("%ux%u -> %ux%u", sceneWide_.askedW, sceneWide_.askedH,
                                                         sceneWide_.w, sceneWide_.h).c_str()
                                         : "NOT widened",
                      depthWide_.widened ? printf_string("%ux%u -> %ux%u", depthWide_.askedW, depthWide_.askedH,
                                                         depthWide_.w, depthWide_.h).c_str()
                                         : "NOT widened",
                      u(s.sceneViewports), u(s.sceneViewportsOther), s.lastOtherViewport.empty() ? "" : " (the last: ",
                      s.lastOtherViewport.empty() ? "" : (s.lastOtherViewport + ")").c_str(), u(s.resolvesWidened),
                      u(s.dimsDraws),
                      s.sceneFrames ? static_cast<double>(s.dimsDraws) / s.sceneFrames : 0.0,
                      s.dimsPasses.empty() ? "" : "; in ", s.dimsPasses.c_str(), u(s.unhandled),
                      frames ? s.checkMs / frames : 0.0));
    const int32_t backend = host_ && host_->size >= offsetof(SqvfrHost, multi_view_shaders_backend) + sizeof(void*) &&
                                    host_->multi_view_shaders_backend
                                ? host_->multi_view_shaders_backend()
                                : SQVFR_MVS_BACKEND_NONE;
    log(printf_string("summary frame %llu: %s; scene draws in the sampled frames %llu: %.1f%% with the %s vertex twin, "
                      "%.1f%% with a pixel-position twin (shaders reading SV_Position); MS-dims shaders made %llu, twinned "
                      "%llu; cbCamera: %s",
                      u(current_), device_note().c_str(), u(s.sceneDraws),
                      s.sceneDraws ? 100.0 * s.sceneDrawsVsTwin / s.sceneDraws : 0.0,
                      backend == SQVFR_MVS_BACKEND_INSTANCED ? "instanced" : "NVIDIA",
                      s.sceneDraws ? 100.0 * s.sceneDrawsPsTwin / s.sceneDraws : 0.0,
                      u(count(host_, SQVFR_MVS_COUNT_MS_DIMS_SHADERS)), u(count(host_, SQVFR_MVS_COUNT_MS_DIMS_TWINS)),
                      cameraRead_ ? printf_string("screen (+224) %gx%g (%s the offered %ux%u), near/far (+208/+212) %g / "
                                                  "%g, +304..+316 %g %g %g %g",
                                                  cameraScreen_[0], cameraScreen_[1],
                                                  cameraScreen_[0] == static_cast<float>(offeredW_.load()) &&
                                                          cameraScreen_[1] == static_cast<float>(offeredH_.load())
                                                      ? "="
                                                      : "NOT",
                                                  offeredW_.load(), offeredH_.load(), cameraNearFar_[0], cameraNearFar_[1],
                                                  cameraAlt_[0], cameraAlt_[1], cameraAlt_[2], cameraAlt_[3])
                                        .c_str()
                                  : "not read yet"));
    sinceSummary_ = Counts();
    summaryTime_ = now;
    summaryFrame_ = current_ == UINT64_MAX ? 0 : current_;
}

void W0::on_targets(void* c, uint32_t count, void* const* rtvs, void* dsv) {
    auto* context = static_cast<ID3D11DeviceContext*>(c);
    tick(context);
    void* rtv0 = count && rtvs ? rtvs[0] : nullptr;
    uint32_t colours = 0;
    for (uint32_t i = 0; i < count && i < 8 && rtvs; ++i)
        colours += rtvs[i] != nullptr;
    const Target colour = describe(rtv0, false), depth = describe(dsv, true);
    boundRtv_ = rtv0;
    boundResource_ = const_cast<void*>(colour.resource);
    boundFormat_ = colour.format;
    boundSamples_ = colour.samples;
    boundW_ = rtv0 ? colour.width : depth.width;
    boundH_ = rtv0 ? colour.height : depth.height;
    drawnSinceBind_ = false;
    const BindKind kind = bind_kind(rtv0 != nullptr, colour, dsv != nullptr, depth, tracker_.width(), tracker_.height());
    boundKind_ = kind;
    tracker_.bind(kind, {colour.format, colours, dsv != nullptr});
    if (kind == BindKind::Scene) {
        if (boundResource_ != sceneResource_ || !sceneWide_.known) {
            sceneResource_ = boundResource_;
            sceneWide_ = widened_of(sceneResource_);
        }
        if (depth.resource != depthResource_ || !depthWide_.known) {
            depthResource_ = const_cast<void*>(depth.resource);
            depthWide_ = widened_of(depthResource_);
        }
        // Every widened texture the eyes' scene binds (all its render targets and the depth), said once each.
        for (uint32_t i = 0; i <= count && i < 9; ++i) {
            void* view = i < count && rtvs ? rtvs[i] : (i == count ? dsv : nullptr);
            if (!view)
                continue;
            ID3D11Resource* res = nullptr;
            static_cast<ID3D11View*>(view)->GetResource(&res);
            if (!res)
                continue;
            const Widened w = widened_of(res);
            res->Release();
            if (!w.widened)
                continue;
            const std::string id = printf_string("%u/%u/%u", w.format, w.samples, i);
            if (std::find(widenedSaid_.begin(), widenedSaid_.end(), id) == widenedSaid_.end() && widenedSaid_.size() < 16) {
                widenedSaid_.push_back(id);
                const uint64_t extra = (static_cast<uint64_t>(w.w) * w.h - static_cast<uint64_t>(w.askedW) * w.askedH);
                log(printf_string("session %u: the eyes' scene binds a widened %s: %s x%u, asked %ux%u, made %ux%u (%llu "
                                  "extra texels a sample)",
                                  sessions_, i == count ? "depth" : printf_string("render target %u", i).c_str(),
                                  format_name(w.format).c_str(), w.samples, w.askedW, w.askedH, w.w, w.h,
                                  static_cast<unsigned long long>(extra)));
            }
        }
        if (!sceneSaid_) {
            sceneSaid_ = true;
            if (sceneWide_.widened && depthWide_.widened)
                log(printf_string("session %u: the eye's scene target and depth are widened (%ux%u -> %ux%u): W0 runs; %s",
                                  sessions_, sceneWide_.askedW, sceneWide_.askedH, sceneWide_.w, sceneWide_.h,
                                  device_note().c_str()));
            else
                log(printf_string("session %u: the eye's scene target %s and its depth %s: this session runs stock (the "
                                  "textures were made before the rule was armed, or on a device that isn't hooked; "
                                  "ac_widen %d, the rule %s); %s%s",
                                  sessions_, sceneWide_.widened ? "is widened" : "is NOT widened",
                                  depthWide_.widened ? "is widened" : "is NOT widened", settings_.widen ? 1 : 0,
                                  armed_.load() ? "armed" : "not armed", device_note().c_str(),
                                  not_widened_note().c_str()));
        }
    }
    // Eye 0's final: the eye-size 8-bit target its post's LAST 8-bit pass drew into (taken at that pass's first draw).
    finalPending_ = tracker_.phase() == Phase::Post && tracker_.eye() == 0 && kind == BindKind::Final8;
}

void W0::on_clear_depth(void* c, void* dsv, uint32_t flags) {
    auto* context = static_cast<ID3D11DeviceContext*>(c);
    tick(context);
    if (!(flags & D3D11_CLEAR_DEPTH) || !dsv)
        return;
    const int before = tracker_.eye();
    if (!tracker_.depth_clear(describe(dsv, true)))
        return;
    if (before == 0 && tracker_.eye() == 1)
        eye0_final_done(context);
    if (tracker_.eye() == 0) {
        // The self-check's frames (the process's scene frames, counted at the frame's end: this frame is the next).
        selfCheckPending_ = false;
        for (uint64_t at : kSelfCheckAt)
            selfCheckPending_ = selfCheckPending_ || sceneFramesTotal_ + 1 == at;
        cameraWanted_ = cameraReads_.size() < 8 && (!cameraRead_ || (current_ % kSummaryEvery) == kSummaryEvery - 3);
    }
}

void W0::on_draw(void* c) {
    auto* context = static_cast<ID3D11DeviceContext*>(c);
    tick(context);
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    if (!drawnSinceBind_) {
        drawnSinceBind_ = true;
        if (finalPending_) {
            finalPending_ = false;
            finalResource_ = boundResource_;
        }
        tracker_.pass_drawn();
        // The eyes' scene passes keep the game's own viewport: the whole eye at 0,0.
        if (boundKind_ == BindKind::Scene && tracker_.phase() == Phase::Scene) {
            ++counts_.sceneViewports;
            ++sinceSummary_.sceneViewports;
            const uint32_t W = tracker_.width(), H = tracker_.height();
            if (lastVpCount_ != 1 || lastVp_[0] != 0 || lastVp_[1] != 0 || lastVp_[2] != static_cast<float>(W) ||
                lastVp_[3] != static_cast<float>(H)) {
                ++counts_.sceneViewportsOther;
                ++sinceSummary_.sceneViewportsOther;
                sinceSummary_.lastOtherViewport = printf_string("%u viewport%s, the first %g,%g %gx%g", lastVpCount_,
                                                                lastVpCount_ == 1 ? "" : "s", lastVp_[0], lastVp_[1],
                                                                lastVp_[2], lastVp_[3]);
            }
        }
    }
    if (cameraWanted_ && boundKind_ == BindKind::Scene && tracker_.eye() == 0) {  // cbCamera bound at eye 0's first draw
        cameraWanted_ = false;
        camera_copy(context);
    }
    // The twins' census of the eyes' scene draws, in the session's first frames and once per summary.
    const bool sampled = boundKind_ == BindKind::Scene && tracker_.phase() == Phase::Scene &&
                         (counts_.sceneFrames < kSampledFrames || current_ % kSummaryEvery == kSummaryEvery - 2);
    if (sampled) {
        if (sampledLast_ != current_) {
            sampledLast_ = current_;
            ++counts_.sampledFrames;
        }
        ID3D11VertexShader* vs = nullptr;
        context->VSGetShader(&vs, nullptr, nullptr);
        ID3D11PixelShader* ps = nullptr;
        context->PSGetShader(&ps, nullptr, nullptr);
        const bool vsTwin = vs && vs_twinned(vs);
        const bool psTwin = ps && ps_info(ps).positionTwin;
        ++counts_.sceneDraws;
        ++sinceSummary_.sceneDraws;
        counts_.sceneDrawsVsTwin += vsTwin ? 1 : 0;
        sinceSummary_.sceneDrawsVsTwin += vsTwin ? 1 : 0;
        counts_.sceneDrawsPsTwin += psTwin ? 1 : 0;
        sinceSummary_.sceneDrawsPsTwin += psTwin ? 1 : 0;
        release(vs);
        release(ps);
    }
    if (sceneWide_.widened || depthWide_.widened)
        dims_check(context);
    const double ms = ms_since(start);
    counts_.checkMs += ms;
    sinceSummary_.checkMs += ms;
}

void W0::on_draw_after(void* c) {
    auto* context = static_cast<ID3D11DeviceContext*>(c);
    if (!swapped_)
        return;
    if (selfCheckPending_ && tracker_.eye() == 0)
        self_check(context);
    restore(context);
}

const W0::PsInfo& W0::ps_info(ID3D11PixelShader* ps) {
    if (const auto it = psInfo_.find(ps); it != psInfo_.end())
        return it->second;
    PsInfo info;
    UINT size = sizeof(info.registers);
    info.marked = SUCCEEDED(ps->GetPrivateData(sqvfr::kMultiViewMsDimsRegisters, &size, info.registers)) &&
                  size == sizeof(info.registers);
    if (info.marked) {
        UINT ts = sizeof(info.twin);
        if (FAILED(ps->GetPrivateData(sqvfr::kMultiViewMsDimsTwin, &ts, &info.twin)))
            info.twin = nullptr;
    }
    IUnknown* position = nullptr;
    UINT ps2 = sizeof(position);
    info.positionTwin = SUCCEEDED(ps->GetPrivateData(sqvfr::kMultiViewPixelPositionTwin, &ps2, &position)) && position;
    if (position)
        position->Release();
    if (psInfo_.size() >= kCacheMax) {
        for (auto& [p, i] : psInfo_)
            release(i.twin);
        psInfo_.clear();
    }
    return psInfo_.emplace(ps, info).first->second;
}

bool W0::vs_twinned(ID3D11VertexShader* vs) {
    if (const auto it = vsInfo_.find(vs); it != vsInfo_.end())
        return it->second.twin;
    const int32_t backend = host_ && host_->size >= offsetof(SqvfrHost, multi_view_shaders_backend) + sizeof(void*) &&
                                    host_->multi_view_shaders_backend
                                ? host_->multi_view_shaders_backend()
                                : SQVFR_MVS_BACKEND_NONE;
    IUnknown* t = nullptr;
    UINT size = sizeof(t);
    const bool twin =
        SUCCEEDED(vs->GetPrivateData(backend == SQVFR_MVS_BACKEND_INSTANCED ? sqvfr::kMultiViewInstancedTwin
                                                                            : sqvfr::kMultiViewTwin,
                                     &size, &t)) &&
        t;
    if (t)
        t->Release();
    if (vsInfo_.size() >= kCacheMax)
        vsInfo_.clear();
    vsInfo_[vs] = {twin};
    return twin;
}

// The draw about to go on: a pixel shader that asks a widened multisampled texture its size draws with its MS-dims
// twin, the asked size in its row; put back in on_draw_after.
void W0::dims_check(ID3D11DeviceContext* context) {
    ID3D11PixelShader* ps = nullptr;
    ID3D11ClassInstance* instances[16] = {};
    UINT n = 16;
    context->PSGetShader(&ps, instances, &n);
    if (!ps) {
        for (UINT i = 0; i < n && i < 16; ++i)
            release(instances[i]);
        return;
    }
    const PsInfo& info = ps_info(ps);
    if (!info.marked) {
        release(ps);
        for (UINT i = 0; i < n && i < 16; ++i)
            release(instances[i]);
        return;
    }
    // The registers it asks: each texture bound there, its size as the game asked for it.
    sqvfr::MultiViewPixelConstants k = {};
    bool anyWidened = false;
    uint32_t highest = 0, widenedRegister = 0;
    ID3D11ShaderResourceView* widenedSrv = nullptr;
    for (uint32_t reg = 0; reg < 128; ++reg) {
        if (!((info.registers[reg / 32] >> (reg % 32)) & 1))
            continue;
        ID3D11ShaderResourceView* srv = nullptr;
        context->PSGetShaderResources(reg, 1, &srv);
        if (!srv)
            continue;
        ID3D11Resource* res = nullptr;
        srv->GetResource(&res);
        const Widened w = res ? widened_of(res) : Widened();
        uint32_t aw = w.askedW, ah = w.askedH;
        if (!w.widened && res) {  // its own size (GetDesc of a texture not widened is its real one)
            ID3D11Texture2D* t = nullptr;
            if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&t))) && t) {
                D3D11_TEXTURE2D_DESC d = {};
                t->GetDesc(&d);
                aw = d.Width;
                ah = d.Height;
                t->Release();
            }
        }
        release(res);
        sqvfr::multi_view_ms_dims(k, reg, aw, ah);
        highest = std::max(highest, reg);
        if (w.widened && !anyWidened) {
            anyWidened = true;
            widenedRegister = reg;
            widenedSrv = srv;
            srv = nullptr;
        }
        release(srv);
    }
    if (!anyWidened) {
        release(ps);
        for (UINT i = 0; i < n && i < 16; ++i)
            release(instances[i]);
        return;
    }
    if (!info.twin) {
        ++counts_.unhandled;
        ++sinceSummary_.unhandled;
        release(widenedSrv);
        release(ps);
        for (UINT i = 0; i < n && i < 16; ++i)
            release(instances[i]);
        return;
    }
    // The constant buffer (the whole MultiViewPixelConstants, written when a row changed).
    if (!dimsCb_) {
        D3D11_BUFFER_DESC bd = {sizeof(sqvfr::MultiViewPixelConstants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0,
                                0, 0};
        if (FAILED(device_->CreateBuffer(&bd, nullptr, &dimsCb_)))
            dimsCb_ = nullptr;
    }
    if (!dimsCb_) {
        release(widenedSrv);
        release(ps);
        for (UINT i = 0; i < n && i < 16; ++i)
            release(instances[i]);
        return;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(&k);
    if (dimsUploaded_.size() != sizeof(k) || std::memcmp(dimsUploaded_.data(), bytes, sizeof(k)) != 0) {
        context->UpdateSubresource(dimsCb_, 0, nullptr, &k, 0, 0);
        dimsUploaded_.assign(bytes, bytes + sizeof(k));
    }
    (void)highest;
    // The game's pixel shader and slot 9 kept for draw_after; the twin and the sizes bound.
    prevPs_ = ps;
    std::memcpy(prevInstances_, instances, sizeof(instances));
    prevInstanceCount_ = n;
    prevCb_ = nullptr;
    context->PSGetConstantBuffers(kPixelSlot, 1, &prevCb_);
    context->PSSetConstantBuffers(kPixelSlot, 1, &dimsCb_);
    context->PSSetShader(info.twin, instances, n);
    swapped_ = true;
    release(swapDepthSrv_);
    swapDepthSrv_ = widenedSrv;
    swapRegister_ = widenedRegister;
    ++counts_.dimsDraws;
    ++sinceSummary_.dimsDraws;
    const int e = tracker_.eye();
    const std::string where = e < 0 ? std::string("no eye")
                              : printf_string("eye %d %s, a %s x%u %s pass", e, phase_name(tracker_.phase()),
                                              format_name(boundFormat_).c_str(), boundSamples_,
                                              boundW_ == tracker_.width() && boundH_ == tracker_.height() ? "eye-size"
                                                                                                         : "other-size");
    if (sinceSummary_.dimsPasses.find(where) == std::string::npos && sinceSummary_.dimsPasses.size() < 400)
        sinceSummary_.dimsPasses += (sinceSummary_.dimsPasses.empty() ? "" : "; ") + where;
}

void W0::restore(ID3D11DeviceContext* context) {
    context->PSSetShader(prevPs_, prevInstances_, prevInstanceCount_);
    context->PSSetConstantBuffers(kPixelSlot, 1, &prevCb_);
    release(prevPs_);
    for (uint32_t i = 0; i < prevInstanceCount_ && i < 16; ++i)
        release(prevInstances_[i]);
    prevInstanceCount_ = 0;
    release(prevCb_);
    swapped_ = false;
}

void W0::on_clear_state(void* c) {
    tick(static_cast<ID3D11DeviceContext*>(c));
    finalPending_ = false;
    boundRtv_ = boundResource_ = nullptr;
    boundW_ = boundH_ = 0;
    boundKind_ = BindKind::None;
    lastVpCount_ = 0;
}

void W0::on_viewports(void* c, uint32_t count, const void* in) {
    tick(static_cast<ID3D11DeviceContext*>(c));
    tracker_.viewports_set(count);
    lastVpCount_ = count;
    if (count && in) {
        const auto* v = static_cast<const D3D11_VIEWPORT*>(in);
        lastVp_[0] = v->TopLeftX;
        lastVp_[1] = v->TopLeftY;
        lastVp_[2] = v->Width;
        lastVp_[3] = v->Height;
    }
}

void W0::on_resolve(void* c, void* dst, void* src) {
    tick(static_cast<ID3D11DeviceContext*>(c));
    if (widened_of(dst).widened || widened_of(src).widened) {
        ++counts_.resolvesWidened;
        ++sinceSummary_.resolvesWidened;
    }
}

// ---- The self-check: the game's depth copy against the multisampled depth's eye part ----

bool W0::make_check_tools() {
    if (checkTried_)
        return deferred_ != nullptr;
    checkTried_ = true;
    ID3DBlob *vs = nullptr, *ms = nullptr, *flat = nullptr;
    bool ok = compile("VS", "vs_4_1", &vs) && compile("FromMs", "ps_4_1", &ms) && compile("FromFlat", "ps_4_1", &flat) &&
              SUCCEEDED(device_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &checkVs_)) &&
              SUCCEEDED(device_->CreatePixelShader(ms->GetBufferPointer(), ms->GetBufferSize(), nullptr, &checkMs_)) &&
              SUCCEEDED(device_->CreatePixelShader(flat->GetBufferPointer(), flat->GetBufferSize(), nullptr, &checkFlat_)) &&
              SUCCEEDED(device_->CreateDeferredContext(0, &deferred_));
    release(vs);
    release(ms);
    release(flat);
    if (!ok) {
        release(deferred_);
        log("self-check: its shaders or deferred context couldn't be made: no depth-copy check");
    }
    return ok;
}

// Right after the swapped draw in eye 0 (the game's depth copy, drawn by the twin): A = the widened multisampled depth's
// sample 0 over 0,0 WxH, B = the game's eye-size copy (the target just drawn), each as grey into an RGBA16F of the mod's
// own (recorded on a deferred context, executed restoring the immediate context's state), then compared.
void W0::self_check(ID3D11DeviceContext* context) {
    selfCheckPending_ = false;
    const uint32_t W = tracker_.width(), H = tracker_.height();
    if (!boundRtv_ || !swapDepthSrv_ || boundFormat_ != DXGI_FORMAT_R32_FLOAT || boundSamples_ > 1 || boundW_ != W ||
        boundH_ != H || !make_check_tools()) {
        log(printf_string("self-check (scene frame %llu): the swapped draw wasn't the eye-size R32_FLOAT depth copy (%s x%u "
                          "%ux%u): not compared",
                          static_cast<unsigned long long>(sceneFramesTotal_ + 1), format_name(boundFormat_).c_str(),
                          boundSamples_, boundW_, boundH_));
        return;
    }
    if (!checkA_) {
        D3D11_TEXTURE2D_DESC td = {W, H, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
        if (FAILED(device_->CreateTexture2D(&td, nullptr, &checkA_)) || FAILED(device_->CreateTexture2D(&td, nullptr, &checkB_)) ||
            FAILED(device_->CreateRenderTargetView(checkA_, nullptr, &checkArtv_)) ||
            FAILED(device_->CreateRenderTargetView(checkB_, nullptr, &checkBrtv_))) {
            log("self-check: its textures couldn't be made");
            return;
        }
    }
    ID3D11Resource* copy = nullptr;
    static_cast<ID3D11View*>(boundRtv_)->GetResource(&copy);
    ID3D11ShaderResourceView* copySrv = nullptr;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = DXGI_FORMAT_R32_FLOAT;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    if (!copy || FAILED(device_->CreateShaderResourceView(copy, &sd, &copySrv))) {
        log("self-check: the game's depth copy can't be read by a shader (no shader-resource bind?): not compared");
        release(copy);
        return;
    }
    const D3D11_VIEWPORT vp = {0, 0, static_cast<float>(W), static_cast<float>(H), 0, 1};
    deferred_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    deferred_->VSSetShader(checkVs_, nullptr, 0);
    deferred_->RSSetViewports(1, &vp);
    deferred_->OMSetRenderTargets(1, &checkArtv_, nullptr);
    deferred_->PSSetShader(checkMs_, nullptr, 0);
    deferred_->PSSetShaderResources(0, 1, &swapDepthSrv_);
    deferred_->Draw(3, 0);
    deferred_->OMSetRenderTargets(1, &checkBrtv_, nullptr);
    deferred_->PSSetShader(checkFlat_, nullptr, 0);
    deferred_->PSSetShaderResources(0, 1, &copySrv);
    deferred_->Draw(3, 0);
    ID3D11CommandList* list = nullptr;
    if (SUCCEEDED(deferred_->FinishCommandList(FALSE, &list)) && list) {
        context->ExecuteCommandList(list, TRUE);  // the game's state as it was
        list->Release();
        const int32_t rect[4] = {0, 0, static_cast<int32_t>(W), static_cast<int32_t>(H)};
        const bool queued = sqvfr::compare_regions(host_, context, checkA_, rect, checkB_, rect, kCheckTag);
        ++selfChecks_;
        log(printf_string("self-check %u (scene frame %llu): the game's depth copy (t%u read by the twin, eye 0) against "
                          "the multisampled depth's sample 0 at 0,0 %ux%u, both raw depth: compare %s (its \"compare %s\" "
                          "line follows; expected: brightness and cell median 1.0000)",
                          selfChecks_, static_cast<unsigned long long>(sceneFramesTotal_ + 1), swapRegister_, W, H,
                          queued ? "queued" : "NOT queued", kCheckTag));
    }
    release(copySrv);
    release(copy);
}

void W0::collect_results(ID3D11DeviceContext* context) {
    SqvfrCompareResult r;
    while (sqvfr::compare_result(host_, context, kCheckTag, r)) {
        const bool pass = r.brightness > 0.999 && r.brightness < 1.001 && r.cellMedian > 0.999 && r.cellMedian < 1.001;
        log(printf_string("self-check result: the depth copy B / the MSAA depth's eye part A: brightness %.5f, cell median "
                          "%.5f, differing %.2f%% of the cells, best alignment %d,%d -> %s",
                          r.brightness, r.cellMedian, r.differingPct, r.dx, r.dy,
                          pass && r.dx == 0 && r.dy == 0 ? "PASS (the copy is the eye's own depth)"
                                                         : "CHECK (the copy isn't the eye's depth at its scale)"));
    }
}

// ---- Eye 0's final, saved (ac_save) ----

void W0::eye0_final_done(ID3D11DeviceContext* context) {
    if (!settings_.save || !finalResource_)
        return;
    const uint64_t n = sceneFramesTotal_ + 1;
    if (std::find(saveAt_.begin(), saveAt_.end(), n) == saveAt_.end())
        return;
    const int32_t rect[4] = {0, 0, static_cast<int32_t>(tracker_.width()), static_cast<int32_t>(tracker_.height())};
    const std::string tag = printf_string("ac-W0-final-eye0-scene-frame%llu", static_cast<unsigned long long>(n));
    const bool ok = sqvfr::save_region(host_, context, finalResource_, rect, tag.c_str());
    log(printf_string("ac_save: eye 0's final at scene frame %llu %s (the \"save\" line names the file, in the captures "
                      "folder)",
                      static_cast<unsigned long long>(n), ok ? "queued" : "NOT queued"));
}

// ---- cbCamera ----

void W0::camera_copy(ID3D11DeviceContext* context) {
    ID3D11Buffer* cb = nullptr;
    context->VSGetConstantBuffers(0, 1, &cb);
    if (!cb)
        return;
    D3D11_BUFFER_DESC d = {};
    cb->GetDesc(&d);
    if (d.ByteWidth == kCameraBytes && (d.BindFlags & D3D11_BIND_CONSTANT_BUFFER)) {
        D3D11_BUFFER_DESC sd = {};
        sd.ByteWidth = kCameraBytes;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        CameraRead r;
        if (SUCCEEDED(device_->CreateBuffer(&sd, nullptr, &r.staging)) && r.staging) {
            context->CopyResource(r.staging, cb);
            r.frame = current_;
            cameraReads_.push_back(r);
        }
    }
    cb->Release();
}

void W0::read_cameras(ID3D11DeviceContext* context) {
    for (auto it = cameraReads_.begin(); it != cameraReads_.end();) {
        if (current_ < it->frame + 2) {
            ++it;
            continue;
        }
        D3D11_MAPPED_SUBRESOURCE m = {};
        const HRESULT hr = context->Map(it->staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == S_OK && m.pData) {
            const auto* b = static_cast<const uint8_t*>(m.pData);
            const bool first = !cameraRead_;
            std::memcpy(cameraScreen_, b + kScreenOffset, sizeof(cameraScreen_));
            std::memcpy(&cameraNearFar_[0], b + kNearOffset, 4);
            std::memcpy(&cameraNearFar_[1], b + kFarOffset, 4);
            std::memcpy(cameraAlt_, b + kAltOffset, sizeof(cameraAlt_));
            context->Unmap(it->staging, 0);
            cameraRead_ = true;
            if (first)
                log(printf_string("cbCamera (eye 0, frame %llu): screen (+224) %gx%g (%s the offered %ux%u), near/far "
                                  "(+208/+212) %g / %g, +304..+316 %g %g %g %g",
                                  static_cast<unsigned long long>(it->frame), cameraScreen_[0], cameraScreen_[1],
                                  cameraScreen_[0] == static_cast<float>(offeredW_.load()) &&
                                          cameraScreen_[1] == static_cast<float>(offeredH_.load())
                                      ? "="
                                      : "NOT",
                                  offeredW_.load(), offeredH_.load(), cameraNearFar_[0], cameraNearFar_[1], cameraAlt_[0],
                                  cameraAlt_[1], cameraAlt_[2], cameraAlt_[3]));
        } else if (hr == DXGI_ERROR_WAS_STILL_DRAWING && current_ < it->frame + kCameraGiveUp) {
            ++it;
            continue;
        }
        release(it->staging);
        it = cameraReads_.erase(it);
    }
}

// ---- The probe's view ----

std::string W0::pass_note() const {
    const int e = tracker_.eye();
    if (e < 0)
        return "[no eye]";
    if (tracker_.phase() == Phase::Post)
        return printf_string("[post eye %d]", e);
    if (boundKind_ == BindKind::Scene)
        return printf_string("[scene eye %d group %u]", e, tracker_.group());
    return printf_string("[side eye %d after group %u]", e, tracker_.group());
}

std::string W0::frame_note(uint64_t frame) const {
    const FrameResult& r = tracker_.last();
    if (r.index == 0 || frame + 1 < current_)
        return "the tracker: not finished";
    if (!r.hadSpan)
        return "the tracker saw no eye span";
    std::string eyes;
    for (uint32_t e = 0; e < r.kept(); ++e) {
        const EyeRun& x = r.run[e];
        eyes += printf_string("%seye %u %s: %u scene groups, %u expected", e ? "; " : "", e, outcome_name(x.outcome),
                              x.groups, x.expected);
    }
    return printf_string("the tracker: %s; %s", tracker_.shape_text().c_str(), eyes.c_str());
}

}  // namespace acmod
