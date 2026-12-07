// Assetto Corsa's mod: the cut (mod_cut.h). Built with the SDK alone: the game's calls come through the core's D3D11
// hooks; what the observers don't hand over (a view's texture, cbCamera, the bound vertex shader) is asked of D3D11
// itself, inside an observer, where our calls go straight to D3D11 and aren't observed.
#include "mod_cut.h"

#include <d3d11_1.h>

#include <algorithm>
#include <cstring>

#include "mod.hpp"
#include "mod_multi_view.hpp"

namespace acmod {

namespace {

constexpr uint64_t kSummaryEvery = 600;
constexpr uint64_t kCameraGiveUp = 300;
constexpr uint32_t kOutcomeLines = 8;      // per kind (early, late, broken / other eyes, the post's first pass changed)
constexpr size_t kNoTwinLines = 30;        // vertex shaders without a twin named, once per session
constexpr uint32_t kCensusFrames = 3;      // the first frames cutting is allowed in are sampled, then one per summary
constexpr size_t kCameraReadsMax = 8;
constexpr uint32_t kAbLines = 4;           // the A/B final's which-texture lines: the first pairs, and the first that differ
constexpr size_t kScaledLines = 12;        // the any-size rule's sizes named
constexpr const char* kSceneTag = "ac S1 scene (A cut, B uncut; the game's resolve)";
constexpr const char* kSceneMsaaTag = "ac S1 scene (A cut, B uncut; the MSAA scene resolved)";
constexpr const char* kFinalTag = "ac S1 final (A cut, B uncut)";

template <class T> void release(T*& p) {
    if (p)
        p->Release();
    p = nullptr;
}

const char* backend_name(int32_t b) {
    return b == SQVFR_MVS_BACKEND_NVAPI ? "NVIDIA's multi-view" : b == SQVFR_MVS_BACKEND_INSTANCED ? "instancing" : "none";
}

}  // namespace

void Cut::log(const std::string& line) const {
    if (host_ && host_->log)
        host_->log(SQVFR_LOG_INFO, ("ac mvr: " + line).c_str());
}

void Cut::offered(uint32_t width, uint32_t height) {
    offeredW_.store(width);
    offeredH_.store(height);
}

void Cut::left_fov(double tanLeft, double tanRight) {
    tanLeft_.store(tanLeft, std::memory_order_relaxed);
    tanRight_.store(tanRight, std::memory_order_relaxed);
}

void Cut::attach(ID3D11Device* device, ID3D11DeviceContext* context) {
    ++sessions_;
    device_ = device;
    device_->AddRef();
    context_ = context;
    context_->AddRef();
    context_->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void**>(&context1_));
    // The render thread's frame state, fresh (no observer runs until the hooks go in). The tracker's window stays: the
    // game's renderer is the same across OpenComposite's sessions (it starts again if the image's size changes).
    current_ = UINT64_MAX;
    rects_ = false;
    cutFrame_ = uncutFrame_ = beforeUncut_ = false;
    boundW_ = boundH_ = 0;
    boundRtv_ = boundResource_ = nullptr;
    gameVpCount_ = gameScCount_ = 0;
    vpCut_ = scCut_ = false;
    postStartPending_ = -1;
    resolveResource_ = sceneResource_ = finalResource_ = nullptr;
    sceneCopy_.frame = finalCopy_.frame = UINT64_MAX;
    onceSaid_ = cameraSaid_ = false;
    offAxisRead_[0] = offAxisRead_[1] = false;
    shaders_.clear();
    censusDraws_ = censusDrawsTwin_ = censusFrames_ = 0;
    censusLastFrame_ = UINT64_MAX;
    censusSaid_ = false;
    boundKind_ = BindKind::None;
    summaryFrame_ = 0;
    summaryTime_ = std::chrono::steady_clock::now();
    extentKnown_.store(false);
}

void Cut::detach() {
    if (!device_)
        return;
    if (pairs_ || counts_.framesCut)
        summary(false);
    release_copies();
    for (CameraRead& r : cameraReads_)
        release(r.staging);
    cameraReads_.clear();
    release(context1_);
    release(context_);
    release(device_);
    extentKnown_.store(false);
    log(printf_string("session %u ended: the cut's objects let go", sessions_));
}

void Cut::release_copies() {
    release(sceneCopy_.texture);
    release(finalCopy_.texture);
    sceneCopy_.frame = finalCopy_.frame = UINT64_MAX;
}

void Cut::frame_end() { frame_.fetch_add(1, std::memory_order_acq_rel); }

bool Cut::eye_extent(uint32_t (&width)[2], uint32_t (&height)[2]) const {
    if (!extentKnown_.load() || off_.load())
        return false;
    for (int e = 0; e < 2; ++e) {
        width[e] = extentW_[e].load();
        height[e] = extentH_[e].load();
        if (!width[e] || !height[e])
            return false;
    }
    return true;
}

void Cut::fault(const char* where) {
    if (!faultSaid_) {
        faultSaid_ = true;
        log(printf_string("an exception in the %s observer: the cut stops", where));
    }
    go_off(std::string("an exception in the ") + where + " observer");
}

void Cut::go_off(const std::string& why) {
    if (off_.exchange(true))
        return;
    cutFrame_ = false;
    extentKnown_.store(false);
    log("off for the rest of the launch: " + why + "; the game renders as without Sim-QVFR (its eyes whole)");
    sqvfr::qvfr_off(host_, SQVFR_QVFR_OFF_RENDERING, ("ac: " + why).c_str());
}

// ---- The render thread ----

bool Cut::cutting() const {
    const int e = tracker_.eye();
    return cutFrame_ && !off_.load(std::memory_order_relaxed) && !tracker_.broken() && tracker_.phase() == Phase::Scene &&
           rects_ && e >= 0 && e < 2 && tracker_.expected(e) > 0;
}

Target Cut::describe(void* view, bool depth, uint32_t* colours) const {
    (void)colours;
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
        else if (d.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DARRAY)
            mip = d.Texture2DArray.MipSlice;
    } else {
        D3D11_RENDER_TARGET_VIEW_DESC d = {};
        static_cast<ID3D11RenderTargetView*>(view)->GetDesc(&d);
        t.format = d.Format;
        if (d.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D)
            mip = d.Texture2D.MipSlice;
        else if (d.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY)
            mip = d.Texture2DArray.MipSlice;
    }
    if (resource) {
        t.resource = resource;  // compared only (the view keeps it alive while bound)
        ID3D11Texture2D* texture = nullptr;
        if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture))) && texture) {
            D3D11_TEXTURE2D_DESC d = {};
            texture->GetDesc(&d);
            t.width = std::max(1u, d.Width >> std::min(mip, 31u));
            t.height = std::max(1u, d.Height >> std::min(mip, 31u));
            t.samples = d.SampleDesc.Count;
            texture->Release();
        }
        resource->Release();
    }
    return t;
}

void Cut::sync(void* context) { tick(static_cast<ID3D11DeviceContext*>(context)); }

void Cut::tick(ID3D11DeviceContext* context) {
    const uint64_t frame = frame_.load(std::memory_order_acquire);
    if (frame == current_)
        return;
    if (current_ != UINT64_MAX)
        finish_frame(context);
    begin_frame(frame, context);
}

