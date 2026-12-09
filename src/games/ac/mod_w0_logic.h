// Assetto Corsa's mod: W0's pure parts, no Direct3D (the tests run them alone). Built with the SDK alone.
//
// W0, "widened MSAA buffers only": the game renders each eye exactly as it natively would at the periphery's size (the
// layer offers that size, qvfr_focus_own_targets), and only its eye-size multisampled textures (the scene colour, its
// multisampled render targets, the multisampled depth) are created wider (SqvfrHost::texture_widen), the room a later
// stage draws the focus view into. Nothing is drawn there yet: the headset shows the eyes as the game drew them.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "mod_probe_logic.h"

namespace acmod {

// ---- Settings ----

struct W0Settings {
    bool widen = true;            // ac_widen: the eye-size multisampled textures made wider (0: as the game asks)
    uint32_t roomPercent = 70;    // ac_room_percent: the extra width as a share of the eye's (at least what the focus
                                  // view needs at the launch's layout)
    bool reportAsked = true;      // ac_widen_report_asked: a widened texture's GetDesc answers the size the game asked
    bool save = false;            // ac_save: eye 0's final saved at the scene frames ac_probe_at names (a developer's)
    bool unseenCopy = true;       // ac_unseen_copy: a shader the core never saw made that reads a widened multisampled
                                  // texture reads an asked-size copy of it (0: as it is, for A/B)
    bool anyBind = true;          // ac_widen_any_bind: every eye-size multisampled texture widened, whatever its bind
                                  // flags (CSP's read-only copy of the depth too); 0: render targets and depths only
                                  // (0.3.3's rule, for A/B)
    bool copyFix = true;          // ac_copy_fix: a copy or resolve between a widened texture and one of the asked size
                                  // (which D3D11 drops) done by W0 on the eye's part; 0: observed and logged only
    bool depthCopyFix = true;     // ac_depth_copy_fix: the mid-scene depth copy whose shader is fed the REAL width by
                                  // the game (its constants, read back) reads a stretched copy of the eye's part
                                  // (mod_asked_copy.h); 0: observed and logged only. The master switch of the stretch
    bool stretchMeasure = true;   // ac_stretch_measure (0.3.6): the stretch turned on by a MEASURED squeeze of each
                                  // candidate pass's output (stretch candidates, below); 0: 0.3.5's trigger (the real
                                  // width found in the pixel shader's constants), for comparison
    bool dumpShaders = false;     // ac_dump_shaders (ini only, a developer's): the core writes every shader it sees made
                                  // to the captures folder's shaders\ (SQVFR_MVS_DUMP_SHADERS), for offline study
    bool sampleScale = true;      // ac_sample_scale (0.3.7): a candidate measured squeezed whose pixel shader samples the
                                  // widened source through a Texture2D declaration draws with its sample-scale twin (the
                                  // UV scaled to the eye's part: exact, no copy), measured again, the stretch the
                                  // fallback; and a widened source its pixel shader doesn't declare is "not read" (no
                                  // measure). 0: 0.3.6's stretch alone, for A/B
    bool sampleScaleFail = false; // ac_sample_scale_fail (ini only, a test of the fallback): the twin bound with scale 1
                                  // (no repair): measured squeezed again, the stretch takes over
    bool checks = false;          // ac_checks (0.9.0, ini only, a developer's): the self-checks (W0's depth-copy checks,
                                  // W1..W4's compares every 150 scene frames, the GPU timings, the cbCamera read), the
                                  // summaries and the verdict lines; 0 (a player's launch): none of them run, a health
                                  // line instead (each session's 600th scene frame, every 600 frames, its end)
    static constexpr uint32_t kMinRoomPercent = 10, kMaxRoomPercent = 200;
};

// The settings as given (each -1 when unset), clamped.
inline W0Settings w0_settings(int widen, long long roomPercent, int reportAsked, int save, int unseenCopy = -1,
                              int anyBind = -1, int copyFix = -1, int depthCopyFix = -1, int stretchMeasure = -1,
                              int dumpShaders = -1, int sampleScale = -1, int sampleScaleFail = -1, int checks = -1) {
    W0Settings s;
    if (checks >= 0)
        s.checks = checks != 0;
    if (sampleScale >= 0)
        s.sampleScale = sampleScale != 0;
    if (sampleScaleFail >= 0)
        s.sampleScaleFail = sampleScaleFail != 0;
    if (stretchMeasure >= 0)
        s.stretchMeasure = stretchMeasure != 0;
    if (dumpShaders >= 0)
        s.dumpShaders = dumpShaders != 0;
    if (depthCopyFix >= 0)
        s.depthCopyFix = depthCopyFix != 0;
    if (anyBind >= 0)
        s.anyBind = anyBind != 0;
    if (copyFix >= 0)
        s.copyFix = copyFix != 0;
    if (widen >= 0)
        s.widen = widen != 0;
    if (roomPercent >= 0)
        s.roomPercent = static_cast<uint32_t>(
            std::clamp<long long>(roomPercent, W0Settings::kMinRoomPercent, W0Settings::kMaxRoomPercent));
    if (reportAsked >= 0)
        s.reportAsked = reportAsked != 0;
    if (save >= 0)
        s.save = save != 0;
    if (unseenCopy >= 0)
        s.unseenCopy = unseenCopy != 0;
    return s;
}

// ---- The room ----

// The launch's layout as far as the room needs it (SqvfrLayout's): the periphery's and the focus view's linear scales
// of the native eye, and the periphery's kept share (the FOV crop).
struct LayoutScales {
    double outer = 0, focus = 0, focusHeight = 0, cropWidth = 1, cropHeight = 1;
};

// The FOV crop on at the launch (0.9.2): the periphery keeps less than the whole eye on an axis. Off (no [crop], or a
// core that gives no layout): nothing of the crop's runs (the boxes, the crop's session line), as before 0.9.2.
inline bool ac_crop_on(const LayoutScales& l, bool known) {
    return known && (l.cropWidth < 1 - 1e-6 || l.cropHeight < 1 - 1e-6);
}

struct Room {
    uint32_t width = 0, height = 0;        // pixels added
    uint32_t focusW = 0, focusH = 0;       // the focus view's pixel size at the launch's layout (0: not known)
    uint32_t neededW = 0, neededH = 0;     // what it needs beside the eye (its size and the margin)
};

inline constexpr uint32_t kRoomMargin = 16;  // pixels beside the focus view, each way it needs room
inline constexpr uint32_t kRoomAlign = 8;

inline uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

// The room beside an eye of `eyeW` x `eyeH` (the offered size): the larger of `roomPercent` of the eye's width and what
// the focus view needs (its width at the launch's layout and a margin), rounded up to 8; taller only when the focus view
// is taller than the eye.
inline Room room_for(uint32_t eyeW, uint32_t eyeH, const LayoutScales& l, uint32_t roomPercent) {
    Room r;
    const double nativeW = l.outer > 0 && l.cropWidth > 0 ? eyeW / (l.outer * l.cropWidth) : 0;
    const double nativeH = l.outer > 0 && l.cropHeight > 0 ? eyeH / (l.outer * l.cropHeight) : 0;
    const double focusH = l.focusHeight > 0 ? l.focusHeight : l.focus;
    r.focusW = nativeW > 0 && l.focus > 0 ? static_cast<uint32_t>(std::ceil(nativeW * l.focus - 1e-6)) : 0;
    r.focusH = nativeH > 0 && focusH > 0 ? static_cast<uint32_t>(std::ceil(nativeH * focusH - 1e-6)) : 0;
    r.neededW = r.focusW ? r.focusW + kRoomMargin : 0;
    r.neededH = r.focusH > eyeH ? r.focusH - eyeH + kRoomMargin : 0;
    const uint32_t share = static_cast<uint32_t>(std::ceil(static_cast<double>(eyeW) * roomPercent / 100.0 - 1e-9));
    r.width = align_up(std::max(share, r.neededW), kRoomAlign);
    r.height = r.neededH ? align_up(r.neededH, kRoomAlign) : 0;
    return r;
}

// ---- The game's copies and resolves around widened textures ----

// One side of a copy or a resolve, as W0 sees it: real size (what D3D11 holds) and the size the game asked for.
struct CopySide {
    bool texture = false;   // a 2D texture (a buffer or another dimension: not W0's business)
    bool widened = false;
    uint32_t format = 0, samples = 1, width = 0, height = 0, askedW = 0, askedH = 0, bind = 0, usage = 0, layers = 1;
};

// What W0 does with the game's call: let it through (D3D11 does it, or would refuse it at any size: not W0's doing),
// replace it with its own copy / resolve of the eye's part, or let it through knowing D3D11 drops it (a failure W0
// caused: `Fails`; with `fix` and a destination W0 can't draw into: `Cannot`).
enum class CopyPlan { Through, ThroughStockFails, Replace, Cannot, Fails };

// `region`: a CopySubresourceRegion with a box or an offset (D3D11 copies only whole multisampled subresources).
// `drawable`: the destination can be drawn into (render target, or depth for a copy), and the source read by a shader.
inline CopyPlan plan_copy(const CopySide& src, const CopySide& dst, bool region, bool fix, bool drawable) {
    if (!src.widened && !dst.widened)
        return CopyPlan::Through;
    if (src.samples != dst.samples || (region && (src.samples > 1 || dst.samples > 1)))
        return CopyPlan::ThroughStockFails;  // refused at any size (sample counts, a region of a multisampled texture)
    if (src.width == dst.width && src.height == dst.height)
        return CopyPlan::Through;
    if (src.askedW != dst.askedW || src.askedH != dst.askedH)
        return CopyPlan::ThroughStockFails;  // the game's own sizes differ
    if (!fix)
        return CopyPlan::Fails;
    return drawable && src.layers == 1 && dst.layers == 1 ? CopyPlan::Replace : CopyPlan::Cannot;
}

// A resolve: `src` multisampled, `dst` single-sampled.
inline CopyPlan plan_resolve(const CopySide& src, const CopySide& dst, bool fix, bool drawable) {
    if (!src.widened && !dst.widened)
        return CopyPlan::Through;
    if (src.width == dst.width && src.height == dst.height)
        return CopyPlan::Through;
    if (src.askedW != dst.askedW || src.askedH != dst.askedH || src.samples < 2 || dst.samples != 1)
        return CopyPlan::ThroughStockFails;
    if (!fix)
        return CopyPlan::Fails;
    return drawable && src.layers == 1 ? CopyPlan::Replace : CopyPlan::Cannot;
}

// ---- What a pass's shader is fed: sizes in its constants ----

// What a pass's constants say about the size it reads at: the real (widened) width, the asked one, or neither.
enum class SizeHint { Unknown = 0, Real = 1, Asked = 2, None = 3 };

inline const char* size_hint_name(SizeHint h) {
    return h == SizeHint::Real ? "the REAL width" : h == SizeHint::Asked ? "the asked width"
                                                : h == SizeHint::None   ? "neither width" : "not read";
}

// The floats `f` (`n` of them, from byte `base` of a constant buffer's bound range) looked through for the real width
// (within 0.5), the asked width (within 0.5), their reciprocals (within 0.1%) and the ratio asked/real or real/asked
// (within 0.2%): each found said in `text` ("gSize-like value 4435 at +16 (the REAL width)", "; "-joined), and what
// they add up to: Real when the real width (or its reciprocal) is there, else Asked when the asked one is, else None.
inline SizeHint flag_sizes(const float* f, size_t n, uint32_t base, uint32_t realW, uint32_t askedW, std::string& text) {
    bool real = false, asked = false;
    const auto near_rel = [](double v, double want, double rel) { return want != 0 && std::fabs(v - want) <= std::fabs(want) * rel; };
    for (size_t i = 0; i < n; ++i) {
        const double v = f[i];
        if (!std::isfinite(v) || v == 0)
            continue;
        const char* what = nullptr;
        if (realW && std::fabs(v - realW) <= 0.5) {
            what = "the REAL width";
            real = true;
        } else if (askedW && std::fabs(v - askedW) <= 0.5) {
            what = "the asked width";
            asked = true;
        } else if (realW && near_rel(v, 1.0 / realW, 1e-3)) {
            what = "1 / the REAL width";
            real = true;
        } else if (askedW && near_rel(v, 1.0 / askedW, 1e-3)) {
            what = "1 / the asked width";
            asked = true;
        } else if (realW && askedW && near_rel(v, static_cast<double>(askedW) / realW, 2e-3)) {
            what = "asked / real";
        } else if (realW && askedW && near_rel(v, static_cast<double>(realW) / askedW, 2e-3)) {
            what = "real / asked";
        }
        if (what)
            text += printf_string("%sgSize-like value %g at +%u (%s)", text.empty() ? "" : "; ", v,
                                  base + static_cast<uint32_t>(i * 4), what);
    }
    return real ? SizeHint::Real : asked ? SizeHint::Asked : SizeHint::None;
}

// ---- The mid-scene check's grid: contrast and the squeeze detector ----

// One point of the grid W0 reads back after the mid-scene draw: A the eye's depth (sample 0) at the eye pixel, S the
// same depth where a copy that maps its whole width onto the WHOLE widened width reads for that pixel (x' = (x + 0.5) *
// real / asked, inside the eye's part: `valid`), B the pass's output at the pixel.
struct GridPoint {
    float a = 0, s = 0, b = 0, valid = 0;
};
enum class GridKind { Pending = -1, Unknown = 0, TooUniform = 1, Same = 2, Squeezed = 3, Different = 4 };
struct GridVerdict {
    GridKind kind = GridKind::Unknown;
    double p5 = 0, p95 = 0, contrast = 0;  // A's 5th and 95th percentiles, their difference
    double mean1 = 0;                      // mean |B - A| over every point
    double mean1s = 0, meanS = 0;          // over the points where S is inside the eye: |B - A|, |B - S|
    size_t points = 0, pointsS = 0;
    double ratio = 0;                      // asked / real (the share of its width a squeezed copy holds the eye in)
};
inline constexpr double kGridMinContrast = 0.01;  // A's p95 - p5 at least (raw depth): else judged relatively, below
inline constexpr double kGridSame = 1e-4;         // mean |B - A| at most: the copy is the eye's depth 1:1
// Under kGridMinContrast (0.4.0: a cockpit's raw depth spans ~0.005 near 1): judged still when the two geometries are
// told apart, their mean differences (over the points where both are defined) at least this share of A's contrast
// apart and the closer one under a quarter of the other; else not judged (tried again later).
inline constexpr double kGridApart = 0.03;

// The mean of the smallest 95% of `d` (the largest 5% left out: edges where a copy averaging its samples and A's sample 0
// differ, whatever the copy's scale).
inline double trimmed_mean(std::vector<float>& d) {
    if (d.empty())
        return 0;
    std::sort(d.begin(), d.end());
    const size_t keep = std::max<size_t>(1, static_cast<size_t>(d.size() * 0.95));
    double sum = 0;
    for (size_t i = 0; i < keep; ++i)
        sum += d[i];
    return sum / keep;
}

inline GridVerdict grid_verdict(const GridPoint* p, size_t n, uint32_t realW, uint32_t askedW) {
    GridVerdict v;
    v.ratio = realW ? static_cast<double>(askedW) / realW : 0;
    if (!p || !n) {
        v.kind = GridKind::Unknown;
        return v;
    }
    std::vector<float> a, d1, d1s, dS;
    a.reserve(n);
    d1.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(p[i].a) || !std::isfinite(p[i].b))
            continue;
        a.push_back(p[i].a);
        d1.push_back(std::fabs(p[i].b - p[i].a));
        if (p[i].valid > 0.5f && std::isfinite(p[i].s)) {
            d1s.push_back(std::fabs(p[i].b - p[i].a));
            dS.push_back(std::fabs(p[i].b - p[i].s));
        }
    }
    v.points = a.size();
    v.pointsS = dS.size();
    if (!v.points) {
        v.kind = GridKind::Unknown;
        return v;
    }
    std::sort(a.begin(), a.end());
    v.p5 = a[static_cast<size_t>((a.size() - 1) * 0.05)];
    v.p95 = a[static_cast<size_t>((a.size() - 1) * 0.95)];
    v.contrast = v.p95 - v.p5;
    v.mean1 = trimmed_mean(d1);
    v.mean1s = trimmed_mean(d1s);
    v.meanS = trimmed_mean(dS);
    if (v.contrast < kGridMinContrast) {
        // Low contrast: judged only when 1:1 and squeezed are told apart (relative to A's contrast).
        const bool apart = v.pointsS && v.contrast > 0 && std::fabs(v.meanS - v.mean1s) >= kGridApart * v.contrast;
        if (apart && v.meanS < 0.25 * v.mean1s)
            v.kind = GridKind::Squeezed;
        else if (apart && v.mean1s < 0.25 * v.meanS && v.mean1 <= kGridSame)
            v.kind = GridKind::Same;
        else
            v.kind = GridKind::TooUniform;
    } else if (v.pointsS && v.mean1s > kGridSame && v.meanS < 0.25 * v.mean1s)
        v.kind = GridKind::Squeezed;
    else if (v.mean1 <= kGridSame)
        v.kind = GridKind::Same;
    else
        v.kind = GridKind::Different;
    return v;
}

