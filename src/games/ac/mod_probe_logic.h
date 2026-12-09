// Assetto Corsa's mod (sim-qvfr-ac.dll): the probe's pure parts, no Direct3D, so the tests run them on their own. The
// mod is built with the SDK alone (mod_api.h, mod.hpp): nothing here includes the core's own code.
//
//   - a frame's pass outline: each run of draws into the same colour and depth targets is one pass, and the clears of the
//     eye-size MSAA targets are entries of their own between the passes;
//   - a scene group: a pass into an MSAA colour target with an MSAA depth target, both at the size the runtime offered
//     (SqvfrMod::views_offered). A real eye leaves its scene and comes back to it (the live game: scene, a depth-only
//     pass, eye-size non-MSAA side passes and a downsample chain, back to the scene for ~28 draws, then the post chain
//     ending in eye-size 8-bit targets), so an eye is a span of the frame, not one pass. Two rules, both by structure:
//       clear rule (preferred): an eye starts at the first scene group after a clear of the eye-size MSAA depth target,
//         and runs until the next such clear (or the frame's end);
//       final rule (no clear needed): an eye starts at a scene group when no eye is open, and is closed by a pass into
//         an eye-size 8-bit non-MSAA target after its scene; the next scene group starts the next eye.
//     The clear rule decides when it saw clears and gives exactly two eyes; else the final rule when it gives two; else
//     the frame is ambiguous (logged as such, with both rules' counts);
//   - cbCamera, the 320-byte constant buffer at VS slot 0 in the eye passes: its view (@0), projection (@64), the
//     off-axis term (@72), the camera position (@192) and the screen size (@224); the two eyes' projections compared
//     and the distance between their positions.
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

// The whole formatted text, however long (a line past 1023 characters used to be cut there: 0.3.5's constants line).
inline std::string printf_string(const char* format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    va_list again;
    va_copy(again, args);
    const int n = std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    std::string out;
    if (n >= 0 && static_cast<size_t>(n) < sizeof(buffer)) {
        out.assign(buffer, static_cast<size_t>(n));
    } else if (n > 0) {
        out.resize(static_cast<size_t>(n) + 1);
        std::vsnprintf(out.data(), out.size(), format, again);
        out.resize(static_cast<size_t>(n));
    }
    va_end(again);
    return out;
}

// ---- Targets and passes ----

// A bound colour or depth target as the probe saw it (`resource` only compared, never used).
struct Target {
    const void* resource = nullptr;
    uint32_t width = 0, height = 0;
    uint32_t format = 0;   // DXGI_FORMAT of the view
    uint32_t samples = 0;  // 1 without MSAA; 0 unknown
};

// The 8-bit four-channel formats (DXGI R8G8B8A8_* and B8G8R8A8/X8_*): what a game's last post pass writes.
inline bool is_8bit_colour(uint32_t format) {
    return (format >= 27 && format <= 32) || (format >= 87 && format <= 88) || (format >= 90 && format <= 93);
}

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
    uint32_t maxInstances = 0;
    bool hasColor = false, hasDepth = false;
    uint32_t colorCount = 0;  // colour targets bound
    Target color;             // the first colour target
    Target depth;
    Viewport viewport;  // the first viewport at its first draw (filled by the D3D11 side)
    bool scene = false;      // a scene group (MSAA colour and depth at the offered size)
    bool eyeFinal = false;   // into an eye-size 8-bit non-MSAA target
    bool eyeStart = false;   // a scene group that starts an eye by either rule (its first draw: the camera)
    int eye = -1;            // the eye whose scene group it is, once the frame is decided
    // Filled by the D3D11 side in described frames (scene groups only):
    uint32_t gsDraws = 0, soDraws = 0, slot13Draws = 0;
    uint16_t vsSlots = 0, psSlots = 0;  // constant-buffer slots 0-13 bound at any of its draws
    std::vector<const void*> vertexShaders;  // distinct
    // Filled by the D3D11 side at its first draw in described frames (any pass): the eye-size textures its pixel shader
    // reads ("t0 R16G16B16A16_FLOAT x4"), and what the cut's tracker decided there (Cut::pass_note).
    std::string reads;
    std::string note;
    uint32_t total() const {
        uint32_t n = 0;
        for (uint32_t d : draws)
            n += d;
        return n;
    }
};