void Cut::begin_frame(uint64_t frame, ID3D11DeviceContext* context) {
    current_ = frame;
    const uint32_t W = offeredW_.load(), H = offeredH_.load();
    tracker_.set_size(W, H);
    if (!rects_ && started_.load() && W && H) {
        SqvfrRect r0 = {}, r1 = {};
        if (sqvfr::view_rect_in_image(host_, 0, W, H, r0) && sqvfr::view_rect_in_image(host_, 1, W, H, r1)) {
            eye_[0] = {r0.left, r0.top, r0.width, r0.height};
            eye_[1] = {r1.left, r1.top, r1.width, r1.height};
            rects_ = eye_[0].w > 0 && eye_[0].h > 0 && eye_[1].w > 0 && eye_[1].h > 0;
        }
        if (!rects_)
            go_off(printf_string("the core gave no eye rect in the %ux%u image (no room beside the eyes)", W, H));
    }
    tracker_.begin_frame();
    cutFrame_ = uncutFrame_ = beforeUncut_ = false;
    if (tracker_.ready() && !off_.load()) {
        const uint64_t n = applied_++;
        uncutFrame_ = uncut_frame(n, settings_.every);
        beforeUncut_ = settings_.cut && before_uncut(n, settings_.every);
        cutFrame_ = settings_.cut && rects_ && !uncutFrame_;
    }
    eyeCut_[0] = eyeCut_[1] = false;
    roomCleared_ = false;
    postStartPending_ = -1;
    resolveResource_ = finalResource_ = nullptr;
    finalPending_ = false;
    final8Passes_ = 0;
    firstSceneDraw_ = false;
    sqvfr::compare_regions_poll(host_, context);
    collect_results(context);
    if (!cameraReads_.empty())
        read_cameras(context);
    if (frame && frame % kSummaryEvery == 0)
        summary(false);
}

void Cut::finish_frame(ID3D11DeviceContext*) {
    tracker_.end_frame();
    lastFinished_ = current_;
    lastWasCut_ = cutFrame_;
    lastWasUncut_ = uncutFrame_;
    const FrameResult& r = tracker_.last();
    if (!r.hadSpan) {
        ++counts_.framesNoEyes;
        // Nothing drawn per eye this frame (a menu, a load): the images go out whole.
        const uint32_t W = offeredW_.load(), H = offeredH_.load();
        for (int e = 0; e < 2; ++e) {
            extentW_[e].store(W);
            extentH_[e].store(H);
        }
        return;
    }
    ++sceneFrames_;
    if (!r.ready)
        ++counts_.framesSettling;
    // The shape: once, then when it changes, at most a line a second (the changes between counted).
    const uint64_t changes = tracker_.shape_changes();
    const auto now = std::chrono::steady_clock::now();
    if (changes != shapeChangesSaid_ && (!shapeSaid_ || now - shapeSaidAt_ >= std::chrono::seconds(1))) {
        const uint64_t n = changes - shapeChangesSaid_;
        log(printf_string("shape: %s (frame %llu%s)", tracker_.shape_text().c_str(), static_cast<unsigned long long>(current_),
                          shapeSaid_ ? printf_string("; %llu change%s since the last shape line", static_cast<unsigned long long>(n),
                                                     n == 1 ? "" : "s")
                                           .c_str()
                                     : "; the first"));
        shapeSaid_ = true;
        shapeSaidAt_ = now;
        shapeChangesSaid_ = changes;
    }
    for (uint32_t e = 0; e < r.kept(); ++e) {
        const EyeRun& x = r.run[e];
        if (e < 2)
            ++counts_.eyeOutcome[e][static_cast<int>(x.outcome)];
        counts_.resumes += x.resumes;
        counts_.postStartChanged += x.afterLastChanged ? 1 : 0;
        switch (x.outcome) {
            case Outcome::Exact: ++counts_.eyesExact; break;
            case Outcome::Early: ++counts_.eyesEarly; break;
            case Outcome::Late: ++counts_.eyesLate; break;
            default: ++counts_.eyesUnknown; break;
        }
    }
    counts_.framesBroken += r.broken ? 1 : 0;
    counts_.framesOtherEyes += r.eyes != 2 ? 1 : 0;
    outcome_lines(r);
    if (r.wrong) {
        ++counts_.framesWrong;
        lastWrong_ = r.broken ? r.brokenWhy
                              : r.eyes != 2 ? printf_string("%u eye span%s", r.eyes, r.eyes == 1 ? "" : "s")
                                            : printf_string("eyes %s/%s", outcome_name(r.run[0].outcome),
                                                            outcome_name(r.run[1].outcome));
    }
    counts_.framesRuleWrong += r.ruleWrong ? 1 : 0;
    if (settings_.offAfter && tracker_.wrong_run() >= settings_.offAfter && !off_.load())
        go_off(printf_string("%u frames in a row of two eyes and the same shape (%s) went wrong although the scene groups "
                             "were as expected (the last: %s; ac_off_after %u)",
                             tracker_.wrong_run(), tracker_.shape_text().c_str(), lastWrong_.c_str(), settings_.offAfter));
    else if (tracker_.struct_run() >= Tracker::kOffAfter && !off_.load())
        go_off(printf_string("%u frames in a row of the same shape (%s) were %s (single-pass stereo, or two-viewport "
                             "stereo: not two eye spans the cut can follow)",
                             tracker_.struct_run(), tracker_.shape_text().c_str(), lastWrong_.c_str()));
    else if (tracker_.unsettled() >= Tracker::kSettleGiveUp && !off_.load())
        go_off(printf_string("the frame's shape didn't settle in %u frames with eye spans (no two frames in a row of two "
                             "eyes with the same scene groups; the last: %s)",
                             tracker_.unsettled(), tracker_.shape_text().c_str()));
    if (uncutFrame_)
        ++counts_.framesUncut;
    else if (cutFrame_)
        ++counts_.framesCut;
}

namespace {

// The median, least and largest of `v` (not empty).
struct Spread {
    double median = 0, min = 0, max = 0;
};
Spread spread(std::vector<double> v) {
    Spread s;
    if (v.empty())
        return s;
    std::sort(v.begin(), v.end());
    s.min = v.front();
    s.max = v.back();
    const size_t n = v.size();
    s.median = n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
    return s;
}

// Whether a frame that went wrong counts toward the off switch, in words.
std::string why_counted(const FrameResult& r) {
    if (r.ruleWrong)
        return "the shape held and G was its count: counted toward the off switch";
    if (!r.sameShape)
        return "a shape change: not counted";
    return "the shape held but G (the window's smallest) wasn't its count: not counted";
}

}  // namespace

