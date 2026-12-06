// Assetto Corsa's mod: the cut's pure parts, no Direct3D (the tests run them alone). Built with the SDK alone.
//
// The live eye tracker. Each frame the game draws two eye spans (mod_probe_logic.h has the shape the probe found): an
// eye starts at a clear of the eye-size MSAA depth; its scene part is its scene groups (draws into the eye-size MSAA
// colour and depth) with side passes between them (a depth-only pass, eye-size non-MSAA R11G11B10F and R32F passes, a
// downsample chain to 2x2), and returns to the scene after each; then its post chain, ~85 single-draw passes ending in an
// eye-size 8-bit target. At any call the tracker knows: no eye / eye N's scene part / eye N's post.
//
// Where the post starts can't be told from one pass without looking ahead (the side passes are full-size non-MSAA too,
// and the scene resumes after them), so the tracker learns the frame's side passes first:
//   learning: frames are left uncut; for each eye, every full-size non-MSAA pass (with draws) between its first and
//     last scene groups is a side pass, and the first full-size non-MSAA pass after its last scene group is where its
//     post started. A pass is known by its signature: the colour target's format, how many colour targets, a depth
//     target or not. Learned after kLearnFrames frames of two eyes that agree: one post-start signature for every eye,
//     not among the side passes' (in the live log: R16G16B16A16_FLOAT x1, the game's own resolve of the scene; the side
//     passes R11G11B10_FLOAT and R32_FLOAT).
//   applying: in an eye's scene part, a bind of a full-size non-MSAA colour target with the post's signature starts the
//     post (decided at the bind, before the pass's viewport is set). Anything else that breaks the learned shape (a
//     third eye span, an eye restarted before its post, the scene target again after the post, two viewports at once in
//     a scene part, a frame ending with other than two eyes each with its post) marks the frame as not matching: it
//     is cut no further, and is counted.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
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
    return printf_string("%s x%u%s", format_name(s.format).c_str(), s.colours, s.depth ? " with depth" : "");
}

// What a bind is to the tracker.
enum class BindKind {
    None,       // nothing it follows (another size, no colour...)
    Scene,      // a scene group: MSAA colour and MSAA depth at the full size
    FullFlat,   // a full-size non-MSAA colour target (a side pass, or the post)
};

inline BindKind bind_kind(bool hasColour, const Target& colour, bool hasDepth, const Target& depth, uint32_t w,
                          uint32_t h) {
    if (hasColour && hasDepth && colour.samples > 1 && depth.samples > 1 && is_eye_size(colour, w, h))
        return BindKind::Scene;
    if (hasColour && colour.samples <= 1 && is_eye_size(colour, w, h))
        return BindKind::FullFlat;
    return BindKind::None;
}

// ---- Learning ----

struct LearnedShape {
    bool done = false;
    Signature post;                  // the pass that starts each eye's post
    std::vector<Signature> sides;    // full-size non-MSAA side passes inside the scene parts
    uint32_t sceneFormat = 0;        // the scene target's colour format (the post's start resolves it when they match)
    bool resolves() const { return done && post.format == sceneFormat && post.colours == 1 && !post.depth; }
    bool is_side(const Signature& s) const { return std::find(sides.begin(), sides.end(), s) != sides.end(); }
};

// One eye span as learning saw it.
struct LearnEye {
    bool sceneSeen = false;
    std::vector<Signature> sides;  // full-size non-MSAA passes after the first scene group, up to the last
    std::vector<Signature> since;  // those since the last scene group (side passes if the scene comes back)
    bool hasPost = false;
    Signature post;                // the first of `since` at the span's end
};

inline void learn_scene(LearnEye& e) {
    e.sceneSeen = true;
    e.sides.insert(e.sides.end(), e.since.begin(), e.since.end());
    e.since.clear();
}
inline void learn_flat(LearnEye& e, const Signature& s) {
    if (e.sceneSeen)
        e.since.push_back(s);
}
inline void learn_close(LearnEye& e) {
    e.hasPost = e.sceneSeen && !e.since.empty();
    if (e.hasPost)
        e.post = e.since.front();
}

// ---- The tracker ----

enum class Phase { None, Scene, Post };

inline const char* phase_name(Phase p) { return p == Phase::Scene ? "scene" : p == Phase::Post ? "post" : "none"; }

class Tracker {
public:
    static constexpr uint32_t kLearnFrames = 3;     // frames of two eyes that agree
    static constexpr uint32_t kLearnGiveUp = 600;   // frames with eye spans after which learning gives up

