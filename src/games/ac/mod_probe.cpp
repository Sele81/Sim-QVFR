// Assetto Corsa's mod: the log-only D3D11 probe (mod_probe.h). Built with the SDK alone: the game's D3D11 calls come
// through the core's hooks (SqvfrHost::d3d11_hooks_install) to the observers below; what the observers don't hand over
// (the shaders bound, the stream-out targets, VS slot 0's buffer, the viewport) the probe asks the context itself, with
// D3D11's own Get calls, inside an observer (where its calls go straight to D3D11) and only in the frames it describes.
#include "mod_probe.h"

#include <d3d11.h>

#include "mod_multi_view.hpp"

#include <algorithm>
#include <cstring>

namespace acmod {

namespace {

std::atomic<Probe*> g_probe{nullptr};

// A frame without any eye pass this many times (frames with draws): one line, then only every ac_probe_every-th frame
// looks again.
constexpr uint32_t kQuietAfter = 1800;
constexpr size_t kViewCacheMax = 4096;
// A camera copy not back this many frames after it was made: logged as lost.
constexpr uint64_t kReadbackFrames = 300;

template <class F> void guarded(const char* where, F&& f) {
    Probe* p = g_probe.load(std::memory_order_acquire);
    if (!p)
        return;
    try {
        f(*p);
    } catch (...) {
        p->fault(where);
    }
}

void t_targets(void* c, uint32_t n, void* const* rtvs, void* dsv) {
    guarded("targets", [&](Probe& p) { p.on_targets(c, n, rtvs, dsv); });
}
void t_draw_call_after(void* c, const SqvfrDrawCall* call) {
    guarded("draw", [&](Probe& p) { p.on_draw(c, call); });
}
void t_unmap(void* c, void* resource, uint32_t) {
    guarded("unmap", [&](Probe& p) { p.on_unmap(c, resource); });
}
void t_update(void* c, void* resource, uint32_t, const void*, const void*, uint32_t, uint32_t) {
    guarded("update", [&](Probe& p) { p.on_update(c, resource); });
}
void t_resolve(void* c, void*, uint32_t, void* src, uint32_t, uint32_t) {
    guarded("resolve", [&](Probe& p) { p.on_resolve(c, src); });
}
void t_bind(void* c, int32_t entry, uint32_t start, uint32_t count, void* const* items, const uint32_t*, const uint32_t*) {
    guarded("bind", [&](Probe& p) { p.on_bind(c, entry, start, count, items); });
}

constexpr uint32_t bit(int entry) { return 1u << entry; }

// The D3D11 entries the probe asks the core to hook.
constexpr uint32_t kWanted =
    bit(SQVFR_D3D11_OM_SET_RENDER_TARGETS) | bit(SQVFR_D3D11_OM_SET_RENDER_TARGETS_AND_UAVS) |
    bit(SQVFR_D3D11_DRAW_INDEXED) | bit(SQVFR_D3D11_DRAW) | bit(SQVFR_D3D11_DRAW_INDEXED_INSTANCED) |
    bit(SQVFR_D3D11_DRAW_INSTANCED) | bit(SQVFR_D3D11_DRAW_INDEXED_INSTANCED_INDIRECT) |
    bit(SQVFR_D3D11_DRAW_INSTANCED_INDIRECT) | bit(SQVFR_D3D11_DRAW_AUTO) | bit(SQVFR_D3D11_UNMAP) |
    bit(SQVFR_D3D11_UPDATE_SUBRESOURCE) | bit(SQVFR_D3D11_RESOLVE_SUBRESOURCE) |
    bit(SQVFR_D3D11_VS_SET_CONSTANT_BUFFERS) | bit(SQVFR_D3D11_VS_SET_CONSTANT_BUFFERS1) | bit(SQVFR_D3D11_CLEAR_STATE);

template <class T> void release(T*& p) {
    if (p)
        p->Release();
    p = nullptr;
}

}  // namespace

SqvfrD3D11Observers probe_observers(Probe* probe) {
    g_probe.store(probe, std::memory_order_release);
    SqvfrD3D11Observers o = {};
    o.size = sizeof(o);
    o.targets = t_targets;
    o.draw_call_after = t_draw_call_after;
    o.unmap = t_unmap;
    o.update = t_update;
    o.resolve = t_resolve;
    o.bind = t_bind;
    return o;
}

void probe_unbind() { g_probe.store(nullptr, std::memory_order_release); }

// ---- Outside the render thread ----

void Probe::log(const std::string& line) const {
    if (host_ && host_->log)
        host_->log(SQVFR_LOG_INFO, ("ac probe: " + line).c_str());
}

bool Probe::hooks_available() const {
    return host_ && host_->size >= offsetof(SqvfrHost, d3d11_hooks_bypass) + sizeof(host_->d3d11_hooks_bypass) &&
           host_->d3d11_hooks_install && host_->d3d11_hooks_uninstall && host_->d3d11_hooks_rescan;
}

void Probe::configure(const ProbeSettings& settings) { settings_ = settings; }

void Probe::offered(uint32_t width, uint32_t height) {
    const uint32_t oldW = offeredW_.exchange(width), oldH = offeredH_.exchange(height);
    if (settings_.on && (oldW != width || oldH != height))
        log(printf_string("the runtime offered %ux%u per eye: the eye pass rule's size", width, height));
}

void Probe::session_start(void* device) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++sessions_;
    if (!settings_.on)
        return;
    if (installed_)  // a session that never ended: start clean
        uninstall_locked();
    if (done_.load()) {
        log(printf_string("session %u: nothing left to observe (the probe has finished)", sessions_));
        return;
    }
    if (!device || !hooks_available()) {
        log(printf_string("session %u: %s: nothing observed", sessions_,
                          device ? "this core offers no D3D11 hooks" : "no D3D11 device"));
        return;
    }
    device_ = static_cast<ID3D11Device*>(device);
    device_->AddRef();
    device_->GetImmediateContext(&context_);
    // The render thread's state, fresh (no observer runs until the install below).
    current_ = UINT64_MAX;
    mode_ = Mode::Idle;
    framesWithoutEye_ = 0;
    views_.clear();
    writes_.clear();
    shaders_[0].clear();
    shaders_[1].clear();
    vsSlot13_ = nullptr;
    camera_ = nullptr;
    const SqvfrD3D11Observers observers = probe_observers(this);
    if (context_ && host_->d3d11_hooks_install(context_, kWanted, &observers)) {
        installed_ = true;
        log(printf_string("session %u: observing the game's immediate context (offered %ux%u; %u frame%s to describe, "
                          "then a summary every %u frames)",
                          sessions_, offeredW_.load(), offeredH_.load(), settings_.frames - std::min(described_, settings_.frames),
                          settings_.frames - std::min(described_, settings_.frames) == 1 ? "" : "s", settings_.every));
        return;
    }
    probe_unbind();
    release(context_);
    release(device_);
    log(printf_string("session %u: the core refused the D3D11 hooks (its log says why): nothing observed", sessions_));
}

