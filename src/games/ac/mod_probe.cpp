// Assetto Corsa's mod: the log-only D3D11 probe (mod_probe.h). Built with the SDK alone: the game's D3D11 calls come
// through the core's hooks (SqvfrHost::d3d11_hooks_install) to the observers below; what the observers don't hand over
// (the shaders bound, the stream-out targets, the constant buffers bound, the viewport) the probe asks the context
// itself, with D3D11's own Get calls, inside an observer (where its calls go straight to D3D11) and only in the frames it
// describes (and, for the eye starts' VS slots, in the summary frames).
#include "mod_probe.h"

#include <d3d11.h>

#include "mod_cut.h"
#include "mod_multi_view.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace acmod {

namespace {

// A frame without any eye this many times (frames with draws): one line, then only every ac_probe_every-th frame looks
// again.
constexpr uint32_t kQuietAfter = 1800;
constexpr size_t kViewCacheMax = 4096;
// A camera copy not back this many frames after it was made: logged as lost.
constexpr uint64_t kReadbackFrames = 300;
constexpr size_t kMaxCopies = 4u * ProbeSettings::kMaxFrames;

template <class T> void release(T*& p) {
    if (p)
        p->Release();
    p = nullptr;
}

// Constant-buffer slots 0-13 by size, "0:320 1:- ... 13:64".
std::string slot_sizes(const uint32_t* sizes, int n) {
    std::string s;
    for (int i = 0; i < n; ++i)
        s += sizes[i] ? printf_string("%s%d:%u", s.empty() ? "" : " ", i, sizes[i])
                      : printf_string("%s%d:-", s.empty() ? "" : " ", i);
    return s;
}

}  // namespace

// ---- Outside the render thread ----

void Probe::log(const std::string& line) const {
    if (host_ && host_->log)
        host_->log(SQVFR_LOG_INFO, ("ac probe: " + line).c_str());
}

void Probe::configure(const ProbeSettings& settings) {
    settings_ = settings;
    if (!atConfigured_) {  // the launch's list, once: scene frames are counted across sessions
        atConfigured_ = true;
        atPending_ = settings.at;
    }
}

void Probe::offered(uint32_t width, uint32_t height) {
    const uint32_t oldW = offeredW_.exchange(width), oldH = offeredH_.exchange(height);
    if (settings_.on && (oldW != width || oldH != height))
        log(printf_string("the runtime offered %ux%u per eye: the eye rules' size", width, height));
}

bool Probe::attach(ID3D11Device* device, ID3D11DeviceContext* context) {
    ++sessions_;
    if (!settings_.on && atPending_.empty())
        return false;
    if (done_.load()) {
        log(printf_string("session %u: nothing left to observe (the probe has finished)", sessions_));
        return false;
    }
    device_ = device;
    device_->AddRef();
    context_ = context;
    context_->AddRef();
    attached_ = true;
    // The render thread's state, fresh (no observer runs until the hooks go in).
    current_ = UINT64_MAX;
    mode_ = Mode::Idle;
    framesWithoutEye_ = 0;
    views_.clear();
    writes_.clear();
    starts_.clear();
    vsSlot13_ = nullptr;
    camera_ = nullptr;
    summaryTime_ = {};
    const uint32_t left = settings_.on ? settings_.frames - std::min(described_, settings_.frames) : 0;
    std::string at;
    for (uint64_t n : atPending_)
        at += printf_string("%s%llu", at.empty() ? "" : ",", static_cast<unsigned long long>(n));
    log(printf_string("session %u: observing the game's immediate context (offered %ux%u; %s; ac_probe_at: scene frame%s %s "
                      "to describe, %llu scene frames so far)",
                      sessions_, offeredW_.load(), offeredH_.load(),
                      settings_.on ? printf_string("ac_probe on: %u first frame%s to describe, then a summary every %u "
                                                   "frames",
                                                   left, left == 1 ? "" : "s", settings_.every)
                                         .c_str()
                                   : "ac_probe off",
                      atPending_.size() == 1 ? "" : "s", at.empty() ? "none" : at.c_str(),
                      static_cast<unsigned long long>(sceneFrames_)));
    return true;
}