// "S1 cut vs uncut (kind): ..." over the results: PASS when the medians of the brightness and of the cell median are
// within 0.98..1.02 and 0.97..1.03.
static std::string verdict_line(const char* kind, const std::vector<SqvfrCompareResult>& results) {
    if (results.empty())
        return printf_string("S1 cut vs uncut (%s): no compare came back", kind);
    std::vector<double> bright, cell, diff, mean, p10, p50, p90;
    const auto ratio = [](double b, double a) { return a > 1e-9 ? b / a : 0.0; };
    for (const SqvfrCompareResult& r : results) {
        bright.push_back(r.brightness);
        cell.push_back(r.cellMedian);
        diff.push_back(r.differingPct);
        mean.push_back(ratio(r.meanB, r.meanA));
        p10.push_back(ratio(r.p10B, r.p10A));
        p50.push_back(ratio(r.p50B, r.p50A));
        p90.push_back(ratio(r.p90B, r.p90A));
    }
    const Spread b = spread(bright), c = spread(cell), d = spread(diff), m = spread(mean), q10 = spread(p10),
                 q50 = spread(p50), q90 = spread(p90);
    const bool pass = b.median >= 0.98 && b.median <= 1.02 && c.median >= 0.97 && c.median <= 1.03;
    return printf_string("S1 cut vs uncut (%s): %zu pairs: brightness %.4f (%.4f..%.4f), cell median %.4f (%.4f..%.4f), "
                         "differing %.1f%% (%.1f..%.1f); luminance B / A: mean %.4f (%.4f..%.4f), p10 %.4f, p50 %.4f, "
                         "p90 %.4f (medians) -> %s (PASS: the medians of brightness within 0.98..1.02 and of cell median "
                         "within 0.97..1.03)",
                         kind, results.size(), b.median, b.min, b.max, c.median, c.min, c.max, d.median, d.min, d.max,
                         m.median, m.min, m.max, q10.median, q50.median, q90.median, pass ? "PASS" : "CHECK");
}

// The eyes that went otherwise than expected, the first few of each kind (the summaries count them all).
void Cut::outcome_lines(const FrameResult& r) {
    const unsigned long long f = current_;
    if (r.broken || r.eyes != 2) {
        if (outcomeLines_[2]++ < kOutcomeLines)
            log(printf_string("frame %llu: %s (%s; ready %d): %s", f,
                              r.broken ? r.brokenWhy.c_str() : printf_string("%u eye spans", r.eyes).c_str(),
                              tracker_.shape_text().c_str(), r.ready ? 1 : 0, why_counted(r).c_str()));
        return;
    }
    for (uint32_t e = 0; e < r.kept(); ++e) {
        const EyeRun& x = r.run[e];
        if (x.outcome == Outcome::Early && outcomeLines_[0]++ < kOutcomeLines)
            log(printf_string("frame %llu eye %u: early: %u scene groups, %u expected: the post declared after group %u (at "
                              "a %s bind), the scene came back %u time%s and was cut again (the passes between drawn "
                              "uncut); %s",
                              f, e, x.groups, x.expected, x.declaredAfter,
                              x.hasPostSig ? signature_text(x.postSig).c_str() : "?", x.resumes, x.resumes == 1 ? "" : "s",
                              why_counted(r).c_str()));
        if (x.outcome == Outcome::Late && outcomeLines_[1]++ < kOutcomeLines)
            log(printf_string("frame %llu eye %u: late: %u scene groups, %u expected: %s; %s", f, e, x.groups, x.expected,
                              x.endedInScene ? "the eye ended in its scene part (no post declared after its last group)"
                                             : printf_string("the post declared at the eye-size 8-bit bind (%s) after "
                                                             "group %u, the post's passes before it cut as side passes",
                                                             x.hasPostSig ? signature_text(x.postSig).c_str() : "?",
                                                             x.declaredAfter)
                                                   .c_str(),
                              why_counted(r).c_str()));
        if (x.afterLastChanged && outcomeLines_[3]++ < kOutcomeLines)
            log(printf_string("frame %llu eye %u: the pass after its last scene group is %s, not the frame before's (a "
                              "cross-check only)",
                              f, e, signature_text(x.afterLast).c_str()));
    }
}

void Cut::summary(bool once) {
    const uint32_t W = offeredW_.load(), H = offeredH_.load();
    if (once) {
        log(printf_string("offered %ux%u per eye; the scene target %s; eye rects in the image (view_rect_in_image): eye 0 "
                          "%d,%d %dx%d, eye 1 %d,%d %dx%d (%.1f%% x %.1f%% of it); ac_cut %d, ac_cut_mips %d, ac_cut_every "
                          "%u, ac_cut_samples %u, ac_off_after %u, ac_cut_any_size %d, ac_cut_save %u (read at each session's start)",
                          W, H, sceneFormat_ ? printf_string("%ux%u %s", boundW_, boundH_, format_name(sceneFormat_).c_str()).c_str() : "not seen yet",
                          eye_[0].x, eye_[0].y, eye_[0].w, eye_[0].h, eye_[1].x, eye_[1].y, eye_[1].w, eye_[1].h,
                          W ? 100.0 * eye_[0].w / W : 0.0, H ? 100.0 * eye_[0].h / H : 0.0, settings_.cut ? 1 : 0,
                          settings_.mips ? 1 : 0, settings_.every, settings_.samples, settings_.offAfter,
                          settings_.anySize ? 1 : 0, settings_.save));
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - summaryTime_).count();
    const uint64_t frames = current_ >= summaryFrame_ ? current_ - summaryFrame_ : 0;
    std::string levels;
    for (int k = 1; k < 16; ++k)
        if (counts_.mipLevels[k])
            levels += printf_string("%s%d:%llu", levels.empty() ? "" : " ", k,
                                    static_cast<unsigned long long>(counts_.mipLevels[k]));
    const int32_t backend = host_ && host_->size >= offsetof(SqvfrHost, multi_view_shaders_backend) + sizeof(void*) &&
                                    host_->multi_view_shaders_backend
                                ? host_->multi_view_shaders_backend()
                                : SQVFR_MVS_BACKEND_NONE;
    const auto u = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    log(printf_string("summary frame %llu (session %u): %.1f fps over %llu frames; frames cut %llu, uncut for the A/B %llu, "
                      "settling (not yet two agreeing frames) %llu, without eye spans %llu; shape %s",
                      u(current_), sessions_, seconds > 0 ? frames / seconds : 0.0, u(frames), u(counts_.framesCut),
                      u(counts_.framesUncut), u(counts_.framesSettling), u(counts_.framesNoEyes),
                      tracker_.shape_text().c_str()));
    log(printf_string("summary frame %llu: eyes exact %llu, early %llu (the scene came back %llu times), late %llu, unknown "
                      "%llu (eye 0: exact %llu, early %llu, late %llu, unknown %llu; eye 1: exact %llu, early %llu, "
                      "late %llu, unknown %llu); frames wrong %llu%s%s%s (of other eye counts %llu, broken %llu), of those "
                      "with the rule wrong (the shape held, G right) %llu, the run now %u of %s (structural %u of %u); "
                      "the post's first pass unlike the frame before's %llu; shape changes %llu",
                      u(current_), u(counts_.eyesExact), u(counts_.eyesEarly), u(counts_.resumes), u(counts_.eyesLate),
                      u(counts_.eyesUnknown), u(counts_.eyeOutcome[0][1]), u(counts_.eyeOutcome[0][2]),
                      u(counts_.eyeOutcome[0][3]), u(counts_.eyeOutcome[0][0]), u(counts_.eyeOutcome[1][1]),
                      u(counts_.eyeOutcome[1][2]), u(counts_.eyeOutcome[1][3]), u(counts_.eyeOutcome[1][0]),
                      u(counts_.framesWrong), lastWrong_.empty() ? "" : " (last: ",
                      lastWrong_.c_str(), lastWrong_.empty() ? "" : ")", u(counts_.framesOtherEyes),
                      u(counts_.framesBroken), u(counts_.framesRuleWrong), tracker_.wrong_run(),
                      settings_.offAfter ? std::to_string(settings_.offAfter).c_str() : "never (ac_off_after 0)",
                      tracker_.struct_run(), Tracker::kOffAfter,
                      u(counts_.postStartChanged), u(tracker_.shape_changes())));
    log(printf_string("summary frame %llu: viewports cut %llu (whole image) + %llu (mip levels %s) + %llu (any size, "
                      "ac_cut_any_size %d: %s), scissors cut %llu + %llu + %llu; left as they were in the eyes' scene "
                      "parts: viewports %s; scissors %s; rooms cleared %llu",
                      u(current_), u(counts_.vpFull), u(counts_.vpMip), levels.empty() ? "none" : levels.c_str(),
                      u(counts_.vpScaled), settings_.anySize ? 1 : 0, scaledVp_.text().c_str(), u(counts_.scFull),
                      u(counts_.scMip), u(counts_.scScaled), keptVp_.text().c_str(), keptSc_.text().c_str(),
                      u(counts_.roomClears)));
    size_t without = 0;
    for (const auto& [vs, info] : shaders_) {
        without += (backend == SQVFR_MVS_BACKEND_INSTANCED ? info.instTwin : info.nvTwin) ? 0 : 1;
    }
    log(printf_string("summary frame %llu: vertex shaders seen in the eyes' scene groups (%llu sampled frames): %zu, %zu "
                      "with the %s twin (kMultiView%sTwin) at slot 8, %zu without; their scene draws %llu, %llu (%.1f%%) "
                      "with it; backend %s; off-axis (+72) span 0 %s, span 1 %s; A/B pairs compared %u (their line after "
                      "%u); QVFR %s",
                      u(current_), u(censusFrames_), shaders_.size(), shaders_.size() - without,
                      backend == SQVFR_MVS_BACKEND_INSTANCED ? "instancing" : "NVIDIA",
                      backend == SQVFR_MVS_BACKEND_INSTANCED ? "Instanced" : "", without, u(censusDraws_),
                      u(censusDrawsTwin_), censusDraws_ ? 100.0 * censusDrawsTwin_ / censusDraws_ : 0.0,
                      backend_name(backend), offAxisRead_[0] ? printf_string("%+.5f", offAxis_[0]).c_str() : "not read",
                      offAxisRead_[1] ? printf_string("%+.5f", offAxis_[1]).c_str() : "not read", pairs_, settings_.samples,
                      off_.load() ? "off" : "on"));
    if (!censusSaid_ && censusFrames_ >= kCensusFrames)
        census_lines();
    summaryTime_ = now;
    summaryFrame_ = current_;
}

