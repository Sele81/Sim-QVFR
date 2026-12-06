// Assetto Corsa's mod (sim-qvfr-ac.dll): the probe's pure parts, no Direct3D, so the tests run them on their own. The
// mod is built with the SDK alone (mod_api.h, mod.hpp): nothing here includes the core's own code.
//
//   - a frame's pass outline: each run of draws into the same colour and depth targets is one pass;
//   - the eye pass rule, by structure: a pass into an MSAA colour target with a depth target, the colour target the size
//     the runtime offered (SqvfrMod::views_offered), is an eye scene pass. The first in a frame opens eye A; passes into
//     that same target belong to it until a pass into a non-MSAA target of the offered size (the post chain) closes it;
//     the next candidate after that opens eye B. A resolve of the eye's target is noted, not taken as its end (a game
//     may resolve mid-scene). A third candidate is logged as ambiguous;
//   - cbCamera, the 320-byte constant buffer at VS slot 0 in the eye passes: its projection (@64), the off-axis term
//     (@72) and the screen size (@224), and whether two eyes' projections differ only in that term.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "mod_api.h"

namespace acmod {

// ---- Draws ----

enum DrawKind { kIndexed = 0, kPlain = 1, kInstanced = 2, kIndirect = 3, kAuto = 4, kDrawKinds = 5 };

// A draw's kind from its SQVFR_D3D11_* entry; -1 for an entry that isn't a draw.
inline int draw_kind(int32_t entry) {
    switch (entry) {
        case SQVFR_D3D11_DRAW_INDEXED: return kIndexed;
        case SQVFR_D3D11_DRAW: return kPlain;
        case SQVFR_D3D11_DRAW_INDEXED_INSTANCED:
        case SQVFR_D3D11_DRAW_INSTANCED: return kInstanced;
        case SQVFR_D3D11_DRAW_INDEXED_INSTANCED_INDIRECT:
        case SQVFR_D3D11_DRAW_INSTANCED_INDIRECT: return kIndirect;
        case SQVFR_D3D11_DRAW_AUTO: return kAuto;
        default: return -1;
    }
}

// ---- Targets and passes ----

// A bound colour or depth target as the probe saw it (`resource` only compared, never used).
struct Target {
    const void* resource = nullptr;
    uint32_t width = 0, height = 0;
    uint32_t format = 0;   // DXGI_FORMAT of the view
    uint32_t samples = 0;  // 1 without MSAA; 0 unknown
};

// Which views were bound: a pass is a run of draws under one of these.
struct TargetKey {
    static constexpr uint32_t kMax = 8;
    const void* rtv[kMax] = {};
    uint32_t count = 0;
    const void* dsv = nullptr;
    bool operator==(const TargetKey& o) const {
        if (count != o.count || dsv != o.dsv)
            return false;
        for (uint32_t i = 0; i < count && i < kMax; ++i)
            if (rtv[i] != o.rtv[i])
                return false;
        return true;
    }
    bool operator!=(const TargetKey& o) const { return !(*this == o); }
};

struct Viewport {
    bool valid = false;
    float x = 0, y = 0, width = 0, height = 0;
};

struct Pass {
    uint32_t index = 0;
    uint32_t draws[kDrawKinds] = {};
    bool hasColor = false, hasDepth = false;
    uint32_t colorCount = 0;  // colour targets bound
    Target color;             // the first colour target
    Target depth;
    Viewport viewport;  // the first viewport at its first draw (filled by the D3D11 side)
    int eye = -1;       // 0 eye A, 1 eye B, 2 and up a further candidate; -1 not an eye scene pass
    uint32_t total() const {
        uint32_t n = 0;
        for (uint32_t d : draws)
            n += d;
        return n;
    }
};

// One eye as a frame showed it.
struct Eye {
    std::string how;                 // how it was recognised
    const void* sceneTarget = nullptr;
    Target scene;                    // its MSAA colour target
    uint32_t firstPass = 0, scenePasses = 0;
    uint32_t draws[kDrawKinds] = {};  // in its scene passes
    bool resolved = false;            // its target was resolved (ResolveSubresource) while open
    uint32_t postPasses = 0;          // passes into non-MSAA targets of the offered size after it
    bool hasFinal = false;            // the last of those: the target the eye ended in
    Target final;
    uint32_t finalPass = 0;
    // Filled by the D3D11 side in described frames (what multi-view needs to know later):
    uint32_t gsDraws = 0, soDraws = 0, instancedDraws = 0, maxInstances = 0, indirectDraws = 0, autoDraws = 0;
    uint32_t slot13Draws = 0;  // draws with something at VS constant-buffer slot 13
    uint32_t vertexShaders = 0;  // distinct vertex shaders in its scene passes
    uint32_t total() const {
        uint32_t n = 0;
        for (uint32_t d : draws)
            n += d;
        return n;
    }
};

// The eye pass rule's two tests.
inline bool is_eye_scene_pass(const Pass& p, uint32_t offeredWidth, uint32_t offeredHeight) {
    return p.hasColor && p.hasDepth && p.color.samples > 1 && offeredWidth && offeredHeight &&
           p.color.width == offeredWidth && p.color.height == offeredHeight;
}
inline bool is_eye_size_post_pass(const Pass& p, uint32_t offeredWidth, uint32_t offeredHeight) {
    return p.hasColor && p.color.samples <= 1 && offeredWidth && offeredHeight && p.color.width == offeredWidth &&
           p.color.height == offeredHeight;
}

inline std::string printf_string(const char* format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    const int n = std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    return n < 0 ? std::string() : std::string(buffer);
}

inline const char* eye_name(int eye) { return eye == 0 ? "A" : eye == 1 ? "B" : "extra"; }

// One frame's passes and eyes. targets() as the game binds, draw() for each draw, resolve() for each resolve, then
// finish(). `keepPasses` false keeps only the eyes (a summary frame: no pass list).
class FrameOutline {
public:
    static constexpr uint32_t kMaxKept = 1024;  // passes kept for the log in one frame