// A clear of an eye-size MSAA target (an outline entry before pass `beforePass`).
struct Clear {
    uint32_t beforePass = 0;
    bool depth = false;
    Target target;
};

// One eye as the frame showed it.
struct Eye {
    std::string how;               // how it was recognised
    uint32_t firstPass = 0;        // its first scene group
    uint32_t endPass = 0;          // one past its last pass
    Target scene;                  // its MSAA colour target
    uint32_t sceneGroups = 0;
    uint32_t draws[kDrawKinds] = {};  // in its scene groups
    uint32_t sidePasses = 0;          // passes between its first and last scene groups
    std::string sideEyeSize;          // those of them at the eye's size: "pass N FORMAT", comma separated
    uint32_t sideEyeSizeCount = 0;
    bool hasFinal = false;  // the last eye-size 8-bit pass in its span: the target it ended in
    Target final;
    uint32_t finalPass = 0, finalPasses = 0;  // and how many passes drew into that target
    uint32_t gsDraws = 0, soDraws = 0, instancedDraws = 0, maxInstances = 0, indirectDraws = 0, autoDraws = 0;
    uint32_t slot13Draws = 0;
    uint32_t vertexShaders = 0;
    uint16_t vsSlots = 0, psSlots = 0;
    uint32_t total() const {
        uint32_t n = 0;
        for (uint32_t d : draws)
            n += d;
        return n;
    }
};

inline bool is_eye_size(const Target& t, uint32_t w, uint32_t h) { return w && h && t.width == w && t.height == h; }

// A scene group: MSAA colour and MSAA depth at the offered size.
inline bool is_scene_group(const Pass& p, uint32_t offeredWidth, uint32_t offeredHeight) {
    return p.hasColor && p.hasDepth && p.color.samples > 1 && p.depth.samples > 1 &&
           is_eye_size(p.color, offeredWidth, offeredHeight);
}
inline bool is_eye_final_pass(const Pass& p, uint32_t offeredWidth, uint32_t offeredHeight) {
    return p.hasColor && p.color.samples <= 1 && is_8bit_colour(p.color.format) &&
           is_eye_size(p.color, offeredWidth, offeredHeight);
}

inline const char* eye_name(int eye) { return eye == 0 ? "A" : eye == 1 ? "B" : "extra"; }

enum class EyeRule { None, Clear, Final };
inline const char* rule_name(EyeRule r) {
    return r == EyeRule::Clear ? "clear rule" : r == EyeRule::Final ? "final rule" : "no rule";
}

// One frame's passes, clears and eyes. targets() as the game binds, draw() for each draw, clear() for each clear of a
// target, resolve() for each resolve, then finish(), which decides the eyes.
class FrameOutline {
public:
    static constexpr uint32_t kMaxKept = 2048;  // passes kept in one frame