void Probe::session_end() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!installed_)
        return;
    uninstall_locked();
    log(printf_string("session %u ended: hooks removed", sessions_));
}

// mutex_ held. The observers are waited out by the core's uninstall; only then is the render thread's state let go.
void Probe::uninstall_locked() {
    probe_unbind();
    host_->d3d11_hooks_uninstall();
    installed_ = false;
    release_copies(true);
    release(context_);
    release(device_);
}

void Probe::release_copies(bool sayLost) {
    uint32_t lost = 0;
    for (CameraCopy& c : copies_) {
        lost += !c.read;
        release(c.staging);
    }
    if (sayLost && lost)
        log(printf_string("%u cbCamera cop%s not read back before the session ended", lost, lost == 1 ? "y" : "ies"));
    copies_.clear();
    copiesLogged_ = 0;
}

void Probe::frame_end() {
    frame_.fetch_add(1, std::memory_order_acq_rel);
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock() || !installed_)
        return;
    if (done_.load()) {
        uninstall_locked();
        log("finished: hooks removed for the rest of the process");
        return;
    }
    host_->d3d11_hooks_rescan();
}

void Probe::fault(const char* where) {
    done_.store(true);
    mode_ = Mode::Idle;
    if (!faultSaid_) {
        faultSaid_ = true;
        log(printf_string("an exception in the %s observer: the probe stops", where));
    }
}

// ---- The render thread ----