// After the hooks are out (the observers waited out): the render thread's state let go.
void Probe::detach() {
    if (!attached_)
        return;
    attached_ = false;
    release_copies(true);
    release(context_);
    release(device_);
    log(printf_string("session %u ended: hooks removed", sessions_));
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
    frameEyes_.clear();
}

void Probe::frame_end() { frame_.fetch_add(1, std::memory_order_acq_rel); }

void Probe::fault(const char* where) {
    done_.store(true);
    mode_ = Mode::Idle;
    if (!faultSaid_) {
        faultSaid_ = true;
        log(printf_string("an exception in the %s observer: the probe stops", where));
    }
}

// ---- The render thread ----

bool Probe::copies_pending() const {
    for (const CameraCopy& c : copies_)
        if (!c.read)
            return true;
    for (const FrameEyes& f : frameEyes_)
        if (!f.logged)
            return true;
    return false;
}

void Probe::tick(void* context) {
    const uint64_t frame = frame_.load(std::memory_order_acquire);
    if (frame == current_)
        return;
    if (current_ != UINT64_MAX)
        finish_frame();
    begin_frame(frame);
    if (copies_pending())
        try_read_copies(static_cast<ID3D11DeviceContext*>(context));
}

void Probe::begin_frame(uint64_t frame) {
    current_ = frame;
    mode_ = Mode::Idle;
    eyeClearThisFrame_ = false;
    if (done_.load(std::memory_order_relaxed))
        return;
    const bool nth = settings_.every && frame % settings_.every == 0;
    sampleToo_ = false;
    if (!atPending_.empty() && sceneFrames_ + 1 >= atPending_.front()) {
        mode_ = Mode::DescribeAt;  // (kept until a frame with eyes is described; ac_probe's summary too when it's due)
        sampleToo_ = settings_.on && described_ >= settings_.frames && nth;
    }
    else if (settings_.on && described_ < settings_.frames && (!quiet_ || nth))
        mode_ = Mode::Describe;
    else if (settings_.on && described_ >= settings_.frames && nth)
        mode_ = Mode::Sample;
    if (mode_ == Mode::Idle)
        return;
    outline_.begin(offeredW_.load(std::memory_order_relaxed), offeredH_.load(std::memory_order_relaxed));
    writes_.clear();
    starts_.clear();
    startTaken_ = UINT32_MAX;
    if (views_.size() > kViewCacheMax)
        views_.clear();
}

