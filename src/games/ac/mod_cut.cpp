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
constexpr uint32_t kOffAfterMismatches = 30;  // frames in a row that don't match: QVFR off for the launch
constexpr uint64_t kCameraGiveUp = 300;
constexpr size_t kCameraReadsMax = 8;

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
    // The render thread's frame state, fresh (no observer runs until the hooks go in). What was learned stays: the
    // game's renderer is the same across OpenComposite's sessions (it's learned again if the image's size changes).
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
    withTwin_.clear();
    withoutTwin_.clear();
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
    return cutFrame_ && !off_.load(std::memory_order_relaxed) && tracker_.matches() && tracker_.phase() == Phase::Scene &&
           rects_ && e >= 0 && e < 2;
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
    const bool learned = tracker_.learned();
    cutFrame_ = uncutFrame_ = beforeUncut_ = false;
    if (learned && !off_.load()) {
        const uint64_t n = applied_++;
        uncutFrame_ = uncut_frame(n, settings_.every);
        beforeUncut_ = settings_.cut && before_uncut(n, settings_.every);
        cutFrame_ = settings_.cut && rects_ && !uncutFrame_;
    }
    eyeCut_[0] = eyeCut_[1] = false;
    roomCleared_ = false;
    postStartPending_ = -1;
    resolveResource_ = finalResource_ = nullptr;
    firstSceneDraw_ = false;
    sqvfr::compare_regions_poll(host_, context);
    if (!cameraReads_.empty())
        read_cameras(context);
    if (frame && frame % kSummaryEvery == 0)
        summary(false);
}

void Cut::finish_frame(ID3D11DeviceContext*) {
    const bool wasLearned = tracker_.learned();
    tracker_.end_frame();
    if (!wasLearned) {
        if (tracker_.had_span())
            ++counts_.framesLearning;
        if (tracker_.learned() && !learnSaid_) {
            learnSaid_ = true;
            const LearnedShape& s = tracker_.shape();
            std::string sides;
            for (const Signature& g : s.sides)
                sides += (sides.empty() ? "" : ", ") + signature_text(g);
            log(printf_string("learned the frame's shape over %u frames of two eyes (uncut): each eye's post starts at its "
                              "first %s pass after its last scene group%s; full-size side passes inside the scene: %s; "
                              "cutting from the next frame",
                              tracker_.learn_good(), signature_text(s.post).c_str(),
                              s.resolves() ? " (the scene's own resolve)" : " (not the scene's format: no resolve of its own)",
                              sides.empty() ? "none" : sides.c_str()));
        } else if (tracker_.learn_failed()) {
            go_off("the frame's shape wasn't learned (" + tracker_.learn_note() + ")");
        }
        if (!tracker_.had_span())
            ++counts_.framesNoEyes;
        return;
    }
    if (!tracker_.had_span()) {
        ++counts_.framesNoEyes;
        // Nothing drawn per eye this frame (a menu, a load): the images go out whole.
        const uint32_t W = offeredW_.load(), H = offeredH_.load();
        for (int e = 0; e < 2; ++e) {
            extentW_[e].store(W);
            extentH_[e].store(H);
        }
        return;
    }
    if (!tracker_.matches()) {
        ++counts_.framesMismatch;
        lastMismatch_ = tracker_.mismatch();
        if (counts_.framesMismatch <= 5)
            log(printf_string("frame %llu doesn't match the learned shape (%s): cut no further, counted",
                              static_cast<unsigned long long>(current_), lastMismatch_.c_str()));
        if (++mismatchRun_ >= kOffAfterMismatches && !off_.load())
            go_off(printf_string("%u frames in a row don't match the learned shape (the last: %s; single-pass stereo "
                                 "draws both eyes in one span)",
                                 mismatchRun_, lastMismatch_.c_str()));
        return;
    }
    mismatchRun_ = 0;
    if (uncutFrame_)
        ++counts_.framesUncut;
    else if (cutFrame_)
        ++counts_.framesCut;
}