inline std::string grid_text(const GridVerdict& v) {
    const std::string head = printf_string("A (the eye's depth) spans %.5f..%.5f between its 5th and 95th percentiles "
                                           "(contrast %.5f); B against A 1:1: mean difference (the closest 95%%) %.6f over "
                                           "%zu points; against A squeezed to %.3f of its width: %.6f (1:1 there %.6f, %zu "
                                           "points)",
                                           v.p5, v.p95, v.contrast, v.mean1, v.points, v.ratio, v.meanS, v.mean1s,
                                           v.pointsS);
    switch (v.kind) {
        case GridKind::TooUniform:
            return head + printf_string(" -> not judged: the depth is too uniform at this moment (contrast under %.2f, "
                                        "and 1:1 and squeezed not %.0f%% of it apart)",
                                        kGridMinContrast, kGridApart * 100);
        case GridKind::Squeezed:
            return head + printf_string(" -> the copy is the eye's depth squeezed to %.3f of its width", v.ratio);
        case GridKind::Same: return head + " -> the copy matches the eye's depth 1:1";
        case GridKind::Different: return head + " -> the copy is neither the eye's depth 1:1 nor squeezed";
        default: return "the grid couldn't be read";
    }
}

// The mid-scene check's outcome from its compare (1 PASS, 2 FAIL) and its grid: not judged (0) on a depth too uniform
// to tell, FAIL on a squeezed copy whatever the compare said, else the compare's.
inline int mid_outcome(int compare, GridKind grid) {
    if (grid == GridKind::TooUniform)
        return 0;
    if (grid == GridKind::Squeezed)
        return 2;
    return compare;
}

