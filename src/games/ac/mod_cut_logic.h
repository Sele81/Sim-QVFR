// Assetto Corsa's mod: the cut's pure parts, no Direct3D (the tests run them alone). Built with the SDK alone.
//
// The live eye tracker (v2). Each frame the game draws two eye spans (mod_probe_logic.h has the shape the probe found): an
// eye starts at a clear of the eye-size MSAA depth; its scene part is its scene groups (draws into the eye-size MSAA
// colour and depth) with side passes between them (a depth-only pass, eye-size non-MSAA R11G11B10F / R32F /
// R16G16B16A16F passes, a downsample chain), and returns to the scene after each; then its post chain, ~85 single-draw
// passes ending in an eye-size 8-bit target. At any call the tracker knows: no eye / eye N's scene part / eye N's post.
//
// Where the post starts can't be told from one pass: the game's mid-scene full-size R16G16B16A16_FLOAT x1 pass (a copy
// of the scene, after which the scene comes back) looks exactly like the post's first pass. So the shape comes from the
// frames before, continuously:
//   - a scene group is a run of drawn passes into the scene target (MSAA colour and depth at the eye's size); any other
//     drawn pass between two of them ends the first (so an MRT split of one run is still one group);
//   - each eye index has G, its scene groups as the recent frames showed them: the smallest count over the last
//     kWindow frames of two eyes (the smallest, so a frame with more groups declares the post early, which costs only
//     the uncut passes in between, never late: see below);
//   - this frame, eye e's post is declared at the first bind of a colour target that isn't the scene's (not the MSAA
//     colour, not with the MSAA depth) once its G-th group has drawn; the post's first pass's viewport is then the
//     game's own;
//   - the scene target (or the eye's MSAA depth) bound again after the declared post AND drawn into: the scene came
//     back (the frame has more groups than G): cutting resumes at that first draw (the cut re-applies its viewport
//     before the draw goes on), and the post is declared again at the next such colour bind. A bind with no draw
//     before the next eye's clear or the frame's end is no return: the game binds the scene target at the end of each
//     eye and then clears the depth to start the next (session-20261206-184135), so the eye stays in its post. The
//     passes between were drawn uncut: per-pixel side passes are then right over the whole image (only slower), so
//     this direction costs time, not picture;
//   - fewer groups than G (the frame lost a group): the post's own passes would be cut as side passes. The hard stop: a
//     bind of an eye-size 8-bit non-MSAA target (the eye's final, never part of the scene in any described frame)
//     always declares the post; at the latest the next eye's clear or the frame's end ends the eye. This direction is
//     visible (the post's passes before the final cut into the corner, one frame), which is why G is the window's
//     smallest count;
//   - at each eye's end (the next eye's clear, the frame's end) its outcome: exact (declared once, after its real last
//     group), early (the scene came back after the declaration), late (declared at the hard stop with fewer groups
//     than G, or never: the eye ended in its scene part), unknown (no G yet). Its real count goes into the window.
// Start-up: no cutting until two consecutive frames of two eyes agree on each eye's count (and again after a frame of
// another number of eyes, or a frame broken by two viewports at once in a scene part). A frame that goes wrong counts
// toward an off switch only when its shape (eyes, groups per eye) is the previous frame's and G was its real count:
// the rule itself is wrong, not the game changing its shape; a frame of another shape resets the run. Two runs: the
// rule's own with two eyes (wrong_run, the mod's ac_off_after), and the structural one (one span per frame, i.e.
// single-pass stereo, or two viewports at once: the same shape every frame; struct_run, kOffAfter).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

#include "mod_probe_logic.h"