void Probe::finish_frame() {
    const Mode mode = mode_;
    mode_ = Mode::Idle;
    if (eyeClearThisFrame_)
        ++sceneFrames_;
    eyeClearThisFrame_ = false;
    if (mode == Mode::Idle) {
        if (!settings_.on && atPending_.empty() && !copies_pending())
            done_.store(true);
        return;
    }
    outline_.finish();
    if (mode == Mode::DescribeAt) {
        if (sampleToo_)
            summarize_finished_frame();
        if (!outline_.eyes().empty()) {
            describe_finished_frame(true);
            while (!atPending_.empty() && atPending_.front() <= sceneFrames_)
                atPending_.erase(atPending_.begin());
        }
        return;
    }
    if (mode == Mode::Sample) {
        summarize_finished_frame();
    } else if (outline_.draw_count() != 0) {
        if (outline_.eyes().empty()) {
            if (!quiet_ && ++framesWithoutEye_ >= kQuietAfter) {
                quiet_ = true;
                const std::string best =
                    outline_.has_best_miss()
                        ? ", the largest MSAA pass with depth this frame: " + describe_target(outline_.best_miss())
                        : std::string(", no MSAA pass with depth this frame");
                if (!noEyeSaid_)
                    log(printf_string("no eye pass recognised in %u frames (a scene group: MSAA colour and depth at the "
                                      "offered %ux%u%s); looking again every %u frames",
                                      kQuietAfter, offeredW_.load(), offeredH_.load(), best.c_str(), settings_.every));
                noEyeSaid_ = true;
                if (!settings_.every)
                    done_.store(true);
            }
        } else {
            if (quiet_)
                log(printf_string("an eye recognised at frame %llu after all: describing from here",
                                  static_cast<unsigned long long>(current_)));
            quiet_ = false;
            framesWithoutEye_ = 0;
            describe_finished_frame(false);
            if (++described_ == settings_.frames) {
                uint16_t vsNever = 0, psNever = 0;
                for (int i = 0; i < kSlots; ++i) {
                    vsNever = static_cast<uint16_t>(vsNever | (vsEver_ & (1u << i) ? 0u : 1u << i));
                    psNever = static_cast<uint16_t>(psNever | (psEver_ & (1u << i) ? 0u : 1u << i));
                }
                log(printf_string("over the %u described frames' eye scene draws: VS constant-buffer slots never bound "
                                  "(0-13): %s; PS: %s",
                                  described_, slot_list(vsNever).c_str(), slot_list(psNever).c_str()));
                log(settings_.every ? printf_string("%u frame%s described; from here one summary line every %u frames",
                                                    described_, described_ == 1 ? "" : "s", settings_.every)
                                    : printf_string("%u frame%s described; no summaries (ac_probe_every=0)", described_,
                                                    described_ == 1 ? "" : "s"));
                summaryFrame_ = current_;
                summaryTime_ = std::chrono::steady_clock::now();
            }
        }
    }
    if (described_ >= settings_.frames && !settings_.every && atPending_.empty() && !copies_pending())
        done_.store(true);
}

void Probe::summarize_finished_frame() {
    const std::vector<Eye>& eyes = outline_.eyes();
    Writes w;
    if (camera_)
        if (auto it = writes_.find(camera_); it != writes_.end())
            w = it->second;
    std::string perEye;
    for (size_t i = 0; i < eyes.size(); ++i)
        perEye += printf_string("%s%s %u (%u group%s)", i ? ", " : "", eye_name(static_cast<int>(i)), eyes[i].total(),
                                eyes[i].sceneGroups, eyes[i].sceneGroups == 1 ? "" : "s");
    const auto now = std::chrono::steady_clock::now();
    std::string rate = "frame rate from the next summary";
    if (summaryTime_ != std::chrono::steady_clock::time_point{} && current_ > summaryFrame_) {
        const double seconds = std::chrono::duration<double>(now - summaryTime_).count();
        if (seconds > 0)
            rate = printf_string("%.1f fps over the last %llu frames (%.1f s)", (current_ - summaryFrame_) / seconds,
                                 static_cast<unsigned long long>(current_ - summaryFrame_), seconds);
    }
    summaryTime_ = now;
    summaryFrame_ = current_;
    log(printf_string("summary frame %llu: %zu eye%s by the %s, scene draws %s; %u passes %u draws; cbCamera writes %u "
                      "(Map %u, UpdateSubresource %u)%s; VS slot 13 binds so far %llu; %s",
                      static_cast<unsigned long long>(current_), eyes.size(), eyes.size() == 1 ? "" : "s",
                      rule_name(outline_.rule()), perEye.empty() ? "none" : perEye.c_str(), outline_.pass_count(),
                      outline_.draw_count(), w.map + w.update, w.map, w.update, camera_ ? "" : " (no cbCamera recognised)",
                      static_cast<unsigned long long>(slot13Binds_), rate.c_str()));
}