    void begin(uint32_t offeredWidth, uint32_t offeredHeight, bool keepPasses) {
        *this = FrameOutline();
        offeredW_ = offeredWidth;
        offeredH_ = offeredHeight;
        keep_ = keepPasses;
        if (keep_)
            passes_.reserve(256);
    }

    void targets(const TargetKey& key, bool hasColor, uint32_t colorCount, const Target& color, bool hasDepth,
                 const Target& depth) {
        pendingKey_ = key;
        pendingHasColor_ = hasColor;
        pendingColorCount_ = colorCount;
        pendingColor_ = color;
        pendingHasDepth_ = hasDepth;
        pendingDepth_ = depth;
        pendingSet_ = true;
    }

    // A draw of `kind` with `instances` (0 for an indirect draw). Returns the pass it went into; `opened` true when the
    // draw started that pass.
    Pass* draw(int kind, uint32_t instances, bool& opened) {
        opened = false;
        if (kind < 0 || kind >= kDrawKinds)
            return nullptr;
        if (!open_ || (pendingSet_ && pendingKey_ != currentKey_)) {
            open_pass();
            opened = true;
        }
        pendingSet_ = false;
        ++current_.draws[kind];
        if (current_.eye >= 0) {
            Eye& e = eyes_[static_cast<size_t>(current_.eye)];
            ++e.draws[kind];
            if (kind == kInstanced) {
                ++e.instancedDraws;
                e.maxInstances = std::max(e.maxInstances, instances);
            } else if (kind == kIndirect) {
                ++e.indirectDraws;
            } else if (kind == kAuto) {
                ++e.autoDraws;
            }
        }
        return &current_;
    }

    // A ResolveSubresource from `source`: noted on the open eye whose target it is.
    void resolve(const void* source) {
        if (eyeOpen_ && source && source == eyes_.back().sceneTarget && !eyes_.back().resolved) {
            eyes_.back().resolved = true;
            notes_.push_back(printf_string("eye %s's target resolved after pass %u", eye_name(static_cast<int>(eyes_.size()) - 1),
                                           open_ ? current_.index : 0));
        }
    }