void Probe::tick(void* context) {
    const uint64_t frame = frame_.load(std::memory_order_acquire);
    if (frame != current_) {
        if (current_ != UINT64_MAX)
            finish_frame();
        begin_frame(frame);
        if (!copies_.empty() && copiesLogged_ < copies_.size())
            try_read_copies(static_cast<ID3D11DeviceContext*>(context));
    }
}

void Probe::begin_frame(uint64_t frame) {
    current_ = frame;
    mode_ = Mode::Idle;
    if (done_.load(std::memory_order_relaxed))
        return;
    const bool nth = settings_.every && frame % settings_.every == 0;
    if (described_ < settings_.frames && (!quiet_ || nth))
        mode_ = Mode::Describe;
    else if (described_ >= settings_.frames && nth)
        mode_ = Mode::Sample;
    if (mode_ == Mode::Idle)
        return;
    outline_.begin(offeredW_.load(std::memory_order_relaxed), offeredH_.load(std::memory_order_relaxed),
                   mode_ == Mode::Describe);
    writes_.clear();
    shaders_[0].clear();
    shaders_[1].clear();
    cameraTaken_[0] = cameraTaken_[1] = false;
    if (views_.size() > kViewCacheMax)
        views_.clear();
}

void Probe::finish_frame() {
    const Mode mode = mode_;
    mode_ = Mode::Idle;
    if (mode == Mode::Idle)
        return;
    outline_.finish();
    const std::vector<Eye>& eyes = outline_.eyes();
    if (mode == Mode::Describe) {
        if (outline_.draw_count() == 0)
            return;
        if (eyes.empty()) {
            if (!quiet_ && ++framesWithoutEye_ >= kQuietAfter) {
                quiet_ = true;
                std::string best = outline_.has_best_miss()
                                       ? ", the largest MSAA pass with depth this frame: " + describe_target(outline_.best_miss())
                                       : std::string(", no MSAA pass with depth this frame");
                if (!noEyeSaid_)
                    log(printf_string("no eye pass recognised in %u frames (the rule: MSAA colour with depth at the "
                                      "offered %ux%u%s); looking again every %u frames",
                                      kQuietAfter, offeredW_.load(), offeredH_.load(), best.c_str(), settings_.every));
                noEyeSaid_ = true;
                if (!settings_.every)
                    done_.store(true);
            }
            return;
        }
        if (quiet_)
            log(printf_string("an eye pass recognised at frame %llu after all: describing from here",
                              static_cast<unsigned long long>(current_)));
        quiet_ = false;
        framesWithoutEye_ = 0;
        describe_finished_frame();
        if (++described_ == settings_.frames)
            log(settings_.every ? printf_string("%u frame%s described; from here one summary line every %u frames",
                                                described_, described_ == 1 ? "" : "s", settings_.every)
                                : printf_string("%u frame%s described; no summaries (ac_probe_every=0)", described_,
                                                described_ == 1 ? "" : "s"));
    } else {
        Writes w;
        if (camera_)
            if (auto it = writes_.find(camera_); it != writes_.end())
                w = it->second;
        log(printf_string("summary frame %llu: %zu eye scene pass group%s, draws eye A %u eye B %u, %u passes %u draws, "
                          "cbCamera writes %u (Map %u, UpdateSubresource %u)%s, VS slot 13 binds so far %llu",
                          static_cast<unsigned long long>(current_), eyes.size(), eyes.size() == 1 ? "" : "s",
                          eyes.size() > 0 ? eyes[0].total() : 0, eyes.size() > 1 ? eyes[1].total() : 0,
                          outline_.pass_count(), outline_.draw_count(), w.map + w.update, w.map, w.update,
                          camera_ ? "" : " (no cbCamera recognised)", static_cast<unsigned long long>(slot13Binds_)));
    }
    if (described_ >= settings_.frames && !settings_.every && copiesLogged_ == copies_.size())
        done_.store(true);
}