// ---- The constants dump (0.3.6): size-like values among a constant buffer's words ----

// The sizes a pass's constants are looked through for: the widened texture's real and asked width and height.
struct SizeSet {
    uint32_t realW = 0, askedW = 0, realH = 0, askedH = 0;
};

// Each 32-bit word of `words` (`n`, the first at byte `base` of the buffer) read as a float and as an int32, flagged when
// it equals (within 0.5) the real or asked width, their halves, or the height(s) and their halves; as a float also when
// it is the reciprocal of one of those (within 1e-6) or the ratio real / asked or asked / real (within 1e-5). One entry
// per hit, "; "-joined: "+16 float 4435 = the REAL width", "+24 int 2084 = the height".
inline std::string flag_values(const uint32_t* words, size_t n, uint32_t base, const SizeSet& s) {
    struct Target {
        double value;
        const char* name;
    };
    Target whole[8];
    size_t nw = 0;
    const auto add = [&](double v, const char* name) {
        if (v > 0 && nw < 8)
            whole[nw++] = {v, name};
    };
    add(s.realW, "the REAL width");
    if (s.askedW != s.realW)
        add(s.askedW, "the asked width");
    add(s.realW / 2.0, s.askedW != s.realW ? "half the REAL width" : "half the width");
    if (s.askedW != s.realW)
        add(s.askedW / 2.0, "half the asked width");
    add(s.realH, s.askedH != s.realH ? "the REAL height" : "the height");
    if (s.askedH != s.realH)
        add(s.askedH, "the asked height");
    add(s.realH / 2.0, s.askedH != s.realH ? "half the REAL height" : "half the height");
    if (s.askedH != s.realH)
        add(s.askedH / 2.0, "half the asked height");
    Target ratios[4];
    size_t nr = 0;
    if (s.realW && s.askedW && s.realW != s.askedW) {
        ratios[nr++] = {static_cast<double>(s.realW) / s.askedW, "real / asked width"};
        ratios[nr++] = {static_cast<double>(s.askedW) / s.realW, "asked / real width"};
    }
    if (s.realH && s.askedH && s.realH != s.askedH) {
        ratios[nr++] = {static_cast<double>(s.realH) / s.askedH, "real / asked height"};
        ratios[nr++] = {static_cast<double>(s.askedH) / s.realH, "asked / real height"};
    }
    std::string text;
    const auto hit = [&](uint32_t at, const char* as, const std::string& v, const char* what) {
        text += printf_string("%s+%u %s %s = %s", text.empty() ? "" : "; ", at, as, v.c_str(), what);
    };
    for (size_t i = 0; i < n; ++i) {
        const uint32_t at = base + static_cast<uint32_t>(i * 4);
        float f = 0;
        std::memcpy(&f, &words[i], 4);
        const double v = f;
        if (std::isfinite(v) && std::fabs(v) > 1e-20) {
            for (size_t k = 0; k < nw; ++k) {
                if (std::fabs(v - whole[k].value) <= 0.5)
                    hit(at, "float", printf_string("%g", v), whole[k].name);
                else if (std::fabs(v - 1.0 / whole[k].value) <= 1e-6)
                    hit(at, "float", printf_string("%g", v), (std::string("1 / ") + whole[k].name).c_str());
            }
            for (size_t k = 0; k < nr; ++k)
                if (std::fabs(v - ratios[k].value) <= 1e-5)
                    hit(at, "float", printf_string("%g", v), ratios[k].name);
        }
        const auto iv = static_cast<int32_t>(words[i]);
        if (iv > 0 && iv < (1 << 20))
            for (size_t k = 0; k < nw; ++k)
                if (std::fabs(iv - whole[k].value) <= 0.5)
                    hit(at, "int", printf_string("%d", iv), whole[k].name);
    }
    return text;
}