namespace acmod {

// ---- A pass's signature ----

struct Signature {
    uint32_t format = 0;
    uint32_t colours = 0;
    bool depth = false;
    bool operator==(const Signature& o) const { return format == o.format && colours == o.colours && depth == o.depth; }
    bool operator!=(const Signature& o) const { return !(*this == o); }
};

inline std::string signature_text(const Signature& s) {
    if (!s.colours)
        return s.depth ? "depth only" : "nothing";
    return printf_string("%s x%u%s", format_name(s.format).c_str(), s.colours, s.depth ? " with depth" : "");
}

// What a bind is to the tracker.
enum class BindKind {
    None,       // nothing it follows (no colour, no eye-size MSAA depth)
    Scene,      // a scene group: MSAA colour and MSAA depth at the full size
    SceneLike,  // the eye's MSAA depth without the scene colour (a depth-only pass), or an eye-size MSAA colour alone
    Final8,     // an eye-size 8-bit non-MSAA colour target (the eye's final: the hard stop)
    FullFlat,   // another eye-size non-MSAA colour target (a side pass, or the post)
    Other,      // a colour target of another size
};

inline const char* bind_kind_name(BindKind k) {
    switch (k) {
        case BindKind::Scene: return "scene";
        case BindKind::SceneLike: return "scene-like";
        case BindKind::Final8: return "eye-size 8-bit";
        case BindKind::FullFlat: return "eye-size";
        case BindKind::Other: return "other size";
        default: return "none";
    }
}

inline BindKind bind_kind(bool hasColour, const Target& colour, bool hasDepth, const Target& depth, uint32_t w,
                          uint32_t h) {
    const bool eyeDepth = hasDepth && depth.samples > 1 && is_eye_size(depth, w, h);
    const bool msaaColour = hasColour && colour.samples > 1 && is_eye_size(colour, w, h);
    if (msaaColour && eyeDepth)
        return BindKind::Scene;
    if (eyeDepth || msaaColour)
        return BindKind::SceneLike;
    if (hasColour && colour.samples <= 1 && is_eye_size(colour, w, h))
        return is_8bit_colour(colour.format) ? BindKind::Final8 : BindKind::FullFlat;
    if (hasColour)
        return BindKind::Other;
    return BindKind::None;
}

// A bind that can start the post: a colour target that isn't the scene's.
inline bool post_capable(BindKind k) { return k == BindKind::Final8 || k == BindKind::FullFlat || k == BindKind::Other; }

// ---- The tracker ----

enum class Phase { None, Scene, Post };

inline const char* phase_name(Phase p) { return p == Phase::Scene ? "scene" : p == Phase::Post ? "post" : "none"; }

enum class BindEvent { None, Post, Resume };

enum class Outcome { Unknown, Exact, Early, Late };

inline const char* outcome_name(Outcome o) {
    switch (o) {
        case Outcome::Exact: return "exact";
        case Outcome::Early: return "early";
        case Outcome::Late: return "late";
        default: return "unknown";
    }
}

// One eye span as the tracker saw it this frame.
struct EyeRun {
    uint32_t groups = 0;        // scene groups drawn
    uint32_t expected = 0;      // G for this eye this frame (0: none known)
    uint32_t declared = 0;      // times the post was declared
    uint32_t declaredAfter = 0; // the groups drawn at the first declaration
    uint32_t resumes = 0;       // the scene came back (and drew) after a declaration
    bool hardStop = false;      // declared at an eye-size 8-bit bind with fewer groups than G (or none known)
    bool late = false;          // the hard stop with fewer groups than G
    bool endedInScene = false;  // the eye ended in its scene part (no post declared after its last group)
    bool hasPostSig = false;    // the first declaration's bind
    Signature postSig;
    bool hasAfterLast = false;  // the first post-capable bind after its last group: the post's real first pass
    Signature afterLast;
    bool afterLastChanged = false;  // differs from the previous frame's (the same eye index)
    Outcome outcome = Outcome::Unknown;
};

// A finished frame.
struct FrameResult {
    static constexpr uint32_t kEyes = 4;  // eye spans kept per frame
    uint64_t index = 0;          // frames ended so far (this one included)
    bool hadSpan = false;
    uint32_t eyes = 0;
    EyeRun run[kEyes];
    bool ready = false;          // cutting was allowed in it (decided at its start)
    bool broken = false;         // two viewports at once in a scene part
    std::string brokenWhy;
    bool sameShape = false;      // eyes and groups per eye as the previous frame with spans
    bool wrong = false;          // an eye early or late, another number of eyes than two, or broken
    bool ruleWrong = false;      // wrong although the shape held and G was right: counts toward the off switch
    bool shapeChanged = false;   // the shape differs from the last one said (shape_text)
    uint32_t kept() const { return std::min(eyes, kEyes); }
};

class Tracker {
public:
    static constexpr uint32_t kWindow = 90;         // frames of two eyes G is the smallest count over
    static constexpr uint32_t kOffAfter = 30;       // frames in a row structurally wrong (and ac_off_after's default)
    static constexpr uint32_t kSettleGiveUp = 600;  // frames with spans without two that agree: off