void Probe::describe_finished_frame() {
    const unsigned long long f = current_;
    std::vector<Eye>& eyes = outline_.eyes();
    for (size_t e = 0; e < eyes.size() && e < 2; ++e)
        eyes[e].vertexShaders = static_cast<uint32_t>(shaders_[e].size());
    log(printf_string("frame %llu described (%u of %u): %u passes, %u draws, %zu eye scene pass group%s, offered %ux%u", f,
                      described_ + 1, settings_.frames, outline_.pass_count(), outline_.draw_count(), eyes.size(),
                      eyes.size() == 1 ? "" : "s", offeredW_.load(), offeredH_.load()));
    for (const Pass& p : outline_.passes())
        log(describe_pass(f, p));
    if (outline_.passes_cut())
        log(printf_string("frame %llu: the pass list above stops at %u passes", f, FrameOutline::kMaxKept));
    for (size_t i = 0; i < eyes.size(); ++i) {
        const Eye& e = eyes[i];
        const char* name = eye_name(static_cast<int>(i));
        log(printf_string("frame %llu eye %s: %s; %u scene pass%s from pass %u into %s (resource %p); %u draws (indexed %u, "
                          "plain %u, instanced %u, indirect %u, auto %u); its target resolved: %s",
                          f, name, e.how.c_str(), e.scenePasses, e.scenePasses == 1 ? "" : "es", e.firstPass,
                          describe_target(e.scene).c_str(), e.sceneTarget, e.total(), e.draws[kIndexed], e.draws[kPlain],
                          e.draws[kInstanced], e.draws[kIndirect], e.draws[kAuto], e.resolved ? "yes" : "no"));
        log(printf_string("frame %llu eye %s for multi-view: geometry-shader draws %u, stream-out draws %u, instanced "
                          "draws %u (largest instance count %u), indirect draws %u, DrawAuto draws %u, draws with VS "
                          "slot 13 bound %u, distinct vertex shaders %u",
                          f, name, e.gsDraws, e.soDraws, e.instancedDraws, e.maxInstances, e.indirectDraws, e.autoDraws,
                          e.slot13Draws, e.vertexShaders));
        if (e.hasFinal)
            log(printf_string("frame %llu eye %s ended in pass %u: %s (resource %p), after %u post pass%s at the offered "
                              "size",
                              f, name, e.finalPass, describe_target(e.final).c_str(), e.final.resource, e.postPasses,
                              e.postPasses == 1 ? "" : "es"));
        else
            log(printf_string("frame %llu eye %s: no non-MSAA pass at the offered size after it (no final target seen)", f,
                              name));
    }
    if (eyes.size() >= 2 && eyes[0].hasFinal && eyes[1].hasFinal)
        log(printf_string("frame %llu: the eyes' final targets are %s", f,
                          eyes[0].final.resource == eyes[1].final.resource ? "the same texture" : "two textures"));
    for (const std::string& note : outline_.notes())
        log(printf_string("frame %llu: %s", f, note.c_str()));
    Writes w;
    if (camera_)
        if (auto it = writes_.find(camera_); it != writes_.end())
            w = it->second;
    log(camera_ ? printf_string("frame %llu: cbCamera (%p) written %u time%s (Map/Unmap %u, UpdateSubresource %u)", f,
                                camera_, w.map + w.update, w.map + w.update == 1 ? "" : "s", w.map, w.update)
                : printf_string("frame %llu: no cbCamera recognised (no 320-byte constant buffer at VS slot 0 at an eye's "
                                "first draw)",
                                f));
}

Target Probe::describe_view(void* view, bool depth) {
    if (auto it = views_.find(view); it != views_.end())
        return it->second;
    Target t;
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
        t.resource = resource;  // compared only: the view keeps it alive while bound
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
    views_[view] = t;
    return t;
}

void Probe::on_targets(void* context, uint32_t count, void* const* rtvs, void* dsv) {
    tick(context);
    if (mode_ == Mode::Idle)
        return;
    TargetKey key;
    key.count = std::min(count, TargetKey::kMax);
    uint32_t bound = 0;
    for (uint32_t i = 0; i < key.count; ++i) {
        key.rtv[i] = rtvs ? rtvs[i] : nullptr;
        bound += key.rtv[i] != nullptr;
    }
    key.dsv = dsv;
    const bool hasColor = key.count && key.rtv[0];
    const Target color = hasColor ? describe_view(const_cast<void*>(key.rtv[0]), false) : Target();
    const Target depth = dsv ? describe_view(dsv, true) : Target();
    outline_.targets(key, hasColor, bound, color, dsv != nullptr, depth);
}