void Cut::summary(bool once) {
    const uint32_t W = offeredW_.load(), H = offeredH_.load();
    if (once) {
        log(printf_string("offered %ux%u per eye; the scene target %s; eye rects in the image (view_rect_in_image): eye 0 "
                          "%d,%d %dx%d, eye 1 %d,%d %dx%d (%.1f%% x %.1f%% of it); ac_cut %d, ac_cut_mips %d, ac_cut_every "
                          "%u, ac_cut_samples %u (read at each session's start)",
                          W, H, sceneFormat_ ? printf_string("%ux%u %s", boundW_, boundH_, format_name(sceneFormat_).c_str()).c_str() : "not seen yet",
                          eye_[0].x, eye_[0].y, eye_[0].w, eye_[0].h, eye_[1].x, eye_[1].y, eye_[1].w, eye_[1].h,
                          W ? 100.0 * eye_[0].w / W : 0.0, H ? 100.0 * eye_[0].h / H : 0.0, settings_.cut ? 1 : 0,
                          settings_.mips ? 1 : 0, settings_.every, settings_.samples));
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
    log(printf_string("summary frame %llu (session %u): %.1f fps over %llu frames; frames cut %llu, uncut for the A/B %llu, "
                      "not matching %llu%s%s%s, without eye spans %llu, learning %llu; viewports cut %llu (whole image) + "
                      "%llu (mip levels %s), scissors cut %llu + %llu; left as they were in the eyes' scene parts: "
                      "viewports %s; scissors %s; rooms cleared %llu; full-size passes unlike the learned side passes %llu",
                      static_cast<unsigned long long>(current_), sessions_, seconds > 0 ? frames / seconds : 0.0,
                      static_cast<unsigned long long>(frames), static_cast<unsigned long long>(counts_.framesCut),
                      static_cast<unsigned long long>(counts_.framesUncut),
                      static_cast<unsigned long long>(counts_.framesMismatch), lastMismatch_.empty() ? "" : " (last: ",
                      lastMismatch_.c_str(), lastMismatch_.empty() ? "" : ")",
                      static_cast<unsigned long long>(counts_.framesNoEyes),
                      static_cast<unsigned long long>(counts_.framesLearning), static_cast<unsigned long long>(counts_.vpFull),
                      static_cast<unsigned long long>(counts_.vpMip), levels.empty() ? "none" : levels.c_str(),
                      static_cast<unsigned long long>(counts_.scFull), static_cast<unsigned long long>(counts_.scMip),
                      keptVp_.text().c_str(), keptSc_.text().c_str(), static_cast<unsigned long long>(counts_.roomClears),
                      static_cast<unsigned long long>(tracker_.unlearned_sides())));
    log(printf_string("summary frame %llu: vertex shaders seen in the eyes' scenes (sampled frames): %zu with a multi-view "
                      "twin at slot 8, %zu without (the service's own log says why); backend %s; off-axis (+72) span 0 %s, "
                      "span 1 %s; A/B pairs compared %u (their line after %u); QVFR %s",
                      static_cast<unsigned long long>(current_), withTwin_.size(), withoutTwin_.size(), backend_name(backend),
                      offAxisRead_[0] ? printf_string("%+.5f", offAxis_[0]).c_str() : "not read",
                      offAxisRead_[1] ? printf_string("%+.5f", offAxis_[1]).c_str() : "not read", pairs_, settings_.samples,
                      off_.load() ? "off" : "on"));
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
    const Signature sig = {colour.format, colours, dsv != nullptr};
    const bool post = tracker_.bind(kind, sig, colour.resource);
    if (kind == BindKind::Scene && tracker_.phase() == Phase::Scene) {
        sceneResource_ = boundResource_;
        sceneFormat_ = colour.format;
        if (cutting() && !roomCleared_)
            clear_room(context, rtv0);
        roomCleared_ = true;
        if (!onceSaid_ && tracker_.learned()) {
            onceSaid_ = true;
            summary(true);
        }
    }
    if (post)
        post_started(context);
    if (tracker_.phase() == Phase::Post && tracker_.eye() == 0 && kind == BindKind::FullFlat && is_8bit_colour(colour.format)) {
        finalResource_ = boundResource_;
        finalFormat_ = colour.format;
    }
    if (!tracker_.matches())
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
    if (before == 0 && phaseBefore == Phase::Post && tracker_.eye() == 1)
        eye0_final_done(context);
    eye_started(context);
    if (!tracker_.matches())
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
        tracker_.pass_drawn();
    }
    if (tracker_.phase() != Phase::Scene || !boundRtv_ || boundSamples_ <= 1)
        return;
    if (firstSceneDraw_) {
        firstSceneDraw_ = false;
        camera_copy(context);
    }
    // A few frames' vertex shaders, then one frame every summary.
    if (tracker_.learned() && (applied_ <= 3 || current_ % kSummaryEvery == kSummaryEvery - 2))
        twin_census(context);
}