    void begin(uint32_t offeredWidth, uint32_t offeredHeight) {
        *this = FrameOutline();
        offeredW_ = offeredWidth;
        offeredH_ = offeredHeight;
        passes_.reserve(320);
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

    // A clear of `t` (`depth`: a depth-stencil view). Only the eye-size MSAA ones are kept, and they end the pass.
    void clear(bool depth, const Target& t) {
        if (t.samples <= 1 || !is_eye_size(t, offeredW_, offeredH_))
            return;
        close_pass();
        Clear c;
        c.beforePass = passCount_;
        c.depth = depth;
        c.target = t;
        clears_.push_back(c);
        if (depth)
            clearPending_ = true;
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
        if (kind == kInstanced)
            current_.maxInstances = std::max(current_.maxInstances, instances);
        return &current_;
    }

    void resolve(const void* source) {
        if (source && source == lastSceneTarget_)
            ++resolves_;
    }

    void finish() {
        close_pass();
        if (passCount_ > kMaxKept)
            notes_.push_back(printf_string("only the first %u of %u passes kept: the eyes from those", kMaxKept, passCount_));
        std::vector<Eye> byClear, byFinal;
        bool orphan = false;
        segment_by_clear(byClear, orphan);
        segment_by_final(byFinal);
        const uint32_t depthClears = depth_clears();
        if (depthClears && byClear.size() == 2 && !orphan) {
            rule_ = EyeRule::Clear;
            eyes_ = byClear;
        } else if (byFinal.size() == 2) {
            rule_ = EyeRule::Final;
            eyes_ = byFinal;
        } else if (depthClears && !byClear.empty()) {
            rule_ = EyeRule::Clear;
            eyes_ = byClear;
        } else {
            rule_ = byFinal.empty() ? EyeRule::None : EyeRule::Final;
            eyes_ = byFinal;
        }
        ruleCounts_ = printf_string("clear rule %zu eye%s (%u eye-size MSAA depth clear%s%s), final rule %zu eye%s",
                                    byClear.size(), byClear.size() == 1 ? "" : "s", depthClears,
                                    depthClears == 1 ? "" : "s", orphan ? ", a scene group before any of them" : "",
                                    byFinal.size(), byFinal.size() == 1 ? "" : "s");
        if (!eyes_.empty() && eyes_.size() != 2)
            notes_.push_back(printf_string("ambiguous: %zu eyes by the %s (%s)", eyes_.size(), rule_name(rule_),
                                           ruleCounts_.c_str()));
        for (size_t e = 0; e < eyes_.size(); ++e)
            for (Pass& p : passes_)
                if (p.scene && p.index >= eyes_[e].firstPass && p.index < eyes_[e].endPass)
                    p.eye = static_cast<int>(e);
    }

    const std::vector<Pass>& passes() const { return passes_; }
    const std::vector<Clear>& clears() const { return clears_; }
    const std::vector<Eye>& eyes() const { return eyes_; }
    const std::vector<std::string>& notes() const { return notes_; }
    EyeRule rule() const { return rule_; }
    const std::string& rule_counts() const { return ruleCounts_; }
    uint32_t pass_count() const { return passCount_; }
    uint32_t draw_count() const { return drawCount_; }
    uint32_t resolves() const { return resolves_; }
    uint32_t depth_clears() const {
        uint32_t n = 0;
        for (const Clear& c : clears_)
            n += c.depth;
        return n;
    }
    // The largest MSAA pass with depth that wasn't a scene group (the offered size not matched): what to look at when no
    // eye is recognised.
    const Target& best_miss() const { return bestMiss_; }
    bool has_best_miss() const { return hasBestMiss_; }

private:
    void close_pass() {
        if (!open_)
            return;
        drawCount_ += current_.total();
        if (passes_.size() < kMaxKept)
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
        Pass& p = current_;
        p.scene = is_scene_group(p, offeredW_, offeredH_);
        p.eyeFinal = is_eye_final_pass(p, offeredW_, offeredH_);
        if (p.scene) {
            // Either rule would start an eye here: the D3D11 side captures the camera at its first draw.
            p.eyeStart = clearPending_ || finalClosed_;
            clearPending_ = false;
            finalClosed_ = false;
            lastSceneTarget_ = p.color.resource;
        } else if (p.eyeFinal) {
            finalClosed_ = true;
        }
        if (!p.scene && p.hasColor && p.hasDepth && p.color.samples > 1 &&
            (!hasBestMiss_ || uint64_t{p.color.width} * p.color.height > uint64_t{bestMiss_.width} * bestMiss_.height)) {
            bestMiss_ = p.color;
            hasBestMiss_ = true;
        }
    }

    // Eyes from first scene group to end: each a span [start, end).
    Eye make_eye(uint32_t start, uint32_t end) const {
        Eye e;
        e.firstPass = start;
        e.endPass = end;
        uint32_t lastScene = start;
        for (const Pass& p : passes_)
            if (p.index >= start && p.index < end && p.scene)
                lastScene = p.index;
        std::vector<const void*> shaders;
        for (const Pass& p : passes_) {
            if (p.index < start || p.index >= end)
                continue;
            if (p.scene) {
                if (!e.sceneGroups)
                    e.scene = p.color;
                ++e.sceneGroups;
                for (int k = 0; k < kDrawKinds; ++k)
                    e.draws[k] += p.draws[k];
                e.instancedDraws += p.draws[kInstanced];
                e.indirectDraws += p.draws[kIndirect];
                e.autoDraws += p.draws[kAuto];
                e.maxInstances = std::max(e.maxInstances, p.maxInstances);
                e.gsDraws += p.gsDraws;
                e.soDraws += p.soDraws;
                e.slot13Draws += p.slot13Draws;
                e.vsSlots = static_cast<uint16_t>(e.vsSlots | p.vsSlots);
                e.psSlots = static_cast<uint16_t>(e.psSlots | p.psSlots);
                for (const void* s : p.vertexShaders)
                    if (std::find(shaders.begin(), shaders.end(), s) == shaders.end())
                        shaders.push_back(s);
            } else if (p.index < lastScene) {
                ++e.sidePasses;
                if (p.hasColor && is_eye_size(p.color, offeredW_, offeredH_)) {
                    ++e.sideEyeSizeCount;
                    if (e.sideEyeSize.size() < 400)
                        e.sideEyeSize += printf_string("%spass %u %s x%u", e.sideEyeSize.empty() ? "" : ", ", p.index,
                                                       format_label(p.color.format).c_str(), p.color.samples);
                }
            }
            if (p.eyeFinal && p.index > lastScene) {
                e.hasFinal = true;
                e.final = p.color;
                e.finalPass = p.index;
            }
        }
        e.vertexShaders = static_cast<uint32_t>(shaders.size());
        if (e.hasFinal)
            for (const Pass& p : passes_)
                if (p.index > lastScene && p.index < end && p.hasColor && p.color.resource == e.final.resource)
                    ++e.finalPasses;
        return e;
    }

    // The clear rule: an eye from the first scene group after an eye-size MSAA depth clear to the next such clear.
    void segment_by_clear(std::vector<Eye>& eyes, bool& orphan) const {
        orphan = false;
        std::vector<uint32_t> clearsAt;
        for (const Clear& c : clears_)
            if (c.depth)
                clearsAt.push_back(c.beforePass);
        if (clearsAt.empty())
            return;
        for (size_t i = 0; i < clearsAt.size(); ++i) {
            const uint32_t from = clearsAt[i];
            const uint32_t to = i + 1 < clearsAt.size() ? clearsAt[i + 1] : UINT32_MAX;
            uint32_t start = UINT32_MAX;
            for (const Pass& p : passes_)
                if (p.scene && p.index >= from && p.index < to) {
                    start = p.index;
                    break;
                }
            if (start == UINT32_MAX)
                continue;  // a clear with no scene after it
            Eye e = make_eye(start, to == UINT32_MAX ? passCount_ : to);
            e.how = printf_string("clear rule: the eye-size MSAA depth was cleared before pass %u, its first scene group "
                                  "pass %u",
                                  from, start);
            eyes.push_back(e);
        }
        for (const Pass& p : passes_)
            if (p.scene && p.index < clearsAt.front())
                orphan = true;
    }

    // The final rule: an eye from a scene group with none open, closed by an eye-size 8-bit pass after its scene.
    void segment_by_final(std::vector<Eye>& eyes) const {
        std::vector<uint32_t> starts;
        bool open = false;
        for (const Pass& p : passes_) {
            if (p.scene && !open) {
                starts.push_back(p.index);
                open = true;
            } else if (p.eyeFinal && open) {
                open = false;
            }
        }
        for (size_t i = 0; i < starts.size(); ++i) {
            const uint32_t end = i + 1 < starts.size() ? starts[i + 1] : passCount_;
            Eye e = make_eye(starts[i], end);
            e.how = i == 0 ? printf_string("final rule: the first scene group, pass %u", starts[i])
                           : printf_string("final rule: the first scene group (pass %u) after eye-size 8-bit passes",
                                           starts[i]);
            eyes.push_back(e);
        }
    }

    static std::string format_label(uint32_t format);

    uint32_t offeredW_ = 0, offeredH_ = 0;
    TargetKey pendingKey_, currentKey_;
    bool pendingSet_ = false, pendingHasColor_ = false, pendingHasDepth_ = false;
    uint32_t pendingColorCount_ = 0;
    Target pendingColor_, pendingDepth_;
    bool open_ = false;
    Pass current_;
    uint32_t passCount_ = 0, drawCount_ = 0, resolves_ = 0;
    std::vector<Pass> passes_;
    std::vector<Clear> clears_;
    std::vector<Eye> eyes_;
    bool clearPending_ = false;
    bool finalClosed_ = true;  // no eye open yet: the first scene group starts one by the final rule
    const void* lastSceneTarget_ = nullptr;
    EyeRule rule_ = EyeRule::None;
    std::string ruleCounts_;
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
        case 51: return "R8G8_SNORM";
        case 54: return "R16_FLOAT";
        case 55: return "D16_UNORM";
        case 56: return "R16_UNORM";
        case 61: return "R8_UNORM";
        case 87: return "B8G8R8A8_UNORM";
        case 91: return "B8G8R8A8_UNORM_SRGB";
        default: return printf_string("format %u", format);
    }
}