void Probe::on_draw(void* context, const SqvfrDrawCall* call) {
    tick(context);
    if (mode_ == Mode::Idle || !call)
        return;
    bool opened = false;
    Pass* pass = outline_.draw(draw_kind(call->entry), call->instances, opened);
    if (!pass)
        return;
    auto* c = static_cast<ID3D11DeviceContext*>(context);
    if (mode_ == Mode::Describe && opened) {
        UINT n = 1;
        D3D11_VIEWPORT v = {};
        c->RSGetViewports(&n, &v);
        if (n >= 1)
            pass->viewport = {true, v.TopLeftX, v.TopLeftY, v.Width, v.Height};
    }
    if (pass->eye < 0)
        return;
    Eye& eye = outline_.eyes()[static_cast<size_t>(pass->eye)];
    if (vsSlot13_)
        ++eye.slot13Draws;
    if (mode_ == Mode::Describe) {
        eye_pass_draw(c, *pass, eye, opened);
    } else if (pass->eye <= 1 && !cameraTaken_[pass->eye]) {  // a summary frame: which buffer, to count its writes
        cameraTaken_[pass->eye] = true;
        capture_camera(c, pass->eye, false);
    }
}

// An eye scene pass's draw in a described frame: what's bound that the observers don't say.
void Probe::eye_pass_draw(ID3D11DeviceContext* c, Pass& pass, Eye& eye, bool) {
    ID3D11GeometryShader* gs = nullptr;
    c->GSGetShader(&gs, nullptr, nullptr);
    if (gs) {
        ++eye.gsDraws;
        gs->Release();
    }
    ID3D11Buffer* so = nullptr;
    c->SOGetTargets(1, &so);
    if (so) {
        ++eye.soDraws;
        so->Release();
    }
    if (pass.eye > 1)
        return;
    ID3D11VertexShader* vs = nullptr;
    c->VSGetShader(&vs, nullptr, nullptr);
    if (vs) {
        shaders_[pass.eye].insert(vs);
        vs->Release();
    }
    if (!cameraTaken_[pass.eye]) {
        cameraTaken_[pass.eye] = true;
        capture_camera(c, pass.eye, true);
    }
}

// cbCamera by structure: a 320-byte constant buffer at VS slot 0 at an eye's first draw. Its bytes are never read from
// the game's mapped (write-combined) memory: in a described frame (`describe`), a GPU copy into a staging buffer of ours
// here, where the draw has just used it, read back a few frames later without waiting. In a summary frame only which
// buffer it is (its writes counted).
void Probe::capture_camera(ID3D11DeviceContext* c, int eye, bool describe) {
    ID3D11Buffer* cb = nullptr;
    c->VSGetConstantBuffers(0, 1, &cb);
    if (!describe) {
        if (cb) {
            D3D11_BUFFER_DESC d = {};
            cb->GetDesc(&d);
            if (d.ByteWidth == kCameraBytes && (d.BindFlags & D3D11_BIND_CONSTANT_BUFFER))
                camera_ = cb;
            cb->Release();
        }
        return;
    }
    if (!cb) {
        log(printf_string("frame %llu eye %s: nothing at VS constant-buffer slot 0 at its first draw (no cbCamera by "
                          "structure)",
                          static_cast<unsigned long long>(current_), eye_name(eye)));
        return;
    }
    D3D11_BUFFER_DESC d = {};
    cb->GetDesc(&d);
    if (d.ByteWidth != kCameraBytes || !(d.BindFlags & D3D11_BIND_CONSTANT_BUFFER)) {
        log(printf_string("frame %llu eye %s: VS slot 0 holds a %u-byte buffer (bind flags 0x%x), not cbCamera's %u bytes",
                          static_cast<unsigned long long>(current_), eye_name(eye), d.ByteWidth, d.BindFlags, kCameraBytes));
        cb->Release();
        return;
    }
    if (camera_ && camera_ != cb)
        log(printf_string("frame %llu eye %s: cbCamera is another buffer (%p) than before (%p)",
                          static_cast<unsigned long long>(current_), eye_name(eye), static_cast<void*>(cb), camera_));
    camera_ = cb;
    if (device_ && copies_.size() < 2u * ProbeSettings::kMaxFrames) {
        CameraCopy copy;
        D3D11_BUFFER_DESC s = {};
        s.ByteWidth = kCameraBytes;
        s.Usage = D3D11_USAGE_STAGING;
        s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(device_->CreateBuffer(&s, nullptr, &copy.staging)) && copy.staging) {
            c->CopyResource(copy.staging, cb);
            copy.frame = current_;
            copy.eye = eye;
            copy.buffer = cb;
            copies_.push_back(copy);
            lastCopyFrame_ = current_;
        }
    }
    cb->Release();
}