    void set_size(uint32_t w, uint32_t h) {
        if (w == w_ && h == h_)
            return;
        w_ = w;
        h_ = h;
        learned_ = {};
        learnGood_ = learnTried_ = 0;
        learnFailed_ = false;
        learnNote_.clear();
    }
    uint32_t width() const { return w_; }
    uint32_t height() const { return h_; }

    // ---- Per frame ----

    void begin_frame() {
        phase_ = Phase::None;
        eye_ = -1;
        eyes_ = 0;
        mismatch_.clear();
        posts_ = 0;
        learnEyes_.clear();
        sceneTarget_ = nullptr;
        anySpan_ = false;
    }
    // The frame's end: learning takes it in; applying checks it had two eyes, each with its post.
    void end_frame() {
        if (!learned_.done) {
            if (!learnEyes_.empty())
                learn_close(learnEyes_.back());
            learn_frame();
            return;
        }
        if (anySpan_ && mismatch_.empty() && (eyes_ != 2 || posts_ != 2))
            mismatch_ = printf_string("%u eye span%s, %u with its post (two expected, each with its post)", eyes_,
                                      eyes_ == 1 ? "" : "s", posts_);
    }

    // A clear of a depth target (D3D11_CLEAR_DEPTH): an eye-size MSAA one starts an eye.
    bool depth_clear(const Target& t) {
        if (t.samples <= 1 || !is_eye_size(t, w_, h_))
            return false;
        anySpan_ = true;
        if (!learned_.done) {
            if (!learnEyes_.empty())
                learn_close(learnEyes_.back());
            learnEyes_.emplace_back();
        } else if (mismatch_.empty()) {
            if (phase_ == Phase::Scene)
                mismatch_ = printf_string("eye %d restarted before its post", eye_);
            else if (eyes_ >= 2)
                mismatch_ = "a third eye span";
        }
        ++eyes_;
        eye_ = static_cast<int>(eyes_) - 1;
        phase_ = Phase::Scene;
        return true;
    }

    // A target bind. Applying: a scene part's bind of the post's signature starts the post (returned true: the post of
    // eye `eye()` starts here).
    bool bind(BindKind kind, const Signature& s, const void* colourResource) {
        current_ = kind;
        currentSig_ = s;
        if (kind == BindKind::Scene && phase_ != Phase::None && !learned_.done)
            pendingSceneFormat_ = s.format;
        if (phase_ == Phase::None || !learned_.done)
            return false;
        if (kind == BindKind::Scene) {
            if (!sceneTarget_)
                sceneTarget_ = colourResource;
            if (phase_ == Phase::Post && mismatch_.empty())
                mismatch_ = printf_string("eye %d's scene target again after its post started", eye_);
            return false;
        }
        if (kind == BindKind::FullFlat && phase_ == Phase::Scene && s == learned_.post && !learned_.is_side(s)) {
            phase_ = Phase::Post;
            ++posts_;
            return true;
        }
        if (kind == BindKind::FullFlat && phase_ == Phase::Scene && !learned_.is_side(s))
            ++unlearnedSides_;
        return false;
    }

    // The first draw into the pass bound last (learning records passes that drew).
    void pass_drawn() {
        if (learned_.done || learnEyes_.empty() || phase_ != Phase::Scene)
            return;
        LearnEye& e = learnEyes_.back();
        if (current_ == BindKind::Scene)
            learn_scene(e);
        else if (current_ == BindKind::FullFlat)
            learn_flat(e, currentSig_);
    }
    // (While learning, the post can't be told yet: an eye's span is its scene part until the next eye, uncut.)

    // Several viewports at once in a scene part (two-viewport stereo): the frame doesn't match.
    void viewports_set(uint32_t count) {
        if (learned_.done && phase_ == Phase::Scene && count > 1 && mismatch_.empty())
            mismatch_ = printf_string("%u viewports at once in eye %d's scene part", count, eye_);
    }