inline std::string FrameOutline::format_label(uint32_t format) { return format_name(format); }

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
    if (!p.reads.empty())
        line += ", reads " + p.reads;
    if (p.scene)
        line += p.eye >= 0 ? printf_string(" [eye %s scene]", eye_name(p.eye)) : std::string(" [scene, no eye]");
    else if (p.eyeFinal)
        line += " [eye-size 8-bit]";
    if (!p.note.empty())
        line += " " + p.note;
    return line;
}

inline std::string describe_clear(uint64_t frame, const Clear& c) {
    return printf_string("frame %llu clear before pass %u: eye-size MSAA %s %s (resource %p)",
                         static_cast<unsigned long long>(frame), c.beforePass, c.depth ? "depth" : "colour",
                         describe_target(c.target).c_str(), c.target.resource);
}

// Constant-buffer slots 0-13 as a list ("0 1 5"), or "none".
inline std::string slot_list(uint16_t mask) {
    std::string s;
    for (int i = 0; i < 14; ++i)
        if (mask & (1u << i))
            s += printf_string(s.empty() ? "%d" : " %d", i);
    return s.empty() ? std::string("none") : s;
}

// ---- cbCamera ----

constexpr uint32_t kCameraBytes = 320;
constexpr uint32_t kViewOffset = 0;
constexpr uint32_t kProjectionOffset = 64;
constexpr uint32_t kOffAxisOffset = 72;
constexpr uint32_t kPositionOffset = 192;
constexpr uint32_t kScreenOffset = 224;
constexpr uint32_t kOffAxisIndex = (kOffAxisOffset - kProjectionOffset) / 4;  // within the projection's 16 floats