void Probe::describe_finished_frame(bool at) {
    const unsigned long long f = current_;
    const std::vector<Eye>& eyes = outline_.eyes();
    log(printf_string("frame %llu described (%s): %u passes, %u draws, %zu eye%s by the %s (%s), offered %ux%u%s", f,
                      at ? printf_string("scene frame %llu, ac_probe_at", static_cast<unsigned long long>(sceneFrames_)).c_str()
                         : printf_string("%u of %u", described_ + 1, settings_.frames).c_str(),
                      outline_.pass_count(), outline_.draw_count(), eyes.size(), eyes.size() == 1 ? "" : "s",
                      rule_name(outline_.rule()), outline_.rule_counts().c_str(), offeredW_.load(), offeredH_.load(),
                      at ? "; each pass: what its pixel shader reads at the eye's size, then the cut's decision ([scene eye "
                           "N group k], [side eye N after group k], [post eye N], [no eye]; [cut x,y wxh] or [kept])"
                         : ""));
    // The outline: the passes, with the eye-size MSAA clears between them where they came.
    const std::vector<Clear>& clears = outline_.clears();
    size_t c = 0;
    for (const Pass& p : outline_.passes()) {
        for (; c < clears.size() && clears[c].beforePass <= p.index; ++c)
            log(describe_clear(f, clears[c]));
        log(describe_pass(f, p));
    }
    for (; c < clears.size(); ++c)
        log(describe_clear(f, clears[c]));
    for (size_t i = 0; i < eyes.size(); ++i) {
        const Eye& e = eyes[i];
        const char* name = eye_name(static_cast<int>(i));
        log(printf_string("frame %llu eye %s: %s; %u scene group%s from pass %u into %s (resource %p), %u scene draws "
                          "(indexed %u, plain %u, instanced %u, indirect %u, auto %u); %u side pass%s between its groups, "
                          "%u at the eye's size%s%s",
                          f, name, e.how.c_str(), e.sceneGroups, e.sceneGroups == 1 ? "" : "s", e.firstPass,
                          describe_target(e.scene).c_str(), e.scene.resource, e.total(), e.draws[kIndexed],
                          e.draws[kPlain], e.draws[kInstanced], e.draws[kIndirect], e.draws[kAuto], e.sidePasses,
                          e.sidePasses == 1 ? "" : "es", e.sideEyeSizeCount, e.sideEyeSize.empty() ? "" : ": ",
                          e.sideEyeSize.c_str()));
        log(e.hasFinal ? printf_string("frame %llu eye %s ended in %s (resource %p): last drawn at pass %u, %u pass%s drew "
                                       "into it",
                                       f, name, describe_target(e.final).c_str(), e.final.resource, e.finalPass,
                                       e.finalPasses, e.finalPasses == 1 ? "" : "es")
                       : printf_string("frame %llu eye %s: no eye-size 8-bit pass after its scene (no final target seen)",
                                       f, name));
        log(printf_string("frame %llu eye %s for multi-view: geometry-shader draws %u, stream-out draws %u, instanced "
                          "draws %u (largest instance count %u), indirect draws %u, DrawAuto draws %u, draws with VS slot "
                          "13 bound %u, distinct vertex shaders %u; constant-buffer slots bound at its scene draws: VS %s, "
                          "PS %s",
                          f, name, e.gsDraws, e.soDraws, e.instancedDraws, e.maxInstances, e.indirectDraws, e.autoDraws,
                          e.slot13Draws, e.vertexShaders, slot_list(e.vsSlots).c_str(), slot_list(e.psSlots).c_str()));
        vsEver_ = static_cast<uint16_t>(vsEver_ | e.vsSlots);
        psEver_ = static_cast<uint16_t>(psEver_ | e.psSlots);
        const auto s = std::find_if(starts_.begin(), starts_.end(), [&](const EyeStart& x) { return x.pass == e.firstPass; });
        if (s == starts_.end()) {
            log(printf_string("frame %llu eye %s: its first scene draw wasn't looked at (no slots to show)", f, name));
            continue;
        }
        Writes w13;
        if (s->slot13)
            if (auto it = writes_.find(s->slot13); it != writes_.end())
                w13 = it->second;
        log(printf_string("frame %llu eye %s at its first scene draw: VS constant buffers %s; PS %s", f, name,
                          slot_sizes(s->vsSizes, kSlots).c_str(), slot_sizes(s->psSizes, kSlots).c_str()) +
            (s->slot13 ? printf_string("; VS slot 13: %p, %u bytes, written %u time%s this frame (Map/Unmap %u, "
                                       "UpdateSubresource %u)",
                                       s->slot13, s->vsSizes[13], w13.map + w13.update,
                                       w13.map + w13.update == 1 ? "" : "s", w13.map, w13.update)
                       : std::string("; nothing at VS slot 13")));
    }
    if (eyes.size() >= 2 && eyes[0].hasFinal && eyes[1].hasFinal)
        log(printf_string("frame %llu: the eyes' final targets are %s", f,
                          eyes[0].final.resource == eyes[1].final.resource ? "the same texture" : "two textures"));
    if (outline_.resolves())
        log(printf_string("frame %llu: %u ResolveSubresource call%s from the scene target", f, outline_.resolves(),
                          outline_.resolves() == 1 ? "" : "s"));
    for (const std::string& note : outline_.notes())
        log(printf_string("frame %llu: %s", f, note.c_str()));
    Writes w;
    if (camera_)
        if (auto it = writes_.find(camera_); it != writes_.end())
            w = it->second;
    log(camera_ ? printf_string("frame %llu: cbCamera (%p) written %u time%s (Map/Unmap %u, UpdateSubresource %u)", f,
                                camera_, w.map + w.update, w.map + w.update == 1 ? "" : "s", w.map, w.update)
                : printf_string("frame %llu: no cbCamera recognised (no 320-byte constant buffer at VS slot 0 at an eye's "
                                "first scene draw)",
                                f));
    if (at)
        log(printf_string("frame %llu: ", f) + (cut_ ? cut_->frame_note(current_) : std::string("no cut this session")));
    if (eyes.size() >= 2) {
        FrameEyes fe;
        fe.frame = current_;
        fe.pass[0] = eyes[0].firstPass;
        fe.pass[1] = eyes[1].firstPass;
        frameEyes_.push_back(fe);
    }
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

void Probe::on_clear(void* context, void* view, bool depth) {
    tick(context);
    if (!view || done_.load(std::memory_order_relaxed))
        return;
    if (mode_ == Mode::Idle && !(depth && !atPending_.empty()))
        return;
    const Target t = describe_view(view, depth);
    if (depth && t.samples > 1 && is_eye_size(t, offeredW_.load(std::memory_order_relaxed),
                                                 offeredH_.load(std::memory_order_relaxed)))
        eyeClearThisFrame_ = true;
    if (mode_ != Mode::Idle)
        outline_.clear(depth, t);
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
    const bool describe = mode_ == Mode::Describe || mode_ == Mode::DescribeAt;
    if (describe && opened) {
        UINT n = 1;
        D3D11_VIEWPORT v = {};
        c->RSGetViewports(&n, &v);
        if (n >= 1)
            pass->viewport = {true, v.TopLeftX, v.TopLeftY, v.Width, v.Height};
        if (mode_ == Mode::DescribeAt) {
            pass_reads(c, *pass);
            pass->note = cut_ ? cut_->pass_note() : std::string("[no cut]");
        }
    }
    if (!pass->scene)
        return;
    if (vsSlot13_)
        ++pass->slot13Draws;
    if (pass->eyeStart && startTaken_ != pass->index) {
        startTaken_ = pass->index;
        eye_start(c, *pass, describe);
    }
    if (describe)
        scene_draw(c, *pass);
}

// The eye-size textures the pass's pixel shader has bound at its first draw (slots 0-15), "t0 R16G16B16A16_FLOAT x4":
// whether the post's first pass and the mid-scene full-size passes read the MSAA scene colour or depth.
void Probe::pass_reads(ID3D11DeviceContext* c, Pass& pass) {
    const uint32_t W = offeredW_.load(std::memory_order_relaxed), H = offeredH_.load(std::memory_order_relaxed);
    ID3D11ShaderResourceView* srvs[16] = {};
    c->PSGetShaderResources(0, 16, srvs);
    uint32_t others = 0;
    for (int i = 0; i < 16; ++i) {
        if (!srvs[i])
            continue;
        D3D11_SHADER_RESOURCE_VIEW_DESC d = {};
        srvs[i]->GetDesc(&d);
        ID3D11Resource* resource = nullptr;
        srvs[i]->GetResource(&resource);
        ID3D11Texture2D* texture = nullptr;
        bool eyeSize = false;
        uint32_t samples = 0;
        if (resource && SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture))) &&
            texture) {
            D3D11_TEXTURE2D_DESC td = {};
            texture->GetDesc(&td);
            eyeSize = td.Width == W && td.Height == H;
            samples = td.SampleDesc.Count;
            texture->Release();
        }
        if (resource)
            resource->Release();
        srvs[i]->Release();
        if (!eyeSize) {
            ++others;
            continue;
        }
        if (pass.reads.size() < 300)
            pass.reads += printf_string("%st%d %s x%u", pass.reads.empty() ? "" : " ", i, format_name(d.Format).c_str(),
                                        samples);
    }
    if (others)
        pass.reads += printf_string("%s(+%u of other sizes)", pass.reads.empty() ? "" : " ", others);
    if (pass.reads.empty())
        pass.reads = "nothing";
}