    void set_size(uint32_t w, uint32_t h) {
        if (w == w_ && h == h_)
            return;
        w_ = w;
        h_ = h;
        for (auto& h2 : history_)
            h2.clear();
        ready_ = false;
        hasPrev_ = false;
        prevEyes_ = 0;
        wrongRun_ = structRun_ = 0;
        unsettled_ = 0;
        shapeKnown_ = false;
    }
    uint32_t width() const { return w_; }
    uint32_t height() const { return h_; }

    // ---- Per frame ----

    void begin_frame() {
        phase_ = Phase::None;
        eye_ = -1;
        eyes_ = 0;
        runs_.clear();
        anySpan_ = false;
        broken_ = false;
        brokenWhy_.clear();
        frameReady_ = ready_;
        lastDrawnScene_ = false;
        pendingResume_ = false;
        afterLastTaken_ = false;
        current_ = BindKind::None;
    }

    // The frame's end: the last eye closed, its result (last()), the window, the start-up and the off switch's run.
    void end_frame() {
        if (eye_ >= 0)
            close_eye();
        FrameResult& r = last_;
        r = FrameResult();
        r.index = ++framesEnded_;
        r.hadSpan = anySpan_;
        r.ready = frameReady_;
        if (!anySpan_)
            return;
        r.eyes = eyes_;
        for (uint32_t e = 0; e < r.kept() && e < runs_.size(); ++e)
            r.run[e] = runs_[e];
        r.broken = broken_;
        r.brokenWhy = brokenWhy_;
        r.sameShape = hasPrev_ && prevEyes_ == eyes_;
        for (uint32_t e = 0; r.sameShape && e < r.kept(); ++e)
            r.sameShape = prevGroups_[e] == r.run[e].groups;
        bool expectedRight = true;
        r.wrong = broken_ || eyes_ != 2;
        for (uint32_t e = 0; e < r.kept(); ++e) {
            const EyeRun& x = r.run[e];
            r.wrong = r.wrong || x.outcome == Outcome::Early || x.outcome == Outcome::Late;
            expectedRight = expectedRight && x.expected == x.groups;
        }
        const bool structural = eyes_ != 2 || broken_;
        r.ruleWrong = r.wrong && r.sameShape && (structural || expectedRight);
        wrongRun_ = r.ruleWrong && !structural ? wrongRun_ + 1 : 0;
        structRun_ = r.ruleWrong && structural ? structRun_ + 1 : 0;
        // The window: frames of two eyes, unbroken.
        if (eyes_ == 2 && !broken_)
            for (uint32_t e = 0; e < 2; ++e) {
                history_[e].push_back(r.run[e].groups);
                while (history_[e].size() > kWindow)
                    history_[e].pop_front();
                if (r.run[e].hasAfterLast)
                    prevAfterLast_[e] = r.run[e].afterLast, hasPrevAfterLast_[e] = true;
            }
        // Start-up: two frames of two eyes that agree.
        if (eyes_ != 2 || broken_)
            ready_ = false;
        else if (r.sameShape)
            ready_ = true;
        unsettled_ = ready_ ? 0 : unsettled_ + 1;
        // The shape as said.
        const bool same = shapeKnown_ && shapeEyes_ == eyes_ &&
                          std::equal(shapeGroups_, shapeGroups_ + FrameResult::kEyes, groups_of(r).begin());
        if (!same) {
            r.shapeChanged = shapeKnown_;
            shapeKnown_ = true;
            shapeEyes_ = eyes_;
            const auto g = groups_of(r);
            std::copy(g.begin(), g.end(), shapeGroups_);
            ++shapeChanges_;
        }
        hasPrev_ = true;
        prevEyes_ = eyes_;
        for (uint32_t e = 0; e < FrameResult::kEyes; ++e)
            prevGroups_[e] = e < r.kept() ? r.run[e].groups : 0;
    }

    // A clear of a depth target (D3D11_CLEAR_DEPTH): an eye-size MSAA one starts an eye.
    bool depth_clear(const Target& t) {
        if (t.samples <= 1 || !is_eye_size(t, w_, h_))
            return false;
        anySpan_ = true;
        if (eye_ >= 0)
            close_eye();
        ++eyes_;
        eye_ = static_cast<int>(eyes_) - 1;
        EyeRun r;
        r.expected = eye_ < 2 ? expected_for(eye_) : 0;
        runs_.push_back(r);
        phase_ = Phase::Scene;
        lastDrawnScene_ = false;
        pendingResume_ = false;
        afterLastTaken_ = false;
        return true;
    }