void Cut::on_targets(void* c, uint32_t count, void* const* rtvs, void* dsv) {
    auto* context = static_cast<ID3D11DeviceContext*>(c);
    tick(context);
    if (postStartPending_ >= 0 && drawnSinceBind_) {
        after_post_start_pass(context);
        postStartPending_ = -1;
    }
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
    const Signature sig = {colour.format, colours, dsv != nullptr};
    const BindEvent event = tracker_.bind(kind, sig);
    if (kind == BindKind::Scene && tracker_.phase() == Phase::Scene) {
        sceneResource_ = boundResource_;
        sceneFormat_ = colour.format;
        if (cutting() && !roomCleared_)
            clear_room(context, rtv0);
        roomCleared_ = true;
        if (!onceSaid_ && tracker_.ready()) {
            onceSaid_ = true;
            summary(true);
        }
    }
    if (event == BindEvent::Post)
        post_started(context);
    // Eye 0's final: the eye-size 8-bit target its post's LAST 8-bit pass drew into (taken at that pass's first draw:
    // a bind without a draw changes nothing), the texture OpenComposite copies.
    finalPending_ = tracker_.phase() == Phase::Post && tracker_.eye() == 0 && kind == BindKind::Final8;
    if (tracker_.broken())
        cutFrame_ = false;
    reapply(context);
}

void Cut::on_clear_depth(void* c, void* dsv, uint32_t flags) {
    auto* context = static_cast<ID3D11DeviceContext*>(c);
    tick(context);
    if (!(flags & D3D11_CLEAR_DEPTH) || !dsv)
        return;
    const int before = tracker_.eye();
    const Phase phaseBefore = tracker_.phase();
    if (!tracker_.depth_clear(describe(dsv, true)))
        return;
    // Eye 0 has just ended (its outcome known): its final copied or compared when it was exact; otherwise this frame
    // takes no part in the A/B (its scene copy dropped; an uncut frame's scene compare, made at its post's start, void).
    if (before == 0 && tracker_.eye() == 1) {
        const EyeRun* r0 = tracker_.run(0);
        if (r0 && r0->outcome == Outcome::Exact && phaseBefore == Phase::Post) {
            eye0_final_done(context);
        } else {
            if (sceneCopy_.frame == current_)
                sceneCopy_.frame = UINT64_MAX;
            if (uncutFrame_ && !abVoidSaid_) {
                abVoidSaid_ = true;
                log(printf_string("frame %llu: eye 0 was %s (%u scene groups, %u expected): this uncut frame's \"compare ac "
                                  "S1 scene\" line, if any, is void; no final compare (said once)",
                                  static_cast<unsigned long long>(current_), r0 ? outcome_name(r0->outcome) : "?",
                                  r0 ? r0->groups : 0, r0 ? r0->expected : 0));
            }
        }
    }
    eye_started(context);
    // The game binds the scene target first and clears the depth after (session-20261206-184135): the eye's scene
    // target is the one bound now, its room cleared here (else at its next scene bind, as when the clear comes first).
    if (boundKind_ == BindKind::Scene) {
        sceneResource_ = boundResource_;
        sceneFormat_ = boundFormat_;
        if (cutting() && boundRtv_) {
            clear_room(context, boundRtv_);
            roomCleared_ = true;
        }
    }
    if (tracker_.broken())
        cutFrame_ = false;
    reapply(context);
}

void Cut::eye_started(ID3D11DeviceContext*) {
    roomCleared_ = false;
    firstSceneDraw_ = true;
}

void Cut::on_draw(void* c) {
    auto* context = static_cast<ID3D11DeviceContext*>(c);
    tick(context);
    if (!drawnSinceBind_) {
        drawnSinceBind_ = true;
        if (finalPending_) {
            finalPending_ = false;
            finalResource_ = boundResource_;
            finalFormat_ = boundFormat_;
            ++final8Passes_;
        }
        // The scene back after the post (a draw into a scene target bound in it): its viewport and scissor cut before
        // this draw goes on. A scene bind without a draw (the game's at each eye's end) changed nothing.
        if (tracker_.pass_drawn() == BindEvent::Resume) {
            if (boundKind_ == BindKind::Scene) {
                sceneResource_ = boundResource_;
                sceneFormat_ = boundFormat_;
            }
            reapply(context);
        }
    }
    if (tracker_.phase() != Phase::Scene || !boundRtv_ || boundSamples_ <= 1)
        return;
    if (firstSceneDraw_) {
        firstSceneDraw_ = false;
        camera_copy(context);
    }
    // The scene groups' vertex shaders: the first frames cutting is allowed in, then one frame every summary.
    if (boundKind_ == BindKind::Scene &&
        ((tracker_.ready() && applied_ <= kCensusFrames) || current_ % kSummaryEvery == kSummaryEvery - 2))
        twin_census(context);
}