// ---- Stretch candidates (0.3.6): the squeeze MEASURED on the pass's output ----
//
// A candidate is a plain full-screen draw (3, 4 or 6 vertices, one instance, one viewport 0,0 WxH) in an eye's scene part
// or post into an eye-size single-sampled target, whose pixel shader the service saw made, has no MS-dims mark, and has a
// widened multisampled texture bound. Once (and again on later frames while it can't tell), W0 reads back a grid of
// points right after its draw: B its output at the eye pixel; A the source's eye part there (sample 0 and the samples'
// average; a colour source by its luminance); S the source where a pass that maps its whole width onto the whole REAL
// width reads for that pixel (x' = (x + 0.5) * real / asked, y alike: valid while inside the eye's part). The output may
// be a function of the source rather than a copy (a tone-weighted resolve, a linearised depth): so the GEOMETRY is
// judged, two ways (measure_verdict):
//  - by value (a copy, or near one): the closest 95% of |B - A| over every point at most 5% of A's spread (p95 - p5) and
//    at most 0.2 of |B - S| over the valid points, which itself must exceed 5% (the two geometries told apart): 1:1; the
//    same the other way round over the valid points: squeezed;
//  - else by rank (Spearman's correlation, its absolute value: any monotone function of the source), when A and S don't
//    resemble each other (|rho(A, S)| under 0.9 over the valid points): 1:1 when rho(B, A) is at least 0.9 over every
//    point and over the valid ones and beats rho(B, S) by 0.1; squeezed when rho(B, S) is at least 0.9 and beats
//    rho(B, A) by 0.1; else neither.
// Too few distinct values of A (under 16) or no spread: low contrast (tried again later). Fewer than 64 points: not
// judged.
struct MeasurePoint {
    float a0 = 0, aAvg = 0, s0 = 0, sAvg = 0;  // the source: sample 0 and the average, at 1:1 and squeezed
    float b = 0, valid = 0;                    // the pass's output; whether the squeezed point lies inside the eye
};
enum class Geometry { Undecided = 0, LowContrast = 1, OneToOne = 2, Squeezed = 3, Neither = 4 };
inline const char* geometry_name(Geometry g) {
    switch (g) {
        case Geometry::LowContrast: return "low contrast";
        case Geometry::OneToOne: return "1:1";
        case Geometry::Squeezed: return "SQUEEZED";
        case Geometry::Neither: return "neither 1:1 nor squeezed";
        default: return "not judged";
    }
}
struct MeasureVerdict {
    Geometry kind = Geometry::Undecided;
    bool byRank = false;
    size_t points = 0, pointsS = 0, distinct = 0;
    double spread = 0;
    double d1All = 0, d1 = 0, dS = 0;                 // closest-95% mean |B - A| (every point, valid ones), |B - S|
    double rho1All = 0, rho1 = 0, rhoS = 0, rhoAS = 0;  // |Spearman| (filled when the value route didn't decide)
};
inline constexpr double kMeasureClose = 0.05, kMeasureApart = 0.2;
inline constexpr double kRankMatch = 0.9, kRankGap = 0.1, kRankAlike = 0.9;
inline constexpr size_t kMeasureMinPoints = 64, kMeasureMinDistinct = 16;