// A scene group's draw in a described frame: what's bound that the observers don't say.
void Probe::scene_draw(ID3D11DeviceContext* c, Pass& pass) {
    ID3D11GeometryShader* gs = nullptr;
    c->GSGetShader(&gs, nullptr, nullptr);
    if (gs) {
        ++pass.gsDraws;
        gs->Release();
    }
    ID3D11Buffer* so = nullptr;
    c->SOGetTargets(1, &so);
    if (so) {
        ++pass.soDraws;
        so->Release();
    }
    ID3D11VertexShader* vs = nullptr;
    c->VSGetShader(&vs, nullptr, nullptr);
    if (vs) {
        if (std::find(pass.vertexShaders.begin(), pass.vertexShaders.end(), vs) == pass.vertexShaders.end())
            pass.vertexShaders.push_back(vs);
        vs->Release();
    }
    ID3D11Buffer* buffers[kSlots] = {};
    c->VSGetConstantBuffers(0, kSlots, buffers);
    for (int i = 0; i < kSlots; ++i)
        if (buffers[i]) {
            pass.vsSlots = static_cast<uint16_t>(pass.vsSlots | (1u << i));
            buffers[i]->Release();
        }
    c->PSGetConstantBuffers(0, kSlots, buffers);
    for (int i = 0; i < kSlots; ++i)
        if (buffers[i]) {
            pass.psSlots = static_cast<uint16_t>(pass.psSlots | (1u << i));
            buffers[i]->Release();
        }
}