void Cut::on_clear_state(void* c) {
    tick(static_cast<ID3D11DeviceContext*>(c));
    finalPending_ = false;
    gameVpCount_ = gameScCount_ = 0;
    vpCut_ = scCut_ = false;
    boundRtv_ = boundResource_ = nullptr;
    boundW_ = boundH_ = 0;
}

bool Cut::filter_viewports(uint32_t count, const void* in, void* out, bool countThem) {
    if (!cutting() || count != 1 || !in || !out)
        return false;
    const auto* v = static_cast<const D3D11_VIEWPORT*>(in);
    Rect r;
    int level = 0;
    const int e = tracker_.eye();
    Rounding how = Rounding::Round;
    const CutResult result = cut_rect(v->TopLeftX, v->TopLeftY, v->Width, v->Height, boundW_, boundH_, tracker_.width(),
                                      tracker_.height(), eye_[e], settings_.mips, r, level, settings_.anySize, &how);
    if (result == CutResult::Kept) {
        if (countThem)
            keptVp_.add(static_cast<uint32_t>(v->Width), static_cast<uint32_t>(v->Height));
        return false;
    }
    vpRule_ = result;
    auto* o = static_cast<D3D11_VIEWPORT*>(out);
    *o = *v;
    o->TopLeftX = static_cast<float>(r.x);
    o->TopLeftY = static_cast<float>(r.y);
    o->Width = static_cast<float>(r.w);
    o->Height = static_cast<float>(r.h);
    appliedVp_[0] = o->TopLeftX;
    appliedVp_[1] = o->TopLeftY;
    appliedVp_[2] = o->Width;
    appliedVp_[3] = o->Height;
    eyeCut_[e] = true;
    if (countThem) {
        if (result == CutResult::Full) {
            ++counts_.vpFull;
        } else if (result == CutResult::Scaled) {
            ++counts_.vpScaled;
            scaledVp_.add(boundW_, boundH_);
            if (scaledSaid_.size() < kScaledLines &&
                std::find(scaledSaid_.begin(), scaledSaid_.end(), std::make_pair(boundW_, boundH_)) == scaledSaid_.end()) {
                scaledSaid_.emplace_back(boundW_, boundH_);
                log(printf_string("any-size rule: a whole-target viewport on %ux%u (of the %ux%u image) cut to %d,%d %dx%d "
                                  "(scale %s; frame %llu, eye %d; said once per size)",
                                  boundW_, boundH_, tracker_.width(), tracker_.height(), r.x, r.y, r.w, r.h,
                                  rounding_name(how), static_cast<unsigned long long>(current_), e));
            }
        } else {
            ++counts_.vpMip;
            ++counts_.mipLevels[std::min(level, 15)];
        }
    }
    return true;
}

bool Cut::filter_scissors(uint32_t count, const void* in, void* out, bool countThem) {
    if (!cutting() || count != 1 || !in || !out)
        return false;
    const auto* s = static_cast<const D3D11_RECT*>(in);
    Rect r;
    int level = 0;
    const int e = tracker_.eye();
    const CutResult result = cut_rect(s->left, s->top, static_cast<double>(s->right) - s->left,
                                      static_cast<double>(s->bottom) - s->top, boundW_, boundH_, tracker_.width(),
                                      tracker_.height(), eye_[e], settings_.mips, r, level, settings_.anySize);
    if (result == CutResult::Kept) {
        if (countThem)
            keptSc_.add(static_cast<uint32_t>(std::max<LONG>(0, s->right - s->left)),
                        static_cast<uint32_t>(std::max<LONG>(0, s->bottom - s->top)));
        return false;
    }
    auto* o = static_cast<D3D11_RECT*>(out);
    o->left = r.x;
    o->top = r.y;
    o->right = r.x + r.w;
    o->bottom = r.y + r.h;
    eyeCut_[e] = true;
    if (countThem)
        ++(result == CutResult::Full ? counts_.scFull : result == CutResult::Scaled ? counts_.scScaled : counts_.scMip);
    return true;
}

bool Cut::on_viewports(void* c, uint32_t count, const void* in, void* out) {
    tick(static_cast<ID3D11DeviceContext*>(c));
    tracker_.viewports_set(count);
    if (tracker_.broken())
        cutFrame_ = false;
    gameVpCount_ = std::min(count, 16u);
    if (in && gameVpCount_)
        std::memcpy(gameVp_, in, gameVpCount_ * sizeof(D3D11_VIEWPORT));
    vpCut_ = filter_viewports(count, in, out, true);
    return vpCut_;
}

bool Cut::on_scissors(void* c, uint32_t count, const void* in, void* out) {
    tick(static_cast<ID3D11DeviceContext*>(c));
    gameScCount_ = std::min(count, 16u);
    if (in && gameScCount_)
        std::memcpy(gameSc_, in, gameScCount_ * sizeof(D3D11_RECT));
    scCut_ = filter_scissors(count, in, out, true);
    return scCut_;
}

// At a bind or an eye's start: the game's last viewports and scissors as the new state cuts them (the post's start hands
// them back as the game set them). Set only when that differs from what's applied.
void Cut::reapply(ID3D11DeviceContext* context) {
    D3D11_VIEWPORT v = {};
    if (gameVpCount_) {
        const bool cut = filter_viewports(gameVpCount_, gameVp_, &v, false);
        if (cut) {
            context->RSSetViewports(1, &v);
            vpCut_ = true;
        } else if (vpCut_) {
            context->RSSetViewports(gameVpCount_, reinterpret_cast<const D3D11_VIEWPORT*>(gameVp_));
            vpCut_ = false;
        }
    }
    D3D11_RECT s = {};
    if (gameScCount_) {
        const bool cut = filter_scissors(gameScCount_, gameSc_, &s, false);
        if (cut) {
            context->RSSetScissorRects(1, &s);
            scCut_ = true;
        } else if (scCut_) {
            context->RSSetScissorRects(gameScCount_, reinterpret_cast<const D3D11_RECT*>(gameSc_));
            scCut_ = false;
        }
    }
}

// The room (the image outside the eye's corner) cleared to black in the scene target, so what the post makes of it is
// the same every frame (the game's earlier uncut frames left their picture there). ClearView where the context has it
// (D3D11.1), else the whole target before the eye's first scene draw (the game draws the corner over it).
void Cut::clear_room(ID3D11DeviceContext* context, void* rtv) {
    if (!rtv)
        return;
    const int e = tracker_.eye();
    const LONG W = static_cast<LONG>(tracker_.width()), H = static_cast<LONG>(tracker_.height());
    const Rect& r = eye_[e];
    const FLOAT black[4] = {0, 0, 0, 0};
    if (context1_) {
        D3D11_RECT rooms[2] = {{r.x + r.w, 0, W, H}, {0, r.y + r.h, r.x + r.w, H}};
        context1_->ClearView(static_cast<ID3D11View*>(rtv), black, rooms, 2);
    } else {
        context->ClearRenderTargetView(static_cast<ID3D11RenderTargetView*>(rtv), black);
    }
    ++counts_.roomClears;
}