// The ranks of `v` (ties: their average rank).
inline std::vector<double> ranks_of(const std::vector<float>& v) {
    std::vector<size_t> order(v.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return v[a] < v[b]; });
    std::vector<double> r(v.size());
    for (size_t i = 0; i < order.size();) {
        size_t j = i;
        while (j + 1 < order.size() && v[order[j + 1]] == v[order[i]])
            ++j;
        const double rank = (static_cast<double>(i) + static_cast<double>(j)) / 2.0;
        for (size_t k = i; k <= j; ++k)
            r[order[k]] = rank;
        i = j + 1;
    }
    return r;
}
// |Pearson| of two equally long series (0 when either is constant).
inline double abs_correlation(const std::vector<double>& x, const std::vector<double>& y) {
    const size_t n = std::min(x.size(), y.size());
    if (n < 2)
        return 0;
    double mx = 0, my = 0;
    for (size_t i = 0; i < n; ++i) {
        mx += x[i];
        my += y[i];
    }
    mx /= n;
    my /= n;
    double sxy = 0, sxx = 0, syy = 0;
    for (size_t i = 0; i < n; ++i) {
        sxy += (x[i] - mx) * (y[i] - my);
        sxx += (x[i] - mx) * (x[i] - mx);
        syy += (y[i] - my) * (y[i] - my);
    }
    return sxx > 0 && syy > 0 ? std::fabs(sxy / std::sqrt(sxx * syy)) : 0;
}