void Probe::try_read_copies(ID3D11DeviceContext* c) {
    bool waiting = false;
    for (CameraCopy& copy : copies_) {
        if (copy.read || !copy.staging || current_ < copy.frame + 2)
            continue;
        D3D11_MAPPED_SUBRESOURCE m = {};
        const HRESULT hr = c->Map(copy.staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == S_OK && m.pData) {
            std::memcpy(copy.bytes, m.pData, kCameraBytes);  // staging (cached) memory, ours
            c->Unmap(copy.staging, 0);
            copy.read = true;
            copy.zero = std::all_of(std::begin(copy.bytes), std::end(copy.bytes), [](uint8_t b) { return b == 0; });
            release(copy.staging);
        } else if (hr == DXGI_ERROR_WAS_STILL_DRAWING && current_ < copy.frame + kReadbackFrames) {
            waiting = true;
        } else {  // failed, or never came back: logged as such
            copy.read = true;
            copy.zero = true;
            release(copy.staging);
        }
    }
    for (const CameraCopy& copy : copies_)
        waiting |= !copy.read;
    if (!waiting)
        log_cameras();
}

void Probe::log_cameras() {
    for (size_t i = copiesLogged_; i < copies_.size(); ++i) {
        const CameraCopy& copy = copies_[i];
        const unsigned long long f = copy.frame;
        if (copy.zero) {
            log(printf_string("frame %llu eye %s cbCamera (%p): the copy came back empty or failed (nothing to show)", f,
                              eye_name(copy.eye), copy.buffer));
            continue;
        }
        log(printf_string("frame %llu eye %s cbCamera (%p, %u bytes, a GPU copy at the eye's first draw): ", f,
                          eye_name(copy.eye), copy.buffer, kCameraBytes) +
            describe_camera(parse_camera(copy.bytes)));
        // Eye B after eye A in the same frame: the comparison.
        if (copy.eye == 1 && i > 0 && copies_[i - 1].frame == copy.frame && copies_[i - 1].eye == 0 && !copies_[i - 1].zero) {
            log(printf_string("frame %llu: cbCamera is %s buffer object for both eyes; ", f,
                              copies_[i - 1].buffer == copy.buffer ? "the same" : "NOT the same") +
                describe_projection_diff(parse_camera(copies_[i - 1].bytes), parse_camera(copy.bytes)));
        }
    }
    copiesLogged_ = copies_.size();
}

void Probe::on_unmap(void* context, void* resource) {
    tick(context);
    if (mode_ != Mode::Idle)
        ++writes_[resource].map;
}

void Probe::on_update(void* context, void* resource) {
    tick(context);
    if (mode_ != Mode::Idle)
        ++writes_[resource].update;
}

void Probe::on_resolve(void* context, void* source) {
    tick(context);
    if (mode_ != Mode::Idle)
        outline_.resolve(source);
}

// VS constant-buffer slot 13 (the SDK's multi-view remap slot, mod_multi_view.hpp): whether the game ever uses it. Every
// frame, so "ever" holds; one line the first time.
void Probe::on_bind(void* context, int32_t entry, uint32_t start, uint32_t count, void* const* items) {
    tick(context);
    if (entry == SQVFR_D3D11_CLEAR_STATE) {
        vsSlot13_ = nullptr;
        return;
    }
    if (entry != SQVFR_D3D11_VS_SET_CONSTANT_BUFFERS && entry != SQVFR_D3D11_VS_SET_CONSTANT_BUFFERS1)
        return;
    constexpr uint32_t slot = sqvfr::kMultiViewRemapSlot;
    if (start > slot || count == 0 || slot - start >= count)
        return;
    vsSlot13_ = items ? items[slot - start] : nullptr;
    if (!vsSlot13_)
        return;
    ++slot13Binds_;
    if (!slot13Said_) {
        slot13Said_ = true;
        log(printf_string("frame %llu: the game binds a buffer (%p) at VS constant-buffer slot 13, the SDK's multi-view "
                          "remap slot",
                          static_cast<unsigned long long>(current_), vsSlot13_));
    }
}

}  // namespace acmod