void Cut::post_started(ID3D11DeviceContext*) {
    const int e = tracker_.eye();
    if (e < 0 || e > 1)
        return;
    const EyeRun* run = tracker_.run(e);
    if (run && run->declared > 1)
        return;  // declared again after the scene came back: the first declaration's pass is the A/B's
    const uint32_t W = tracker_.width(), H = tracker_.height();
    extentW_[e].store(eyeCut_[e] ? static_cast<uint32_t>(eye_[e].w) : W);
    extentH_[e].store(eyeCut_[e] ? static_cast<uint32_t>(eye_[e].h) : H);
    extentKnown_.store(true);
    postStartPending_ = e;
    resolveResource_ = boundResource_;
    resolveFormat_ = boundFormat_;
}

// Eye 0's post's first pass is done (the next bind): the scene as resolved, copied on the cut frame before an uncut one
// and compared on the uncut one.
void Cut::after_post_start_pass(ID3D11DeviceContext* context) {
    if (postStartPending_ != 0 || tracker_.broken())
        return;
    // Only where this frame's eye 0 declared its post where the frame before ended its scene (an early declaration
    // would copy or compare a mid-scene state).
    const EyeRun* run = tracker_.run(0);
    const FrameResult& before = tracker_.last();
    if (!run || run->declared != 1 || run->hardStop || !before.hadSpan || before.eyes != 2 ||
        before.run[0].groups != run->declaredAfter)
        return;
    const bool identified = run->hasPostSig && run->postSig.format == sceneFormat_ && run->postSig.colours == 1 &&
                            !run->postSig.depth && resolveFormat_ == sceneFormat_ && resolveResource_;
    ID3D11Resource* source = static_cast<ID3D11Resource*>(identified ? resolveResource_ : sceneResource_);
    if (!source)
        return;
    ID3D11Texture2D* texture = nullptr;
    if (FAILED(source->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture))) || !texture)
        return;
    if (beforeUncut_ && cutFrame_ && eyeCut_[0]) {
        if (copy_region(context, texture, eye_[0], sceneCopy_, !identified, sceneFormat_))
            sceneCopy_.frame = current_;
    } else if (uncutFrame_ && sceneCopy_.texture && sceneCopy_.frame + 1 == current_) {
        const int32_t a[4] = {sceneCopy_.full ? eye_[0].x : 0, sceneCopy_.full ? eye_[0].y : 0, eye_[0].w, eye_[0].h};
        const int32_t b[4] = {0, 0, static_cast<int32_t>(tracker_.width()), static_cast<int32_t>(tracker_.height())};
        sqvfr::compare_regions(host_, context, sceneCopy_.texture, a, texture, b,
                               identified ? kSceneTag : kSceneMsaaTag);
        save_pair(context, "scene", sceneCopy_.texture, a, texture, b);
    }
    texture->Release();
}

// Eye 0's final 8-bit target is done (eye 1 starts): copied on the cut frame before an uncut one, compared on the uncut
// one; one A/B pair.
void Cut::eye0_final_done(ID3D11DeviceContext* context) {
    if (!finalResource_ || tracker_.broken())
        return;
    ID3D11Texture2D* texture = nullptr;
    if (FAILED(static_cast<ID3D11Resource*>(finalResource_)->QueryInterface(__uuidof(ID3D11Texture2D),
                                                                            reinterpret_cast<void**>(&texture))) ||
        !texture)
        return;
    if (beforeUncut_ && cutFrame_ && eyeCut_[0]) {
        if (copy_region(context, texture, eye_[0], finalCopy_, false, finalFormat_)) {
            finalCopy_.frame = current_;
            finalCopyResource_ = finalResource_;
            finalCopyPasses_ = final8Passes_;
        }
    } else if (uncutFrame_ && finalCopy_.texture && finalCopy_.frame + 1 == current_) {
        const int32_t a[4] = {0, 0, eye_[0].w, eye_[0].h};
        const int32_t b[4] = {0, 0, static_cast<int32_t>(tracker_.width()), static_cast<int32_t>(tracker_.height())};
        const bool same = finalCopyResource_ == finalResource_ && finalCopyPasses_ == final8Passes_;
        if (abLines_ < kAbLines || (!same && abOtherLines_++ < kAbLines)) {
            ++abLines_;
            log(printf_string("A/B final, frames %llu (cut) and %llu (uncut): A = eye 0's corner %dx%d of the 8-bit target its "
                              "post's last 8-bit pass drew into (pass %u of %u, texture %p), copied at eye 1's start; B = "
                              "the whole of the uncut frame's (pass %u of %u, texture %p), at the same point: %s",
                              static_cast<unsigned long long>(current_ - 1), static_cast<unsigned long long>(current_),
                              eye_[0].w, eye_[0].h, finalCopyPasses_, finalCopyPasses_, finalCopyResource_,
                              final8Passes_, final8Passes_, finalResource_,
                              same ? "the same texture, after the same pass" : "NOT the same texture or pass"));
        }
        if (sqvfr::compare_regions(host_, context, finalCopy_.texture, a, texture, b, kFinalTag)) {
            save_pair(context, "final", finalCopy_.texture, a, texture, b);
            ++pairs_;
            if (pairs_ >= settings_.samples && !verdictSaid_ && !can_verdict()) {
                verdictSaid_ = true;
                log(printf_string("S1 cut vs uncut: %u A/B pairs compared (the \"compare ac S1 final\" and \"compare ac S1 "
                                  "scene\" lines); no verdict line: this core can't give the compares' numbers back "
                                  "(no SqvfrHost::compare_result; PASS would be brightness 0.98..1.02 and cell median "
                                  "0.97..1.03)",
                                  pairs_));
            }
        }
    }
    texture->Release();
}

// The first ac_cut_save pairs' regions saved as images (SqvfrHost::save_region; a developer's switch, off by default).
void Cut::save_pair(ID3D11DeviceContext* context, const char* kind, ID3D11Texture2D* a, const int32_t (&ra)[4],
                    ID3D11Texture2D* b, const int32_t (&rb)[4]) {
    if (pairs_ >= settings_.save)
        return;
    const std::string base = printf_string("ac-S1-%s-pair%u-frame%llu", kind, pairs_ + 1,
                                           static_cast<unsigned long long>(current_));
    const bool okA = sqvfr::save_region(host_, context, a, ra, (base + "-A-cut").c_str());
    const bool okB = sqvfr::save_region(host_, context, b, rb, (base + "-B-uncut").c_str());
    log(printf_string("ac_cut_save: %s pair %u: A (the cut frame's eye-0 corner) %s, B (the uncut frame's whole image) %s "
                      "(the \"save\" lines name the files, in the captures folder)",
                      kind, pairs_ + 1, okA ? "queued" : "not queued", okB ? "queued" : "not queued"));
}