// `sample0`: the source is read for one value a texel (a depth, a single channel): A and S taken as sample 0 or the
// average, whichever fits better; else (colour) the average alone.
inline MeasureVerdict measure_verdict(const MeasurePoint* p, size_t n, bool sample0) {
    MeasureVerdict v;
    std::vector<const MeasurePoint*> all, in;
    for (size_t i = 0; p && i < n; ++i) {
        const MeasurePoint& q = p[i];
        if (!std::isfinite(q.a0) || !std::isfinite(q.aAvg) || !std::isfinite(q.b))
            continue;
        all.push_back(&q);
        if (q.valid > 0.5f && std::isfinite(q.s0) && std::isfinite(q.sAvg))
            in.push_back(&q);
    }
    v.points = all.size();
    v.pointsS = in.size();
    if (v.points < kMeasureMinPoints || v.pointsS < kMeasureMinPoints)
        return v;
    std::vector<float> a;
    a.reserve(all.size());
    for (const MeasurePoint* q : all)
        a.push_back(q->aAvg);
    std::sort(a.begin(), a.end());
    v.distinct = a.empty() ? 0 : 1;
    for (size_t i = 1; i < a.size(); ++i)
        v.distinct += a[i] != a[i - 1] ? 1 : 0;
    const double p5 = a[static_cast<size_t>((a.size() - 1) * 0.05)], p95 = a[static_cast<size_t>((a.size() - 1) * 0.95)];
    v.spread = p95 - p5;
    if (v.distinct < kMeasureMinDistinct || !(v.spread > 0)) {
        v.kind = Geometry::LowContrast;
        return v;
    }
    const int refs = sample0 ? 2 : 1;  // 0: the average, 1: sample 0
    const auto ref_a = [](const MeasurePoint* q, int r) { return r ? q->a0 : q->aAvg; };
    const auto ref_s = [](const MeasurePoint* q, int r) { return r ? q->s0 : q->sAvg; };
    const auto mean_diff = [](const std::vector<const MeasurePoint*>& set, auto&& ref, int r) {
        std::vector<float> d;
        d.reserve(set.size());
        for (const MeasurePoint* q : set)
            d.push_back(std::fabs(q->b - ref(q, r)));
        return trimmed_mean(d);
    };
    v.d1All = v.d1 = v.dS = 1e300;
    for (int r = 0; r < refs; ++r) {
        v.d1All = std::min(v.d1All, mean_diff(all, ref_a, r));
        v.d1 = std::min(v.d1, mean_diff(in, ref_a, r));
        v.dS = std::min(v.dS, mean_diff(in, ref_s, r));
    }
    const double close = kMeasureClose * v.spread;
    if (v.d1All <= close && v.dS > close && v.d1 <= kMeasureApart * v.dS) {
        v.kind = Geometry::OneToOne;
        return v;
    }
    if (v.dS <= close && v.d1 > close && v.dS <= kMeasureApart * v.d1) {
        v.kind = Geometry::Squeezed;
        return v;
    }
    // By rank.
    v.byRank = true;
    const auto series = [](const std::vector<const MeasurePoint*>& set, auto&& f) {
        std::vector<float> s;
        s.reserve(set.size());
        for (const MeasurePoint* q : set)
            s.push_back(f(q));
        return ranks_of(s);
    };
    const std::vector<double> bAll = series(all, [](const MeasurePoint* q) { return q->b; }),
                              bIn = series(in, [](const MeasurePoint* q) { return q->b; });
    for (int r = 0; r < refs; ++r) {
        const std::vector<double> aAll = series(all, [&](const MeasurePoint* q) { return ref_a(q, r); }),
                                  aIn = series(in, [&](const MeasurePoint* q) { return ref_a(q, r); }),
                                  sIn = series(in, [&](const MeasurePoint* q) { return ref_s(q, r); });
        v.rho1All = std::max(v.rho1All, abs_correlation(bAll, aAll));
        v.rho1 = std::max(v.rho1, abs_correlation(bIn, aIn));
        v.rhoS = std::max(v.rhoS, abs_correlation(bIn, sIn));
        if (r == 0)
            v.rhoAS = abs_correlation(aIn, sIn);
    }
    if (v.rhoAS >= kRankAlike)
        v.kind = Geometry::Undecided;  // the 1:1 and squeezed pictures alike here: can't tell
    else if (v.rho1All >= kRankMatch && v.rho1 >= kRankMatch && v.rho1 - v.rhoS >= kRankGap)
        v.kind = Geometry::OneToOne;
    else if (v.rhoS >= kRankMatch && v.rhoS - v.rho1 >= kRankGap)
        v.kind = Geometry::Squeezed;
    else
        v.kind = Geometry::Neither;
    return v;
}

inline std::string measure_text(const MeasureVerdict& v) {
    if (v.points < kMeasureMinPoints || v.pointsS < kMeasureMinPoints)
        return printf_string("%zu points (%zu inside the squeezed reach): too few to judge", v.points, v.pointsS);
    std::string s = printf_string("%zu points (%zu inside the squeezed reach), A spans %.6g (p5..p95), %zu distinct", v.points,
                                  v.pointsS, v.spread, v.distinct);
    if (v.kind == Geometry::LowContrast)
        return s + printf_string(" -> low contrast (under %zu distinct values or no spread): tried again later",
                                 kMeasureMinDistinct);
    s += printf_string("; by value |B - A| %.6g (every point) / %.6g, |B - S| %.6g (5%% of the spread: %.6g)", v.d1All,
                       v.d1, v.dS, kMeasureClose * v.spread);
    if (v.byRank)
        s += printf_string("; by rank rho(B, A) %.3f (every point) / %.3f, rho(B, S) %.3f, rho(A, S) %.3f", v.rho1All, v.rho1,
                           v.rhoS, v.rhoAS);
    s += printf_string(" -> %s%s", geometry_name(v.kind),
                       v.kind == Geometry::Undecided ? " (the 1:1 and squeezed pictures alike here)"
                       : v.kind == Geometry::OneToOne || v.kind == Geometry::Squeezed
                           ? (v.byRank ? " (by rank)" : " (by value)")
                           : "");
    return s;
}