void Cut::on_clear_state(void* c) {
    tick(static_cast<ID3D11DeviceContext*>(c));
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
    const CutResult result = cut_rect(v->TopLeftX, v->TopLeftY, v->Width, v->Height, boundW_, boundH_, tracker_.width(),
                                      tracker_.height(), eye_[e], settings_.mips, r, level);
    if (result == CutResult::Kept) {
        if (countThem)
            keptVp_.add(static_cast<uint32_t>(v->Width), static_cast<uint32_t>(v->Height));
        return false;
    }
    auto* o = static_cast<D3D11_VIEWPORT*>(out);
    *o = *v;
    o->TopLeftX = static_cast<float>(r.x);
    o->TopLeftY = static_cast<float>(r.y);
    o->Width = static_cast<float>(r.w);
    o->Height = static_cast<float>(r.h);
    eyeCut_[e] = true;
    if (countThem) {
        if (result == CutResult::Full) {
            ++counts_.vpFull;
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
                                      tracker_.height(), eye_[e], settings_.mips, r, level);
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
        ++(result == CutResult::Full ? counts_.scFull : counts_.scMip);
    return true;
}

bool Cut::on_viewports(void* c, uint32_t count, const void* in, void* out) {
    tick(static_cast<ID3D11DeviceContext*>(c));
    tracker_.viewports_set(count);
    if (!tracker_.matches())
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
    if (postStartPending_ != 0 || !tracker_.matches())
        return;
    const bool identified = tracker_.shape().resolves() && resolveFormat_ == sceneFormat_ && resolveResource_;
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
                               identified ? "ac S1 scene (A cut, B uncut; the game's resolve)"
                                          : "ac S1 scene (A cut, B uncut; the MSAA scene resolved)");
    }
    texture->Release();
}

// Eye 0's final 8-bit target is done (eye 1 starts): copied on the cut frame before an uncut one, compared on the uncut
// one; one A/B pair.
void Cut::eye0_final_done(ID3D11DeviceContext* context) {
    if (!finalResource_ || !tracker_.matches())
        return;
    ID3D11Texture2D* texture = nullptr;
    if (FAILED(static_cast<ID3D11Resource*>(finalResource_)->QueryInterface(__uuidof(ID3D11Texture2D),
                                                                            reinterpret_cast<void**>(&texture))) ||
        !texture)
        return;
    if (beforeUncut_ && cutFrame_ && eyeCut_[0]) {
        if (copy_region(context, texture, eye_[0], finalCopy_, false, finalFormat_))
            finalCopy_.frame = current_;
    } else if (uncutFrame_ && finalCopy_.texture && finalCopy_.frame + 1 == current_) {
        const int32_t a[4] = {0, 0, eye_[0].w, eye_[0].h};
        const int32_t b[4] = {0, 0, static_cast<int32_t>(tracker_.width()), static_cast<int32_t>(tracker_.height())};
        if (sqvfr::compare_regions(host_, context, finalCopy_.texture, a, texture, b, "ac S1 final (A cut, B uncut)")) {
            ++pairs_;
            if (pairs_ >= settings_.samples && !verdictSaid_) {
                verdictSaid_ = true;
                log(printf_string("S1 cut vs uncut: %u A/B pairs compared (the \"compare ac S1 final\" and \"compare ac S1 "
                                  "scene\" lines); no verdict line: the mod can't get the compares' numbers back "
                                  "(SqvfrHost::compare_regions only logs them; PASS would be brightness 0.98..1.02 and cell "
                                  "median 0.97..1.03)",
                                  pairs_));
            }
        }
    }
    texture->Release();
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

// The vertex shaders bound in the eyes' scene parts, with their twin (the multi-view shader service, at the slots this
// mod chose) or without.
void Cut::twin_census(ID3D11DeviceContext* context) {
    ID3D11VertexShader* vs = nullptr;
    context->VSGetShader(&vs, nullptr, nullptr);
    if (!vs)
        return;
    if (!withTwin_.count(vs) && !withoutTwin_.count(vs) && withTwin_.size() + withoutTwin_.size() < 4096) {
        bool twin = false;
        for (const GUID& g : {sqvfr::kMultiViewTwin, sqvfr::kMultiViewInstancedTwin}) {
            IUnknown* t = nullptr;
            UINT size = sizeof(t);
            if (SUCCEEDED(vs->GetPrivateData(g, &size, &t)) && t) {
                twin = true;
                t->Release();
            }
        }
        (twin ? withTwin_ : withoutTwin_).insert(vs);
    }
    vs->Release();
}

}  // namespace acmod