bool Cut::can_verdict() const {
    return host_ && host_->size >= offsetof(SqvfrHost, compare_result) + sizeof(host_->compare_result) &&
           host_->compare_result;
}

// The compares that came back (SqvfrHost::compare_result), kept by kind; after ac_cut_samples final pairs, one verdict
// line per kind.
void Cut::collect_results(ID3D11DeviceContext* context) {
    if (!can_verdict())
        return;
    SqvfrCompareResult r;
    for (const char* tag : {kSceneTag, kSceneMsaaTag})
        while (sqvfr::compare_result(host_, context, tag, r))
            if (sceneResults_.size() < CutSettings::kMaxSamples)
                sceneResults_.push_back(r);
    while (sqvfr::compare_result(host_, context, kFinalTag, r))
        if (finalResults_.size() < CutSettings::kMaxSamples)
            finalResults_.push_back(r);
    if (verdictSaid_ || finalResults_.size() < settings_.samples)
        return;
    verdictSaid_ = true;
    log(verdict_line("scene", sceneResults_));
    log(verdict_line("final", finalResults_));
}

// `r` of `source` into `copy`'s own texture (made or remade at that size and format, shader-readable for the compare);
// `resolve`: the source is multisampled, resolved whole into a full-size texture (its corner compared).
bool Cut::copy_region(ID3D11DeviceContext* context, ID3D11Texture2D* source, const Rect& r, EyeCopy& copy, bool resolve,
                      uint32_t format) {
    D3D11_TEXTURE2D_DESC d = {};
    source->GetDesc(&d);
    if (!device_ || r.w <= 0 || r.h <= 0 || static_cast<UINT>(r.x + r.w) > d.Width || static_cast<UINT>(r.y + r.h) > d.Height)
        return false;
    if (resolve != (d.SampleDesc.Count > 1))
        return false;
    D3D11_TEXTURE2D_DESC want = {};
    want.Width = resolve ? d.Width : static_cast<UINT>(r.w);
    want.Height = resolve ? d.Height : static_cast<UINT>(r.h);
    want.MipLevels = want.ArraySize = 1;
    want.Format = resolve ? static_cast<DXGI_FORMAT>(format) : d.Format;
    want.SampleDesc.Count = 1;
    want.Usage = D3D11_USAGE_DEFAULT;
    want.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (copy.texture) {
        D3D11_TEXTURE2D_DESC have = {};
        copy.texture->GetDesc(&have);
        if (have.Width != want.Width || have.Height != want.Height || have.Format != want.Format)
            release(copy.texture);
    }
    if (!copy.texture && FAILED(device_->CreateTexture2D(&want, nullptr, &copy.texture)))
        return false;
    copy.full = resolve;
    if (resolve) {
        context->ResolveSubresource(copy.texture, 0, source, 0, static_cast<DXGI_FORMAT>(format));
    } else {
        const D3D11_BOX box = {static_cast<UINT>(r.x), static_cast<UINT>(r.y), 0, static_cast<UINT>(r.x + r.w),
                               static_cast<UINT>(r.y + r.h), 1};
        context->CopySubresourceRegion(copy.texture, 0, 0, 0, 0, source, 0, &box);
    }
    return true;
}

// cbCamera (a 320-byte constant buffer at VS slot 0) at an eye's first scene draw, copied on the GPU for its off-axis
// term (+72), in the first frames of each session and once per summary; never read from the game's mapped memory.
void Cut::camera_copy(ID3D11DeviceContext* context) {
    const int e = tracker_.eye();
    const bool want = (!offAxisRead_[0] || !offAxisRead_[1]) || current_ % kSummaryEvery == kSummaryEvery - 3;
    if (!want || e < 0 || e > 1 || !device_ || cameraReads_.size() >= kCameraReadsMax)
        return;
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
            r.eye = e;
            cameraReads_.push_back(r);
        }
    }
    cb->Release();
}

void Cut::read_cameras(ID3D11DeviceContext* context) {
    for (auto it = cameraReads_.begin(); it != cameraReads_.end();) {
        if (current_ < it->frame + 2) {
            ++it;
            continue;
        }
        D3D11_MAPPED_SUBRESOURCE m = {};
        const HRESULT hr = context->Map(it->staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == S_OK && m.pData) {
            float v = 0;
            std::memcpy(&v, static_cast<const uint8_t*>(m.pData) + kOffAxisOffset, sizeof(v));
            context->Unmap(it->staging, 0);
            offAxis_[it->eye] = v;
            offAxisRead_[it->eye] = true;
        } else if (hr == DXGI_ERROR_WAS_STILL_DRAWING && current_ < it->frame + kCameraGiveUp) {
            ++it;
            continue;
        }
        release(it->staging);
        it = cameraReads_.erase(it);
    }
    if (!cameraSaid_ && offAxisRead_[0] && offAxisRead_[1]) {
        cameraSaid_ = true;
        const double l = tanLeft_.load(), r = tanRight_.load();
        const int left = left_span(offAxis_[0], offAxis_[1], l, r);
        log(printf_string("which span is which eye: cbCamera's off-axis term (+72) is %+.5f in span 0 and %+.5f in span 1; "
                          "OpenXR's left view has tangents %.4f..%.4f, so %s (both spans' rects are the same size, so the "
                          "submitted extents don't depend on it)",
                          offAxis_[0], offAxis_[1], l, r,
                          left < 0 ? "which is the left eye can't be told"
                                   : printf_string("span %d is the left eye (DirectX's left-handed off-centre projection: "
                                                   "-(tanL + tanR) / (tanR - tanL) at +72)",
                                                   left)
                                         .c_str()));
    }
}

// The vertex shaders bound in the eyes' scene groups: their twins (the multi-view shader service, at the slots this mod
// chose; on NVIDIA's backend each shader carries both), the input layout bound with them, and the draws.
void Cut::twin_census(ID3D11DeviceContext* context) {
    if (censusLastFrame_ != current_) {
        censusLastFrame_ = current_;
        ++censusFrames_;
    }
    ID3D11VertexShader* vs = nullptr;
    context->VSGetShader(&vs, nullptr, nullptr);
    if (!vs)
        return;
    auto it = shaders_.find(vs);
    if (it == shaders_.end() && shaders_.size() < 4096) {
        VsInfo info;
        info.firstFrame = current_;
        for (int k = 0; k < 2; ++k) {
            IUnknown* t = nullptr;
            UINT size = sizeof(t);
            if (SUCCEEDED(vs->GetPrivateData(k == 0 ? sqvfr::kMultiViewTwin : sqvfr::kMultiViewInstancedTwin, &size, &t)) &&
                t) {
                (k == 0 ? info.nvTwin : info.instTwin) = true;
                t->Release();
            }
        }
        it = shaders_.emplace(vs, info).first;
    }
    if (it != shaders_.end()) {
        VsInfo& info = it->second;
        if (info.layout < 1) {  // the input layout's mark (a layout the service saw made), once one is
            ID3D11InputLayout* layout = nullptr;
            context->IAGetInputLayout(&layout);
            if (layout) {
                UINT kind = 0, size = sizeof(kind);
                info.layout = SUCCEEDED(layout->GetPrivateData(sqvfr::kMultiViewLayoutKind, &size, &kind)) ? 1 : 0;
                layout->Release();
            }
        }
        ++info.draws;
        const int32_t backend = host_ && host_->size >= offsetof(SqvfrHost, multi_view_shaders_backend) + sizeof(void*) &&
                                        host_->multi_view_shaders_backend
                                    ? host_->multi_view_shaders_backend()
                                    : SQVFR_MVS_BACKEND_NONE;
        ++censusDraws_;
        censusDrawsTwin_ += (backend == SQVFR_MVS_BACKEND_INSTANCED ? info.instTwin : info.nvTwin) ? 1 : 0;
    }
    vs->Release();
}