// The first draw of a scene group that starts an eye by either rule: its constant buffers and cbCamera, a 320-byte
// constant buffer at VS slot 0. cbCamera's bytes are never read from the game's mapped (write-combined) memory: in a
// described frame (`describe`), a GPU copy into a staging buffer of ours here, where the draw has just used it, read back
// a few frames later without waiting. In a summary frame only which buffer it is (its writes counted).
void Probe::eye_start(ID3D11DeviceContext* c, const Pass& pass, bool describe) {
    ID3D11Buffer* vs[kSlots] = {};
    c->VSGetConstantBuffers(0, kSlots, vs);
    EyeStart s;
    s.pass = pass.index;
    for (int i = 0; i < kSlots; ++i)
        if (vs[i]) {
            D3D11_BUFFER_DESC d = {};
            vs[i]->GetDesc(&d);
            s.vsSizes[i] = d.ByteWidth ? d.ByteWidth : 1;
        }
    s.slot13 = vs[sqvfr::kMultiViewRemapSlot];
    if (describe) {
        ID3D11Buffer* ps[kSlots] = {};
        c->PSGetConstantBuffers(0, kSlots, ps);
        for (int i = 0; i < kSlots; ++i)
            if (ps[i]) {
                D3D11_BUFFER_DESC d = {};
                ps[i]->GetDesc(&d);
                s.psSizes[i] = d.ByteWidth ? d.ByteWidth : 1;
                ps[i]->Release();
            }
    }
    ID3D11Buffer* cb = vs[0];
    D3D11_BUFFER_DESC d = {};
    if (cb)
        cb->GetDesc(&d);
    if (cb && d.ByteWidth == kCameraBytes && (d.BindFlags & D3D11_BIND_CONSTANT_BUFFER)) {
        if (describe && camera_ && camera_ != cb)
            log(printf_string("frame %llu pass %u: cbCamera is another buffer (%p) than before (%p)",
                              static_cast<unsigned long long>(current_), pass.index, static_cast<void*>(cb), camera_));
        camera_ = cb;
        if (describe && device_ && copies_.size() < kMaxCopies) {
            CameraCopy copy;
            D3D11_BUFFER_DESC sd = {};
            sd.ByteWidth = kCameraBytes;
            sd.Usage = D3D11_USAGE_STAGING;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (SUCCEEDED(device_->CreateBuffer(&sd, nullptr, &copy.staging)) && copy.staging) {
                c->CopyResource(copy.staging, cb);
                copy.frame = current_;
                copy.pass = pass.index;
                copy.buffer = cb;
                copies_.push_back(copy);
            }
        }
    } else if (describe) {
        log(printf_string("frame %llu pass %u: VS slot 0 at the eye's first scene draw holds %s, not cbCamera's %u-byte "
                          "constant buffer",
                          static_cast<unsigned long long>(current_), pass.index,
                          cb ? printf_string("a %u-byte buffer (bind flags 0x%x)", d.ByteWidth, d.BindFlags).c_str()
                             : "nothing",
                          kCameraBytes));
    }
    for (ID3D11Buffer*& b : vs)
        release(b);
    if (describe)
        starts_.push_back(s);
}