    void finish() {
        close_pass();
        if (eyes_.size() == 1)
            notes_.push_back("only one eye scene pass in the frame (eye B not recognised)");
    }

    const std::vector<Pass>& passes() const { return passes_; }
    const std::vector<Eye>& eyes() const { return eyes_; }
    std::vector<Eye>& eyes() { return eyes_; }
    const std::vector<std::string>& notes() const { return notes_; }
    uint32_t pass_count() const { return passCount_; }
    uint32_t draw_count() const { return drawCount_; }
    bool passes_cut() const { return passCount_ > kMaxKept && keep_; }
    // The largest MSAA pass with depth that wasn't an eye (the offered size not matched): what to look at when no eye
    // pass is recognised.
    const Target& best_miss() const { return bestMiss_; }
    bool has_best_miss() const { return hasBestMiss_; }

private:
    void close_pass() {
        if (!open_)
            return;
        drawCount_ += current_.total();
        if (keep_ && passes_.size() < kMaxKept)
            passes_.push_back(current_);
        open_ = false;
    }

    void open_pass() {
        close_pass();
        current_ = Pass();
        current_.index = passCount_++;
        currentKey_ = pendingKey_;
        current_.hasColor = pendingHasColor_;
        current_.colorCount = pendingColorCount_;
        current_.color = pendingColor_;
        current_.hasDepth = pendingHasDepth_;
        current_.depth = pendingDepth_;
        open_ = true;
        classify();
    }

    void classify() {
        Pass& p = current_;
        if (is_eye_scene_pass(p, offeredW_, offeredH_)) {
            if (eyeOpen_ && p.color.resource == eyes_.back().sceneTarget) {  // the open eye goes on
                p.eye = static_cast<int>(eyes_.size()) - 1;
                ++eyes_.back().scenePasses;
                return;
            }
            Eye e;
            e.sceneTarget = p.color.resource;
            e.scene = p.color;
            e.firstPass = p.index;
            e.scenePasses = 1;
            const int index = static_cast<int>(eyes_.size());
            if (index == 0) {
                e.how = printf_string("first pass into an MSAA x%u colour target with depth at the offered %ux%u (pass %u)",
                                      p.color.samples, offeredW_, offeredH_, p.index);
            } else {
                const Eye& before = eyes_.back();
                if (eyeOpen_)
                    e.how = printf_string("pass %u: another MSAA target at the offered size while eye %s was still open "
                                          "(no post pass between: ambiguous)",
                                          p.index, eye_name(index - 1));
                else
                    e.how = printf_string("pass %u: MSAA x%u with depth at the offered size again, after eye %s's %u post "
                                          "pass%s%s (%s target)",
                                          p.index, p.color.samples, eye_name(index - 1), before.postPasses,
                                          before.postPasses == 1 ? "" : "es", before.resolved ? " and its resolve" : "",
                                          p.color.resource == before.sceneTarget ? "the same" : "another");
                if (index >= 2)
                    notes_.push_back(printf_string("a further eye scene candidate at pass %u (only two eyes expected: "
                                                   "ambiguous)",
                                                   p.index));
            }
            eyes_.push_back(e);
            eyeOpen_ = true;
            p.eye = index;
            return;
        }
        if (p.hasColor && p.hasDepth && p.color.samples > 1 &&
            (!hasBestMiss_ || uint64_t{p.color.width} * p.color.height > uint64_t{bestMiss_.width} * bestMiss_.height)) {
            bestMiss_ = p.color;
            hasBestMiss_ = true;
        }
        if (!eyes_.empty() && is_eye_size_post_pass(p, offeredW_, offeredH_)) {
            Eye& e = eyes_.back();
            eyeOpen_ = false;
            ++e.postPasses;
            e.hasFinal = true;
            e.final = p.color;
            e.finalPass = p.index;
        }
    }