// A candidate's state: Undecided (left as it is) -> Fine (1:1: never touched again) | Stretched (squeezed: the stretched
// copy bound for its draws, verifying) -> Verified (1:1 with the stretch) | Reverted (still not 1:1: the stretch off
// again, CHECK). Low contrast or a draw that can't be told is tried again after kStretchRetryFrames, at most
// kStretchMaxTries times per state (then it stays Undecided, or Stretched unverified: both CHECK).
//
// 0.3.7 (ac_sample_scale): a candidate whose every widened source sits at a register its pixel shader samples through a
// plain Texture2D declaration (the service's kMultiViewSampleScaleRegisters) and that has a sample-scale twin goes
// Undecided -> Rescaled (squeezed: the twin bound, the UV scaled to the eye's part, no copy; verifying) -> RescaleVerified
// (1:1 with the twin) | Stretched (still not 1:1: the stretch takes over, verified as above). A candidate whose widened
// sources are all at registers its pixel shader doesn't declare (kMultiViewShaderResources) is NotRead: nothing reads
// them, never measured (a copy of a source declares it).
enum class StretchState {
    Undecided = 0, Fine = 1, Stretched = 2, Verified = 3, Reverted = 4, Rescaled = 5, RescaleVerified = 6, NotRead = 7
};
inline const char* stretch_state_name(StretchState s) {
    switch (s) {
        case StretchState::Fine: return "FINE (1:1, untouched)";
        case StretchState::Stretched: return "STRETCHED (verifying)";
        case StretchState::Verified: return "STRETCHED (verified 1:1)";
        case StretchState::Reverted: return "REVERTED (the stretch didn't correct it: CHECK)";
        case StretchState::Rescaled: return "RESCALED (its sample-scale twin, verifying)";
        case StretchState::RescaleVerified: return "RESCALED (its sample-scale twin, verified 1:1)";
        case StretchState::NotRead: return "NOT READ (its pixel shader doesn't declare the widened source: fine)";
        default: return "undecided (left as it is)";
    }
}
inline constexpr uint32_t kStretchMaxTries = 20, kStretchRetryFrames = 30;
// The next state after a measure that judged `g`; `tries` the tries in this state so far, this one counted. `retry`: try
// again later; `gaveUp`: the tries are spent. `rescalable`: the candidate's twin can repair it (squeezed -> Rescaled).
inline StretchState stretch_next(StretchState s, Geometry g, uint32_t tries, bool& retry, bool& gaveUp,
                                 bool rescalable = false) {
    retry = gaveUp = false;
    if (s == StretchState::Undecided) {
        if (g == Geometry::OneToOne)
            return StretchState::Fine;
        if (g == Geometry::Squeezed)
            return rescalable ? StretchState::Rescaled : StretchState::Stretched;
    } else if (s == StretchState::Rescaled) {
        if (g == Geometry::OneToOne)
            return StretchState::RescaleVerified;
        if (g == Geometry::Squeezed || g == Geometry::Neither)
            return StretchState::Stretched;  // the fallback: the stretch, measured again
    } else if (s == StretchState::Stretched) {
        if (g == Geometry::OneToOne)
            return StretchState::Verified;
        if (g == Geometry::Squeezed || g == Geometry::Neither)
            return StretchState::Reverted;
    } else {
        return s;
    }
    (tries < kStretchMaxTries ? retry : gaveUp) = true;
    return s;
}

// ---- The verdict ----

struct W0Tally {
    uint64_t texturesWidened = 0, extraBytes = 0;
    bool sceneWidened = false, depthWidened = false;  // the scene target and depth the tracker sees
    uint64_t sceneFrames = 0;
    uint64_t sceneViewports = 0, sceneViewportsOther = 0;  // the eyes' scene passes' viewports at their first draw
    uint64_t dimsDraws = 0;           // draws swapped to the MS-dims twin
    uint64_t unhandled = 0;           // draws with a widened texture bound where a shader asks its size, no twin
    uint64_t sceneDraws = 0, sceneDrawsVsTwin = 0;  // in the sampled frames
    uint64_t resolvesWidened = 0;     // ResolveSubresource with a widened texture on either side
    // The game's copies and resolves with a widened texture on either side: through with matching sizes (or refused by
    // D3D11 at any size), replaced by W0's own, and failed (dropped by D3D11 because of the widening: W0 couldn't or
    // didn't do them).
    uint64_t copiesThrough = 0, copiesReplaced = 0, copiesFailed = 0;
    bool cameraRead = false;
    float cameraScreen[2] = {};       // cbCamera's screen size (+224)
    uint32_t offeredW = 0, offeredH = 0;
    // Pixel shaders the core never saw made that read a widened multisampled texture (W0's asked-size copies).
    uint64_t unseenReaders = 0;       // distinct shaders
    uint64_t copies = 0;              // copies made
    uint64_t copiesSkipped = 0;       // reads of a view that can't be copied (a stencil plane, an integer format)
    uint64_t notCopied = 0;           // reads left as they are (ac_unseen_copy 0)
    // The self-checks (each 0 not checked, 1 PASS, 2 FAIL): the post's depth copy, the mid-scene one (the soft
    // particles'), and the negative control (the mid-scene draw again without what W0 changed: 1 when it FAILS, as it
    // must for the check to tell a squeezed copy).
    int postCheck = 0, midCheck = 0, negativeCheck = 0;
    // Stretch candidates (0.3.6, ac_stretch_measure): judged 1:1 (left alone), squeezed and verified 1:1 with the
    // stretch, not judged yet (or stretched, not verified yet), and squeezed but not corrected by it (the stretch off).
    uint64_t stretchFine = 0, stretchVerified = 0, stretchUndecided = 0, stretchReverted = 0;
    // 0.3.7: verified 1:1 with the sample-scale twin, and not read (their widened sources undeclared): both pass.
    uint64_t stretchRescaled = 0, stretchNotRead = 0;
};

inline const char* check_word(int outcome) {
    return outcome == 1 ? "PASS" : outcome == 2 ? "FAIL" : "not checked";
}