void Probe::try_read_copies(ID3D11DeviceContext* c) {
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
        } else if (hr != DXGI_ERROR_WAS_STILL_DRAWING || current_ >= copy.frame + kReadbackFrames) {
            copy.read = true;  // failed, or never came back: logged as such
            copy.zero = true;
            release(copy.staging);
        }
    }
    for (const CameraCopy& copy : copies_)
        if (!copy.read)
            return;
    log_cameras();
}

const Probe::CameraCopy* Probe::copy_for(uint64_t frame, uint32_t pass) const {
    for (const CameraCopy& c : copies_)
        if (c.frame == frame && c.pass == pass)
            return &c;
    return nullptr;
}

// Each described frame's two eyes: their cameras, then the comparison.
void Probe::log_cameras() {
    for (FrameEyes& fe : frameEyes_) {
        if (fe.logged)
            continue;
        fe.logged = true;
        const unsigned long long f = fe.frame;
        const CameraCopy* copy[2] = {copy_for(fe.frame, fe.pass[0]), copy_for(fe.frame, fe.pass[1])};
        for (int e = 0; e < 2; ++e) {
            if (!copy[e])
                log(printf_string("frame %llu eye %s: no cbCamera copy (its first scene group, pass %u)", f, eye_name(e),
                                  fe.pass[e]));
            else if (copy[e]->zero)
                log(printf_string("frame %llu eye %s cbCamera (%p): the copy came back empty or failed", f, eye_name(e),
                                  copy[e]->buffer));
            else
                log(printf_string("frame %llu eye %s cbCamera (%p, %u bytes, a GPU copy at its first scene draw, pass "
                                  "%u): ",
                                  f, eye_name(e), copy[e]->buffer, kCameraBytes, copy[e]->pass) +
                    describe_camera(parse_camera(copy[e]->bytes)));
        }
        if (copy[0] && copy[1] && !copy[0]->zero && !copy[1]->zero)
            log(printf_string("frame %llu: cbCamera is %s buffer object for both eyes; ", f,
                              copy[0]->buffer == copy[1]->buffer ? "the same" : "NOT the same") +
                describe_projection_diff(parse_camera(copy[0]->bytes), parse_camera(copy[1]->bytes)));
    }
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