    uint32_t offeredW_ = 0, offeredH_ = 0;
    bool keep_ = false;
    TargetKey pendingKey_, currentKey_;
    bool pendingSet_ = false, pendingHasColor_ = false, pendingHasDepth_ = false;
    uint32_t pendingColorCount_ = 0;
    Target pendingColor_, pendingDepth_;
    bool open_ = false;
    Pass current_;
    uint32_t passCount_ = 0, drawCount_ = 0;
    std::vector<Pass> passes_;
    std::vector<Eye> eyes_;
    bool eyeOpen_ = false;
    std::vector<std::string> notes_;
    Target bestMiss_;
    bool hasBestMiss_ = false;
};

// ---- Formats ----

inline std::string format_name(uint32_t format) {
    switch (format) {
        case 2: return "R32G32B32A32_FLOAT";
        case 9: return "R16G16B16A16_TYPELESS";
        case 10: return "R16G16B16A16_FLOAT";
        case 11: return "R16G16B16A16_UNORM";
        case 16: return "R32G32_FLOAT";
        case 19: return "R32G8X24_TYPELESS";
        case 20: return "D32_FLOAT_S8X24_UINT";
        case 23: return "R10G10B10A2_TYPELESS";
        case 24: return "R10G10B10A2_UNORM";
        case 26: return "R11G11B10_FLOAT";
        case 27: return "R8G8B8A8_TYPELESS";
        case 28: return "R8G8B8A8_UNORM";
        case 29: return "R8G8B8A8_UNORM_SRGB";
        case 34: return "R16G16_FLOAT";
        case 39: return "R32_TYPELESS";
        case 40: return "D32_FLOAT";
        case 41: return "R32_FLOAT";
        case 44: return "R24G8_TYPELESS";
        case 45: return "D24_UNORM_S8_UINT";
        case 49: return "R8G8_UNORM";
        case 54: return "R16_FLOAT";
        case 55: return "D16_UNORM";
        case 56: return "R16_UNORM";
        case 61: return "R8_UNORM";
        case 87: return "B8G8R8A8_UNORM";
        case 91: return "B8G8R8A8_UNORM_SRGB";
        default: return printf_string("format %u", format);
    }
}

inline std::string describe_target(const Target& t) {
    return printf_string("%ux%u %s x%u", t.width, t.height, format_name(t.format).c_str(), t.samples);
}

// One pass as one log line (without the "ac probe: " prefix).
inline std::string describe_pass(uint64_t frame, const Pass& p) {
    std::string colour = p.hasColor ? describe_target(p.color) : std::string("none");
    if (p.colorCount > 1)
        colour += printf_string(" (+%u more)", p.colorCount - 1);
    const std::string depth = p.hasDepth ? describe_target(p.depth) : std::string("none");
    const std::string viewport = p.viewport.valid ? printf_string("%.0f,%.0f %.0fx%.0f", p.viewport.x, p.viewport.y,
                                                                  p.viewport.width, p.viewport.height)
                                                  : std::string("?");
    std::string line = printf_string("frame %llu pass %u: %u draws (indexed %u, plain %u, instanced %u, indirect %u, "
                                     "auto %u), colour %s, depth %s, viewport %s",
                                     static_cast<unsigned long long>(frame), p.index, p.total(), p.draws[kIndexed],
                                     p.draws[kPlain], p.draws[kInstanced], p.draws[kIndirect], p.draws[kAuto],
                                     colour.c_str(), depth.c_str(), viewport.c_str());
    if (p.eye >= 0)
        line += printf_string(" [eye %s scene]", eye_name(p.eye));
    return line;
}

// ---- cbCamera ----

constexpr uint32_t kCameraBytes = 320;
constexpr uint32_t kProjectionOffset = 64;
constexpr uint32_t kOffAxisOffset = 72;
constexpr uint32_t kScreenOffset = 224;
constexpr uint32_t kOffAxisIndex = (kOffAxisOffset - kProjectionOffset) / 4;  // within the projection's 16 floats

struct Camera {
    float projection[16] = {};
    float offAxis = 0;
    float screen[4] = {};
};

// The fields of a 320-byte cbCamera blob.
inline Camera parse_camera(const uint8_t (&bytes)[kCameraBytes]) {
    Camera c;
    std::memcpy(c.projection, bytes + kProjectionOffset, sizeof(c.projection));
    std::memcpy(&c.offAxis, bytes + kOffAxisOffset, sizeof(c.offAxis));
    std::memcpy(c.screen, bytes + kScreenOffset, sizeof(c.screen));
    return c;
}

enum class ProjectionMatch { Same, OffAxisOnly, Other };

struct ProjectionDiff {
    ProjectionMatch match = ProjectionMatch::Same;
    uint32_t otherTerms = 0;  // terms besides the off-axis one that differ
    float maxOther = 0;       // their largest difference
};

// Two eyes' projections: the same, different only in the off-axis term (@72), or in other terms too. `tolerance`
// relative to each term's size (a float written twice by the same code is equal; a little room for a recomputed one).
inline ProjectionDiff compare_projections(const Camera& a, const Camera& b, float tolerance = 1e-6f) {
    ProjectionDiff d;
    bool offAxisDiffers = false;
    for (uint32_t i = 0; i < 16; ++i) {
        const float x = a.projection[i], y = b.projection[i];
        const float diff = std::fabs(x - y);
        const float allowed = tolerance * std::max(1.0f, std::max(std::fabs(x), std::fabs(y)));
        if (!(diff <= allowed)) {  // NaN counts as different
            if (i == kOffAxisIndex) {
                offAxisDiffers = true;
            } else {
                ++d.otherTerms;
                d.maxOther = std::max(d.maxOther, diff == diff ? diff : INFINITY);
            }
        }
    }
    d.match = d.otherTerms ? ProjectionMatch::Other : offAxisDiffers ? ProjectionMatch::OffAxisOnly : ProjectionMatch::Same;
    return d;
}

inline std::string describe_camera(const Camera& c) {
    std::string line = "projection";
    for (uint32_t i = 0; i < 16; ++i)
        line += printf_string(i % 4 == 0 ? " [%g" : i % 4 == 3 ? " %g]" : " %g", c.projection[i]);
    line += printf_string(", off-axis (+%u) %g, screen (+%u) %g %g %g %g", kOffAxisOffset, c.offAxis, kScreenOffset,
                          c.screen[0], c.screen[1], c.screen[2], c.screen[3]);
    return line;
}

inline std::string describe_projection_diff(const Camera& a, const Camera& b) {
    const ProjectionDiff d = compare_projections(a, b);
    switch (d.match) {
        case ProjectionMatch::Same: return "eyes A and B: the same projection (the off-axis term too)";
        case ProjectionMatch::OffAxisOnly:
            return printf_string("eyes A and B: projections differ only in the off-axis term (+%u): %g / %g",
                                 kOffAxisOffset, a.offAxis, b.offAxis);
        default:
            return printf_string("eyes A and B: projections differ in %u term%s besides the off-axis one (largest "
                                 "difference %g; off-axis %g / %g)",
                                 d.otherTerms, d.otherTerms == 1 ? "" : "s", d.maxOther, a.offAxis, b.offAxis);
    }
}

// ---- Settings ----

struct ProbeSettings {
    bool on = true;           // ac_probe
    uint32_t frames = 3;      // ac_probe_frames: scene frames described in full
    uint32_t every = 600;     // ac_probe_every: one summary line every N frames after them (0: none)
    static constexpr uint32_t kMaxFrames = 8;
    static constexpr uint32_t kMaxEvery = 1000000;
};

// The settings as given (each -1 when unset), clamped to what the probe does.
inline ProbeSettings probe_settings(int on, long long frames, long long every) {
    ProbeSettings s;
    if (on >= 0)
        s.on = on != 0;
    if (frames >= 0)
        s.frames = static_cast<uint32_t>(std::min<long long>(frames, ProbeSettings::kMaxFrames));
    if (every >= 0)
        s.every = static_cast<uint32_t>(std::min<long long>(every, ProbeSettings::kMaxEvery));
    return s;
}

}  // namespace acmod