    // A target bind. Post: the post of eye `eye()` is declared here (before the pass's viewport is set). Resume: the
    // scene came back after a declared post (cutting resumes).
    BindEvent bind(BindKind kind, const Signature& s) {
        current_ = kind;
        if (eye_ < 0)
            return BindEvent::None;
        EyeRun& r = runs_.back();
        const bool sceneish = kind == BindKind::Scene || kind == BindKind::SceneLike;
        if (phase_ == Phase::Post) {
            // Tentative: a return only once a draw goes into it (pass_drawn); the next bind or the eye's end drops it.
            pendingResume_ = sceneish;
            return BindEvent::None;
        }
        if (phase_ != Phase::Scene || !post_capable(kind))
            return BindEvent::None;
        if (r.groups > 0 && !afterLastTaken_) {
            afterLastTaken_ = true;
            r.afterLast = s;
            r.hasAfterLast = true;
        }
        if (r.expected > 0 && r.groups >= r.expected)
            return declare(r, s);
        if (kind == BindKind::Final8) {
            r.hardStop = true;
            r.late = r.late || (r.expected > 0 && r.groups < r.expected);
            return declare(r, s);
        }
        return BindEvent::None;
    }

    // The first draw into the pass bound last: scene groups counted; a scene bound in the post and drawn into now is
    // the scene back (returns Resume: the cut re-applies its viewport before this draw goes on).
    BindEvent pass_drawn() {
        if (eye_ < 0)
            return BindEvent::None;
        EyeRun& r = runs_.back();
        BindEvent event = BindEvent::None;
        if (phase_ == Phase::Post && pendingResume_) {
            phase_ = Phase::Scene;
            ++r.resumes;
            event = BindEvent::Resume;
        }
        pendingResume_ = false;
        if (phase_ == Phase::Scene && current_ == BindKind::Scene) {
            if (!lastDrawnScene_) {
                ++r.groups;
                afterLastTaken_ = false;
            }
            lastDrawnScene_ = true;
        } else if (current_ != BindKind::None) {
            lastDrawnScene_ = false;
        }
        return event;
    }

    // Several viewports at once in a scene part (two-viewport stereo): the frame is broken.
    void viewports_set(uint32_t count) {
        if (phase_ == Phase::Scene && count > 1 && !broken_) {
            broken_ = true;
            brokenWhy_ = printf_string("%u viewports at once in eye %d's scene part", count, eye_);
        }
    }

    Phase phase() const { return phase_; }
    int eye() const { return eye_; }
    uint32_t eyes() const { return eyes_; }
    bool broken() const { return broken_; }
    const std::string& broken_why() const { return brokenWhy_; }
    bool ready() const { return frameReady_; }       // cutting allowed this frame
    bool had_span() const { return anySpan_; }
    // The current eye's scene groups so far, and whether its last drawn pass was one (in a group).
    uint32_t group() const { return eye_ >= 0 ? runs_.back().groups : 0; }
    bool in_group() const { return lastDrawnScene_; }
    // G for eye `e` this frame (0: none known).
    uint32_t expected(int e) const {
        return e >= 0 && static_cast<size_t>(e) < runs_.size() ? runs_[static_cast<size_t>(e)].expected : expected_for(e);
    }
    const EyeRun* run(int e) const {
        return e >= 0 && static_cast<size_t>(e) < runs_.size() ? &runs_[static_cast<size_t>(e)] : nullptr;
    }
    const FrameResult& last() const { return last_; }
    uint32_t wrong_run() const { return wrongRun_; }    // the rule wrong with two eyes, the shape held (ac_off_after)
    uint32_t struct_run() const { return structRun_; }  // one span / two viewports, the same each frame (kOffAfter)
    uint32_t unsettled() const { return unsettled_; }
    uint64_t shape_changes() const { return shapeChanges_; }
    // "eyes 2, scene groups 3/5, post after group 3/5": the last frame's shape and the G the next frame uses.
    std::string shape_text() const {
        const FrameResult& r = last_;
        std::string groups, after;
        for (uint32_t e = 0; e < r.kept(); ++e) {
            groups += printf_string("%s%u", e ? "/" : "", r.run[e].groups);
            const uint32_t g = e < 2 ? expected_for(static_cast<int>(e)) : 0;
            after += e ? "/" : "";
            after += g ? printf_string("%u", g) : std::string("-");
        }
        if (r.eyes > r.kept())
            groups += "/...";
        return printf_string("eyes %u, scene groups %s, post after group %s", r.eyes, groups.empty() ? "-" : groups.c_str(),
                             after.empty() ? "-" : after.c_str());
    }

private:
    BindEvent declare(EyeRun& r, const Signature& s) {
        phase_ = Phase::Post;
        if (!r.declared++) {
            r.declaredAfter = r.groups;
            r.postSig = s;
            r.hasPostSig = true;
        }
        return BindEvent::Post;
    }