// "W0: N textures widened (+X MB), eye viewports stock, dims twin on K draws a frame, 0 unhandled size readers, unseen
// readers U (copies C a frame), twins V% of scene draws -> PASS (post copy, mid-scene copy)" or "-> CHECK (what failed;
// checks: post copy PASS, mid-scene copy FAIL)". PASS needs both depth-copy checks to pass.
inline std::string w0_verdict(const W0Tally& t, bool& pass) {
    std::string failed;
    const auto fail = [&](const std::string& why) { failed += (failed.empty() ? "" : "; ") + why; };
    if (!t.texturesWidened || !t.sceneWidened || !t.depthWidened)
        fail(!t.texturesWidened ? "nothing widened" : "the eye's scene target or depth isn't widened (made before the rule, "
                                                      "or on a device not hooked)");
    if (t.sceneViewportsOther)
        fail(printf_string("%llu eye-scene viewports not 0,0 %ux%u", static_cast<unsigned long long>(t.sceneViewportsOther),
                           t.offeredW, t.offeredH));
    if (t.unhandled)
        fail(printf_string("%llu draws read a widened texture's size without a twin",
                           static_cast<unsigned long long>(t.unhandled)));
    if (t.copiesFailed)
        fail(printf_string("%llu copies or resolves on a widened texture dropped (neither through with matching sizes "
                           "nor replaced: the \"copy:\" lines say which)",
                           static_cast<unsigned long long>(t.copiesFailed)));
    const double twins = t.sceneDraws ? 100.0 * t.sceneDrawsVsTwin / t.sceneDraws : 0.0;
    if (t.sceneDraws && twins < 90.0)
        fail(printf_string("vertex twins on %.1f%% of scene draws (the device not hooked from its creation?)", twins));
    if (t.cameraRead && (std::fabs(t.cameraScreen[0] - static_cast<float>(t.offeredW)) > 0.5f ||
                         std::fabs(t.cameraScreen[1] - static_cast<float>(t.offeredH)) > 0.5f))
        fail(printf_string("cbCamera's screen %gx%g, not the offered %ux%u", t.cameraScreen[0], t.cameraScreen[1],
                           t.offeredW, t.offeredH));
    if (t.notCopied)
        fail(printf_string("%llu reads of a widened texture by shaders the core never saw made left as they are "
                           "(ac_unseen_copy 0)",
                           static_cast<unsigned long long>(t.notCopied)));
    if (t.copiesSkipped)
        fail(printf_string("%llu reads of a widened texture by shaders the core never saw made not copied (a view W0 "
                           "can't copy)",
                           static_cast<unsigned long long>(t.copiesSkipped)));
    if (t.postCheck != 1)
        fail(std::string("the post's depth copy ") + (t.postCheck == 2 ? "isn't the eye's depth" : "wasn't checked"));
    if (t.midCheck != 1)
        fail(std::string("the mid-scene depth copy ") + (t.midCheck == 2 ? "isn't the eye's depth" : "wasn't checked"));
    if (t.stretchUndecided)
        fail(printf_string("%llu stretch candidates not judged yet (or stretched, not verified): the \"stretch candidate\" "
                           "lines say why",
                           static_cast<unsigned long long>(t.stretchUndecided)));
    if (t.stretchReverted)
        fail(printf_string("%llu stretch candidates squeezed and not corrected by the stretch (\"stretch did not "
                           "correct\")",
                           static_cast<unsigned long long>(t.stretchReverted)));
    pass = failed.empty();
    const uint64_t candidates = t.stretchFine + t.stretchVerified + t.stretchUndecided + t.stretchReverted +
                                t.stretchRescaled + t.stretchNotRead;
    // 0.3.7's kinds only when there are any (the line as 0.3.6 wrote it otherwise).
    const std::string extra =
        t.stretchRescaled || t.stretchNotRead
            ? printf_string(" / %llu rescaled / %llu not read", static_cast<unsigned long long>(t.stretchRescaled),
                            static_cast<unsigned long long>(t.stretchNotRead))
            : std::string();
    const std::string stretch =
        candidates ? printf_string(", stretch candidates %llu fine / %llu stretched / %llu undecided / %llu reverted%s",
                                   static_cast<unsigned long long>(t.stretchFine),
                                   static_cast<unsigned long long>(t.stretchVerified),
                                   static_cast<unsigned long long>(t.stretchUndecided),
                                   static_cast<unsigned long long>(t.stretchReverted), extra.c_str())
                   : std::string();
    const double perFrame = t.sceneFrames ? static_cast<double>(t.dimsDraws) / t.sceneFrames : 0.0;
    const double copiesPerFrame = t.sceneFrames ? static_cast<double>(t.copies) / t.sceneFrames : 0.0;
    const std::string negative = t.negativeCheck == 1   ? ", negative control FAIL as it must"
                                 : t.negativeCheck == 2 ? ", negative control PASSED (the check can't tell a squeezed "
                                                          "copy at that frame)"
                                                        : "";
    return printf_string("W0: %llu textures widened (+%.1f MB), eye viewports %s, dims twin on %.2f draws a frame, %llu "
                         "unhandled size readers, unseen readers %llu (copies %.2f a frame), twins %.1f%% of scene draws, "
                         "the game's copies and resolves on widened textures %llu through / %llu replaced / %llu dropped"
                         "%s -> %s",
                         static_cast<unsigned long long>(t.texturesWidened), t.extraBytes / (1024.0 * 1024.0),
                         t.sceneViewportsOther ? "NOT stock" : "stock", perFrame,
                         static_cast<unsigned long long>(t.unhandled), static_cast<unsigned long long>(t.unseenReaders),
                         copiesPerFrame, twins, static_cast<unsigned long long>(t.copiesThrough),
                         static_cast<unsigned long long>(t.copiesReplaced),
                         static_cast<unsigned long long>(t.copiesFailed), stretch.c_str(),
                         pass ? ("PASS (post copy, mid-scene copy" + negative + ")").c_str()
                              : ("CHECK (" + failed + "; checks: post copy " + check_word(t.postCheck) +
                                 ", mid-scene copy " + check_word(t.midCheck) + negative + ")")
                                    .c_str());
}

}  // namespace acmod