    Phase phase() const { return phase_; }
    int eye() const { return eye_; }
    uint32_t eyes() const { return eyes_; }
    bool matches() const { return mismatch_.empty(); }
    const std::string& mismatch() const { return mismatch_; }
    bool learned() const { return learned_.done; }
    bool learn_failed() const { return learnFailed_; }
    const LearnedShape& shape() const { return learned_; }
    const std::string& learn_note() const { return learnNote_; }
    uint32_t learn_good() const { return learnGood_; }
    uint64_t unlearned_sides() const { return unlearnedSides_; }
    bool had_span() const { return anySpan_; }
    const void* scene_target() const { return sceneTarget_; }

private:
    void learn_frame() {
        if (learnEyes_.empty() || learnFailed_)
            return;
        ++learnTried_;
        bool good = learnEyes_.size() == 2;
        for (const LearnEye& e : learnEyes_)
            good = good && e.sceneSeen && e.hasPost;
        if (good && learnEyes_[0].post != learnEyes_[1].post)
            good = false;
        if (good) {
            const Signature post = learnEyes_[0].post;
            if (learnGood_ && post != candidate_.post) {
                learnGood_ = 0;  // a frame that disagrees: start again from it
                candidate_ = {};
            }
            candidate_.post = post;
            for (const LearnEye& e : learnEyes_)
                for (const Signature& s : e.sides)
                    if (!candidate_.is_side(s))
                        candidate_.sides.push_back(s);
            candidate_.sceneFormat = pendingSceneFormat_;
            ++learnGood_;
            if (candidate_.is_side(candidate_.post)) {
                learnNote_ = "the post's first pass (" + signature_text(candidate_.post) +
                             ") is also a side pass inside the scene: where the post starts can't be told";
                learnGood_ = 0;
                candidate_ = {};
            } else if (learnGood_ >= kLearnFrames) {
                learned_ = candidate_;
                learned_.done = true;
            }
        } else {
            learnNote_ = printf_string("a frame of %zu eye span%s, %s", learnEyes_.size(), learnEyes_.size() == 1 ? "" : "s",
                                       learnEyes_.size() == 2 ? "the posts' first passes differ or one is missing"
                                                              : "not two (single-pass stereo, or another shape)");
        }
        if (!learned_.done && learnTried_ >= kLearnGiveUp)
            learnFailed_ = true;
    }

    uint32_t w_ = 0, h_ = 0;
    Phase phase_ = Phase::None;
    int eye_ = -1;
    uint32_t eyes_ = 0, posts_ = 0;
    std::string mismatch_;
    bool anySpan_ = false;
    BindKind current_ = BindKind::None;
    Signature currentSig_;
    const void* sceneTarget_ = nullptr;
    uint64_t unlearnedSides_ = 0;
    // Learning.
    LearnedShape learned_, candidate_;
    std::vector<LearnEye> learnEyes_;
    uint32_t learnGood_ = 0, learnTried_ = 0, pendingSceneFormat_ = 0;
    bool learnFailed_ = false;
    std::string learnNote_;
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
enum class CutResult { Kept, Full, Mip };

// A rect (x, y, w, h, floats for a viewport) on the bound target of tw x th: exactly 0,0 W x H on a full-size target
// becomes the eye's rect; with `mips`, exactly 0,0 tw x th on a target that is a mip level of the full size becomes the
// eye's rect at that level; anything else is kept. `out` the rect to use; `level` the mip level (0 for Full).
inline CutResult cut_rect(double x, double y, double w, double h, uint32_t tw, uint32_t th, uint32_t W, uint32_t H,
                          const Rect& eye, bool mips, Rect& out, int& level) {
    level = 0;
    if (x != 0 || y != 0 || !tw || !th || eye.w <= 0 || eye.h <= 0)
        return CutResult::Kept;
    if (tw == W && th == H && w == W && h == H) {
        out = eye;
        return CutResult::Full;
    }
    if (!mips || w != tw || h != th)
        return CutResult::Kept;
    bool cx = false, cy = false;
    const int k = mip_level(tw, th, W, H, cx, cy);
    if (k < 1)
        return CutResult::Kept;
    level = k;
    out = scale_rect(eye, k, cx, cy);
    return CutResult::Mip;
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
    uint32_t every = 90;      // ac_cut_every (0: never uncut)
    uint32_t samples = 8;     // ac_cut_samples
    static constexpr uint32_t kMaxEvery = 100000;
    static constexpr uint32_t kMaxSamples = 1000;
};

// The settings as given (each -1 when unset), clamped.
inline CutSettings cut_settings(int cut, int mips, long long every, long long samples) {
    CutSettings s;
    if (cut >= 0)
        s.cut = cut != 0;
    if (mips >= 0)
        s.mips = mips != 0;
    if (every >= 0)
        s.every = static_cast<uint32_t>(std::min<long long>(every, CutSettings::kMaxEvery));
    if (samples >= 0)
        s.samples = static_cast<uint32_t>(std::clamp<long long>(samples, 1, CutSettings::kMaxSamples));
    return s;
}

}  // namespace acmod