// Once per session, after the census's first frames: each vertex shader without the backend's twin, and why it may have
// none. The service gives a shader no twin when it never saw it made (made before it hooked the device: its bytecode
// can't be had afterwards) or when it refused it (the remap's slot in use, the conversion failed). The SDK names neither
// on the shader object; the input layout bound with it says which device time it is from (the service marks every
// layout it saw made), so a shader without a twin whose layout is marked is most likely a refusal.
void Cut::census_lines() {
    censusSaid_ = true;
    const int32_t backend = host_ && host_->size >= offsetof(SqvfrHost, multi_view_shaders_backend) + sizeof(void*) &&
                                    host_->multi_view_shaders_backend
                                ? host_->multi_view_shaders_backend()
                                : SQVFR_MVS_BACKEND_NONE;
    const bool countable = host_ && host_->size >= offsetof(SqvfrHost, multi_view_shaders_count) + sizeof(void*) &&
                           host_->multi_view_shaders_count;
    const uint64_t late = countable ? host_->multi_view_shaders_count(SQVFR_MVS_COUNT_LAYOUTS_TO_CHECK) : 0;
    std::vector<std::pair<const void*, VsInfo>> without;
    uint64_t draws = 0, drawsBefore = 0, drawsMarked = 0, drawsNoLayout = 0;
    size_t before = 0, marked = 0, noLayout = 0;
    for (const auto& [vs, info] : shaders_) {
        if (backend == SQVFR_MVS_BACKEND_INSTANCED ? info.instTwin : info.nvTwin)
            continue;
        without.emplace_back(vs, info);
        draws += info.draws;
        if (info.layout == 1) {
            ++marked;
            drawsMarked += info.draws;
        } else if (info.layout == 0) {
            ++before;
            drawsBefore += info.draws;
        } else {
            ++noLayout;
            drawsNoLayout += info.draws;
        }
    }
    std::sort(without.begin(), without.end(), [](const auto& a, const auto& b) { return a.second.draws > b.second.draws; });
    const auto u = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    log(printf_string("twins (session %u, %llu sampled frames): %zu of %zu vertex shaders in the eyes' scene groups have no "
                      "%s twin, %llu of their %llu draws; by the input layout bound with them: made before the service "
                      "hooked the device %zu (%llu draws), seen made %zu (%llu draws: most likely refused, e.g. \"the "
                      "remap's constant buffer slot is in use\"), none bound %zu (%llu draws); the service says layouts "
                      "made before its hook on this device: %s",
                      sessions_, u(censusFrames_), without.size(), shaders_.size(),
                      backend == SQVFR_MVS_BACKEND_INSTANCED ? "instancing" : "NVIDIA", u(draws), u(censusDraws_), before,
                      u(drawsBefore), marked, u(drawsMarked), noLayout, u(drawsNoLayout),
                      !countable ? "not asked (an older core)" : late ? "yes (it was hooked late)" : "no"));
    for (size_t i = 0; i < without.size() && i < kNoTwinLines; ++i) {
        const VsInfo& info = without[i].second;
        log(printf_string("twins: no twin: vertex shader %p: %llu draws in the sampled frames (first seen frame %llu), its "
                          "input layout %s%s",
                          without[i].first, u(info.draws), u(info.firstFrame),
                          info.layout == 1 ? "seen made by the service (the shader most likely refused)"
                          : info.layout == 0 ? "made before the service hooked the device (so most likely the shader too)"
                                             : "none (vertex-id draws)",
                          info.instTwin != info.nvTwin ? printf_string(" (the %s twin it has)",
                                                                       info.instTwin ? "instanced" : "NVIDIA")
                                                             .c_str()
                                                       : ""));
    }
    if (without.size() > kNoTwinLines)
        log(printf_string("twins: %zu more without a twin not named", without.size() - kNoTwinLines));
    log("twins: the shaders the service refused (its \"the remap's constant buffer slot is in use\" lines, named by its "
        "own hash) can't be matched to these objects through the SDK: that needs the service to mark each vertex shader "
        "it saw made (a private-data entry with its hash and its refusal, kMultiViewTwin's neighbour)");
}

// ---- The probe's view ----

std::string Cut::pass_note() const {
    const int e = tracker_.eye();
    std::string note;
    if (e < 0)
        note = "[no eye]";
    else if (tracker_.phase() == Phase::Post)
        note = printf_string("[post eye %d]", e);
    else if (boundKind_ == BindKind::Scene)
        note = printf_string("[scene eye %d group %u]", e, tracker_.group());
    else
        note = printf_string("[side eye %d after group %u]", e, tracker_.group());
    if (vpCut_)
        note += printf_string(" [cut %.0f,%.0f %.0fx%.0f%s]", appliedVp_[0], appliedVp_[1], appliedVp_[2], appliedVp_[3],
                              vpRule_ == CutResult::Scaled ? " by the any-size rule" : "");
    else
        note += cutting() ? " [kept]" : cutFrame_ ? " [kept: not cutting here]" : " [kept: frame not cut]";
    return note;
}

std::string Cut::frame_note(uint64_t frame) const {
    if (frame != lastFinished_)
        return printf_string("the cut's tracker: frame %llu not finished by it (its last: %llu)",
                             static_cast<unsigned long long>(frame), static_cast<unsigned long long>(lastFinished_));
    const FrameResult& r = tracker_.last();
    if (!r.hadSpan)
        return "the cut's tracker saw no eye span";
    std::string eyes;
    for (uint32_t e = 0; e < r.kept(); ++e) {
        const EyeRun& x = r.run[e];
        eyes += printf_string("%seye %u %s: %u scene groups, %u expected, post declared %u time%s (first after group %u, "
                              "at %s), the scene came back %u time%s%s; the pass after its last group %s",
                              e ? "; " : "", e, outcome_name(x.outcome), x.groups, x.expected, x.declared,
                              x.declared == 1 ? "" : "s", x.declaredAfter,
                              x.hasPostSig ? signature_text(x.postSig).c_str() : "-", x.resumes, x.resumes == 1 ? "" : "s",
                              x.hardStop ? ", by the hard stop (the eye-size 8-bit bind)" : "",
                              x.hasAfterLast ? signature_text(x.afterLast).c_str() : "none");
    }
    return printf_string("the cut's tracker: %s; the frame %s; %s", tracker_.shape_text().c_str(),
                         lastWasCut_ ? "cut" : lastWasUncut_ ? "uncut (the A/B's)" : r.ready ? "not cut" : "settling (not cut)",
                         eyes.c_str());
}

}  // namespace acmod