    void close_eye() {
        EyeRun& r = runs_.back();
        r.endedInScene = phase_ == Phase::Scene;
        if (r.expected == 0)
            r.outcome = Outcome::Unknown;
        else if (r.endedInScene || r.late)
            r.outcome = Outcome::Late;
        else if (r.resumes > 0)
            r.outcome = Outcome::Early;
        else
            r.outcome = Outcome::Exact;
        const size_t e = runs_.size() - 1;
        if (e < 2 && r.hasAfterLast && hasPrevAfterLast_[e])
            r.afterLastChanged = r.afterLast != prevAfterLast_[e];
        phase_ = Phase::None;
        eye_ = -1;
    }

    uint32_t expected_for(int e) const {
        if (e < 0 || e > 1 || history_[e].empty())
            return 0;
        return *std::min_element(history_[e].begin(), history_[e].end());
    }

    static std::vector<uint32_t> groups_of(const FrameResult& r) {
        std::vector<uint32_t> g(FrameResult::kEyes, 0);
        for (uint32_t e = 0; e < r.kept(); ++e)
            g[e] = r.run[e].groups;
        return g;
    }

    uint32_t w_ = 0, h_ = 0;
    // The frame.
    Phase phase_ = Phase::None;
    int eye_ = -1;
    uint32_t eyes_ = 0;
    std::vector<EyeRun> runs_;
    bool anySpan_ = false, broken_ = false, frameReady_ = false;
    std::string brokenWhy_;
    BindKind current_ = BindKind::None;
    bool lastDrawnScene_ = false, pendingResume_ = false, afterLastTaken_ = false;
    // Across frames.
    std::deque<uint32_t> history_[2];
    Signature prevAfterLast_[2];
    bool hasPrevAfterLast_[2] = {};
    bool ready_ = false, hasPrev_ = false;
    uint32_t prevEyes_ = 0, prevGroups_[FrameResult::kEyes] = {};
    uint32_t wrongRun_ = 0, structRun_ = 0, unsettled_ = 0;
    FrameResult last_;
    uint64_t framesEnded_ = 0, shapeChanges_ = 0;
    bool shapeKnown_ = false;
    uint32_t shapeEyes_ = 0, shapeGroups_[FrameResult::kEyes] = {};
};

// ---- The cut ----

struct Rect {
    int32_t x = 0, y = 0, w = 0, h = 0;
};

// The mip level k >= 1 of a full size W x H that a size w x h is, each axis floor(W / 2^k) or ceil(W / 2^k) (the game
// halves with either); 0 when none. `ceilX` / `ceilY`: which rounding each axis took (floor when both agree).
inline int mip_level(uint32_t w, uint32_t h, uint32_t W, uint32_t H, bool& ceilX, bool& ceilY) {
    ceilX = ceilY = false;
    if (!W || !H || !w || !h)
        return 0;
    for (int k = 1; k < 16; ++k) {
        const uint32_t d = 1u << k;
        const uint32_t fx = W / d, cx = (W + d - 1) / d, fy = H / d, cy = (H + d - 1) / d;
        if ((w == fx || w == cx) && (h == fy || h == cy)) {
            ceilX = w != fx;
            ceilY = h != fy;
            return k;
        }
        if (cx <= 1 && cy <= 1)
            break;
    }
    return 0;
}

// The eye's rect at mip level k, each axis rounded as the target's size was (at least 1 pixel).
inline Rect scale_rect(const Rect& r, int k, bool ceilX, bool ceilY) {
    const uint32_t d = 1u << k;
    const auto scale = [&](int32_t v, bool up) {
        const uint32_t u = static_cast<uint32_t>(std::max(v, 0));
        return static_cast<int32_t>(up ? (u + d - 1) / d : u / d);
    };
    Rect s;
    s.x = scale(r.x, ceilX);
    s.y = scale(r.y, ceilY);
    s.w = std::max(1, scale(r.w, ceilX));
    s.h = std::max(1, scale(r.h, ceilY));
    return s;
}

// What the cut does with one viewport or scissor rect.
enum class CutResult { Kept, Full, Mip, Scaled };

// How the any-size rule rounded (scaled_rect): one scale for both axes with floor, round or ceil (the one that gives
// the target's own size from the full size), or each axis its own ratio, rounded (no one scale gives both).
enum class Rounding { Floor, Round, Ceil, PerAxis };
inline const char* rounding_name(Rounding r) {
    return r == Rounding::Floor ? "floor" : r == Rounding::Round ? "round" : r == Rounding::Ceil ? "ceil" : "per axis";
}

// The any-size rule (ac_cut_any_size): the eye's rect on a tw x th target that isn't the full W x H image, scaled as the
// game scaled the image to the target. The scale s is tw / W or else th / H, and the rounding the first of round, floor
// and ceil with which W * s and H * s both give the target's size (3640 x 2924 of 5200 x 4176: s 0.7, ceil, as 2923.2
// became 2924); the eye's x, y, width and height are scaled by s and rounded the same way. When no one scale gives both
// (32 x 32 of a non-square image), each axis its own ratio (tw / W, th / H), rounded to nearest. At least 1 pixel, inside
// the target.
inline Rect scaled_rect(const Rect& eye, uint32_t tw, uint32_t th, uint32_t W, uint32_t H, Rounding& how) {
    const auto apply = [](double v, Rounding r) {
        constexpr double e = 1e-6;
        return static_cast<int64_t>(r == Rounding::Floor ? std::floor(v + e) : r == Rounding::Ceil ? std::ceil(v - e)
                                                                                                    : std::floor(v + 0.5));
    };
    double sx = static_cast<double>(tw) / W, sy = static_cast<double>(th) / H;
    how = Rounding::PerAxis;
    bool found = false;
    for (double s : {sx, sy}) {
        for (Rounding r : {Rounding::Round, Rounding::Floor, Rounding::Ceil})
            if (apply(W * s, r) == tw && apply(H * s, r) == th) {
                how = r;
                sx = sy = s;
                found = true;
                break;
            }
        if (found)
            break;
    }
    const Rounding r = found ? how : Rounding::Round;
    Rect o;
    o.x = static_cast<int32_t>(std::clamp<int64_t>(apply(std::max(eye.x, 0) * sx, r), 0, tw - 1));
    o.y = static_cast<int32_t>(std::clamp<int64_t>(apply(std::max(eye.y, 0) * sy, r), 0, th - 1));
    o.w = static_cast<int32_t>(std::clamp<int64_t>(apply(eye.w * sx, r), 1, static_cast<int64_t>(tw) - o.x));
    o.h = static_cast<int32_t>(std::clamp<int64_t>(apply(eye.h * sy, r), 1, static_cast<int64_t>(th) - o.y));
    return o;
}

// A rect (x, y, w, h, floats for a viewport) on the bound target of tw x th: exactly 0,0 W x H on a full-size target
// becomes the eye's rect; with `mips`, exactly 0,0 tw x th on a target that is a mip level of the full size becomes the
// eye's rect at that level; with `anySize`, exactly 0,0 tw x th on any other target becomes the eye's rect scaled to it
// (scaled_rect; `how` its rounding); anything else is kept. `out` the rect to use; `level` the mip level (0 otherwise).
inline CutResult cut_rect(double x, double y, double w, double h, uint32_t tw, uint32_t th, uint32_t W, uint32_t H,
                          const Rect& eye, bool mips, Rect& out, int& level, bool anySize = false,
                          Rounding* how = nullptr) {
    level = 0;
    if (x != 0 || y != 0 || !tw || !th || !W || !H || eye.w <= 0 || eye.h <= 0)
        return CutResult::Kept;
    if (tw == W && th == H && w == W && h == H) {
        out = eye;
        return CutResult::Full;
    }
    if (w != tw || h != th || (tw == W && th == H))
        return CutResult::Kept;
    if (mips) {
        bool cx = false, cy = false;
        const int k = mip_level(tw, th, W, H, cx, cy);
        if (k >= 1) {
            level = k;
            out = scale_rect(eye, k, cx, cy);
            return CutResult::Mip;
        }
    }
    if (!anySize)
        return CutResult::Kept;
    Rounding r = Rounding::Round;
    out = scaled_rect(eye, tw, th, W, H, r);
    if (how)
        *how = r;
    return CutResult::Scaled;
}

// Distinct sizes, counted, the first kNamed named (the viewports and scissors left as they were).
struct SizeCounts {
    static constexpr size_t kNamed = 12;
    std::vector<std::pair<std::pair<uint32_t, uint32_t>, uint64_t>> sizes;
    uint64_t total = 0, others = 0;
    void add(uint32_t w, uint32_t h) {
        ++total;
        for (auto& s : sizes)
            if (s.first.first == w && s.first.second == h) {
                ++s.second;
                return;
            }
        if (sizes.size() < kNamed)
            sizes.push_back({{w, h}, 1});
        else
            ++others;
    }
    std::string text() const {
        std::string t;
        for (const auto& s : sizes)
            t += printf_string("%s%ux%u (%llu)", t.empty() ? "" : ", ", s.first.first, s.first.second,
                               static_cast<unsigned long long>(s.second));
        if (others)
            t += printf_string(", %llu more of other sizes", static_cast<unsigned long long>(others));
        return t.empty() ? std::string("none") : t;
    }
    void clear() { *this = SizeCounts(); }
};

// ---- The A/B ----

// Frame n (counted from the first applied frame, 0 on) is drawn uncut: every `every`-th one, the first excepted.
inline bool uncut_frame(uint64_t n, uint32_t every) { return every > 0 && n > 0 && n % every == 0; }
// The cut frame right before an uncut one (its copies are the A/B's other side).
inline bool before_uncut(uint64_t n, uint32_t every) { return every > 0 && (n + 1) % every == 0; }

// ---- Which span is which eye ----

// cbCamera's off-axis term (projection +72) for the two spans, and OpenXR's view 0 (the left eye) FOV tangents: the
// span whose term has the sign of a DirectX left-handed off-centre projection's -(tanL + tanR) / (tanR - tanL) for view
// 0 is the left eye. -1: can't tell (equal signs, a zero term, no FOV yet).
inline int left_span(float offAxis0, float offAxis1, double tanLeft0, double tanRight0) {
    if (!(offAxis0 * offAxis1 < 0) || !(tanRight0 > tanLeft0))
        return -1;
    const double expected = -(tanLeft0 + tanRight0) / (tanRight0 - tanLeft0);
    if (expected == 0)
        return -1;
    return (offAxis0 > 0) == (expected > 0) ? 0 : 1;
}

// ---- Settings ----

struct CutSettings {
    bool cut = true;          // ac_cut
    bool mips = true;         // ac_cut_mips
    bool anySize = true;      // ac_cut_any_size: a whole-target viewport on a target of any other size scaled too
    uint32_t save = 0;        // ac_cut_save: the first N A/B pairs saved as images (a developer's diagnostic; 0 none)
    uint32_t every = 90;      // ac_cut_every (0: never uncut)
    uint32_t samples = 8;     // ac_cut_samples
    uint32_t offAfter = 30;   // ac_off_after: frames of a stable-shape rule failure before QVFR goes off (0: never)
    static constexpr uint32_t kMaxEvery = 100000;
    static constexpr uint32_t kMaxSamples = 1000;
    static constexpr uint32_t kMaxSave = 8;
};

// The settings as given (each -1 when unset), clamped.
inline CutSettings cut_settings(int cut, int mips, long long every, long long samples, long long offAfter = -1,
                                int anySize = -1, long long save = -1) {
    CutSettings s;
    if (cut >= 0)
        s.cut = cut != 0;
    if (mips >= 0)
        s.mips = mips != 0;
    if (every >= 0)
        s.every = static_cast<uint32_t>(std::min<long long>(every, CutSettings::kMaxEvery));
    if (samples >= 0)
        s.samples = static_cast<uint32_t>(std::clamp<long long>(samples, 1, CutSettings::kMaxSamples));
    if (offAfter >= 0)
        s.offAfter = static_cast<uint32_t>(std::min<long long>(offAfter, CutSettings::kMaxEvery));
    if (anySize >= 0)
        s.anySize = anySize != 0;
    if (save >= 0)
        s.save = static_cast<uint32_t>(std::min<long long>(save, CutSettings::kMaxSave));
    return s;
}

}  // namespace acmod