struct Camera {
    float view[16] = {};
    float projection[16] = {};
    float offAxis = 0;
    float position[4] = {};
    float screen[4] = {};
};

// The fields of a 320-byte cbCamera blob.
inline Camera parse_camera(const uint8_t (&bytes)[kCameraBytes]) {
    Camera c;
    std::memcpy(c.view, bytes + kViewOffset, sizeof(c.view));
    std::memcpy(c.projection, bytes + kProjectionOffset, sizeof(c.projection));
    std::memcpy(&c.offAxis, bytes + kOffAxisOffset, sizeof(c.offAxis));
    std::memcpy(c.position, bytes + kPositionOffset, sizeof(c.position));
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
// relative to each term's size.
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

// The distance between the two cameras' positions (@192, x y z), in the game's units (metres).
inline double camera_distance(const Camera& a, const Camera& b) {
    const double dx = double{a.position[0]} - b.position[0], dy = double{a.position[1]} - b.position[1],
                 dz = double{a.position[2]} - b.position[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

inline std::string matrix_text(const float (&m)[16]) {
    std::string line;
    for (uint32_t i = 0; i < 16; ++i) {
        if (i % 4 == 0)
            line += i == 0 ? "[" : " [";
        else
            line += " ";
        line += printf_string("%g", m[i]);
        if (i % 4 == 3)
            line += "]";
    }
    return line;
}

inline std::string describe_camera(const Camera& c) {
    return "view (+0) " + matrix_text(c.view) + ", projection (+64) " + matrix_text(c.projection) +
           printf_string(", off-axis (+%u) %g, position (+%u) %g %g %g %g, screen (+%u) %g %g %g %g", kOffAxisOffset,
                         c.offAxis, kPositionOffset, c.position[0], c.position[1], c.position[2], c.position[3],
                         kScreenOffset, c.screen[0], c.screen[1], c.screen[2], c.screen[3]);
}

inline std::string describe_projection_diff(const Camera& a, const Camera& b) {
    const ProjectionDiff d = compare_projections(a, b);
    const std::string distance = printf_string("; the cameras' positions %.4f m apart", camera_distance(a, b));
    switch (d.match) {
        case ProjectionMatch::Same: return "eyes A and B: the same projection (the off-axis term too)" + distance;
        case ProjectionMatch::OffAxisOnly:
            return printf_string("eyes A and B: projections differ only in the off-axis term (+%u): %g / %g",
                                 kOffAxisOffset, a.offAxis, b.offAxis) +
                   distance;
        default:
            return printf_string("eyes A and B: projections differ in %u term%s besides the off-axis one (largest "
                                 "difference %g; off-axis %g / %g)",
                                 d.otherTerms, d.otherTerms == 1 ? "" : "s", d.maxOther, a.offAxis, b.offAxis) +
                   distance;
    }
}

// ---- Settings ----

struct ProbeSettings {
    bool on = false;          // ac_probe (a diagnostic, off by default since S1)
    uint32_t frames = 3;      // ac_probe_frames: scene frames described in full
    uint32_t every = 600;     // ac_probe_every: one summary line every N frames after them (0: none)
    // ac_probe_at: the scene frames (frames with an eye-size MSAA depth clear, counted from the launch's first, 1 on)
    // described in full whatever ac_probe says, each pass marked with the cut's decision there. Sorted, distinct.
    std::vector<uint64_t> at;  // 0.9.0: none by default (a developer's: ac_probe_at=600,1500)
    static constexpr uint32_t kMaxFrames = 8;
    static constexpr uint32_t kMaxEvery = 1000000;
    static constexpr size_t kMaxAt = 8;
};

// ac_probe_at's text: a comma list of scene-frame numbers ("600,1500"); "none", "off", "0" or "-" for none (an empty
// value in the ini reads as unset: the default). Anything else in the list is skipped; at most kMaxAt kept.
inline std::vector<uint64_t> probe_at(const std::string& text) {
    std::vector<uint64_t> at;
    std::string t;
    for (char c : text)
        if (c != ' ' && c != '	')
            t += c;
    if (t == "none" || t == "off" || t == "0" || t == "-")
        return at;
    size_t i = 0;
    while (i <= t.size()) {
        const size_t comma = t.find(',', i);
        const std::string item = t.substr(i, comma == std::string::npos ? std::string::npos : comma - i);
        bool digits = !item.empty() && item.size() <= 12;
        for (char c : item)
            digits = digits && c >= '0' && c <= '9';
        if (digits) {
            const uint64_t n = std::stoull(item);
            if (n > 0 && std::find(at.begin(), at.end(), n) == at.end())
                at.push_back(n);
        }
        if (comma == std::string::npos)
            break;
        i = comma + 1;
    }
    std::sort(at.begin(), at.end());
    if (at.size() > ProbeSettings::kMaxAt)
        at.resize(ProbeSettings::kMaxAt);
    return at;
}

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
