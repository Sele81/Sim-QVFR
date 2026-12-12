// Assetto Corsa's mod: W3's pure parts, no Direct3D (the tests run them alone). Built with the SDK alone.
//
// W3 (`ac_w3`, on top of W2): the focus box follows the core's box every frame (the gaze with eye tracking, else the
// core's centre, converged by the scene depth through the SDK's fixation reader), the box the scene is drawn with being
// the box composed for that frame (taken once per frame, before the first eye's scene part, for both eyes); the focus
// view's pixel size follows the headset menu live (focus_percent, focus_height_percent, focus_density) inside a room
// sized once per session; and the self-checks measure what a player would see (W3's compare: the colour difference at
// the eye's density, low-passed, in 8-bit steps, and the step across the box's edge).
//
// The room. The multisampled scene targets are widened when the game makes them, once: the room can't follow the menu.
// It is sized for the largest focus view the headset menu allows on this player's headset (focus_density 400% x
// focus_percent 100% of the native eye: 4x the native eye's width), capped by Direct3D 11's largest texture (16384) and
// by a VRAM cap (`ac_w3_room_mb`; unset: 1/32 of the GPU's own memory, 256 to 1024 MiB), never below what the launch's
// focus view needs. The room's height stays what the launch needs (the eye's height unless the launch's focus view is
// taller): a focus view taller than that waits for the next race start. A live size that doesn't fit is drawn at the
// largest density that does, the box kept (the clamp, logged once a size).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "mod_w0_logic.h"
#include "mod_w2_logic.h"

namespace acmod {

// ---- Settings ----

struct W3Settings {
    bool on = true;          // ac_w3 (0.9.0: on by default; 0 ini only): W2 with the box following, live sizes
    bool follow = true;      // ac_w3_follow (live): the box where the core puts it; 0: fixed on each eye's view axis
    uint32_t roomCapMiB = 0; // ac_w3_room_mb (ini only): the room's VRAM cap; 0: automatic (w3_auto_cap_mib)
    bool boxAtEye = true;    // ac_w3_box_at_eye (ini only, 0.8.1; 0.9.0 default 1): a locate newer than the frame's box
                             // at the first eye's scene start takes the box again there (both eyes still one box; the
                             // 0.8.1 run: the box's locate 16.9 ms old there, the latest 0.73 ms); 0: as 0.8.0
    static constexpr uint32_t kMinCapMiB = 64, kMaxCapMiB = 4096;
};

inline W3Settings w3_settings(int on, int follow = -1, long long roomCapMiB = -1, int boxAtEye = -1) {
    W3Settings s;
    if (boxAtEye >= 0)
        s.boxAtEye = boxAtEye != 0;
    if (on >= 0)
        s.on = on != 0;
    if (follow >= 0)
        s.follow = follow != 0;
    if (roomCapMiB > 0)
        s.roomCapMiB = static_cast<uint32_t>(
            std::clamp<long long>(roomCapMiB, W3Settings::kMinCapMiB, W3Settings::kMaxCapMiB));
    return s;
}

// ---- The box's latency (0.8.1) ----

// Where the stereo xrLocateViews calls fall in a frame (each one gives the core's gaze/box: w2_set_gaze), and how old the
// box is when the first eye's scene starts drawing with it. The box is taken at the frame's first call W0 sees (before
// the shadows, the mirror and the cube map), from the latest locate then; OpenComposite locates twice a frame (the W5
// run: calls 3 and 4 at the same display time, one in the game's space, one in VIEW space: its eye-to-head poses).
struct W3Latency {
    uint64_t frames = 0;             // frames whose first eye started with a box
    uint64_t boxToEye0 = 0;          // locates between the box's take and the first eye's scene start
    uint64_t eye0ToEye1 = 0;         // between the two eyes' scene starts
    uint64_t afterEye1 = 0;          // from the second eye's start to the next frame's take
    uint64_t newerAtEye0 = 0;        // frames with a newer locate at the first eye's start than the box's
    uint64_t retaken = 0;            // of those, the box taken again there (ac_w3_box_at_eye)
    double boxAgeMs = 0;             // the box's locate to the first eye's scene start (as drawn), summed
    double latestAgeMs = 0;          // the latest locate then to that start (what a box taken there would be), summed
    double takeToEye0Ms = 0;         // the take to the first eye's start, summed
    uint64_t timed = 0;              // frames with both times known
};

inline std::string w3_latency_text(const W3Latency& l) {
    if (!l.frames)
        return "the box's latency: no frame timed yet";
    const double f = static_cast<double>(l.frames), t = l.timed ? static_cast<double>(l.timed) : 1.0;
    return printf_string(
        "the box's latency (%llu frames): stereo locates a frame %.2f between the box's take and the first eye's scene "
        "start, %.2f between the eyes, %.2f after the second eye's start; the box's locate %.2f ms old at the first eye's "
        "scene start (the take %.2f ms before it), the latest locate there %.2f ms old (newer than the box's in %llu "
        "frames; taken again there in %llu, ac_w3_box_at_eye)",
        static_cast<unsigned long long>(l.frames), static_cast<double>(l.boxToEye0) / f,
        static_cast<double>(l.eye0ToEye1) / f, static_cast<double>(l.afterEye1) / f, l.boxAgeMs / t, l.takeToEye0Ms / t,
        l.latestAgeMs / t, static_cast<unsigned long long>(l.newerAtEye0), static_cast<unsigned long long>(l.retaken));
}

// ---- The room ----

// The widened textures' bytes per pixel of room, all of them together, as measured in the W2 headset run
// (session-20261208-155817: two R16G16B16A16_FLOAT x4 colour targets 32 + 32, the R32 x4 depth 16, CSP's R8 x4 4).
inline constexpr double kW3BytesPerRoomPixel = 84.0;
// The headset menu's largest focus view, of the native eye each way: focus_density 400% x focus_percent 100%.
inline constexpr double kW3MenuMaxFocus = 4.0;
inline constexpr uint32_t kW3D3D11MaxSize = 16384;  // D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION
inline constexpr uint32_t kW3AutoCapMinMiB = 256, kW3AutoCapMaxMiB = 1024, kW3AutoCapShare = 32;

// The automatic VRAM cap: 1/32 of the GPU's own memory, 256 to 1024 MiB (none known: the least).
inline uint32_t w3_auto_cap_mib(uint64_t dedicatedBytes) {
    const uint64_t mib = dedicatedBytes / (1024ull * 1024ull) / kW3AutoCapShare;
    return static_cast<uint32_t>(std::clamp<uint64_t>(mib, kW3AutoCapMinMiB, kW3AutoCapMaxMiB));
}

struct W3Room {
    uint32_t width = 0, height = 0;       // pixels added across and down
    uint32_t launchW = 0, launchH = 0;    // the launch's focus view
    uint32_t needW = 0;                   // the room the launch's focus view needs (with the margin)
    uint32_t menuMaxW = 0, menuMaxH = 0;  // the headset menu's largest focus view at this eye
    uint32_t maxFocusW = 0, maxFocusH = 0;  // the largest focus view the room holds
    double nativeW = 0, nativeH = 0;
    double capMiB = 0, costMiB = 0;       // the cap, and the room's cost at kW3BytesPerRoomPixel
    const char* bound = "";               // what set the width
};

inline uint32_t align_down(uint32_t v, uint32_t a) { return v / a * a; }

// The room beside an eye of `eyeW` x `eyeH` (the offered size) for the launch's layout `l`, within `capMiB`.
inline W3Room w3_room(uint32_t eyeW, uint32_t eyeH, const LayoutScales& l, double capMiB) {
    W3Room r;
    const Room base = room_for(eyeW, eyeH, l, 0);
    r.launchW = base.focusW;
    r.launchH = base.focusH;
    r.needW = base.width;
    r.height = base.height;
    r.capMiB = capMiB;
    r.nativeW = l.outer > 0 && l.cropWidth > 0 ? eyeW / (l.outer * l.cropWidth) : 0;
    r.nativeH = l.outer > 0 && l.cropHeight > 0 ? eyeH / (l.outer * l.cropHeight) : 0;
    r.menuMaxW = static_cast<uint32_t>(std::ceil(r.nativeW * kW3MenuMaxFocus - 1e-6));
    r.menuMaxH = static_cast<uint32_t>(std::ceil(r.nativeH * kW3MenuMaxFocus - 1e-6));
    const uint64_t htot = static_cast<uint64_t>(eyeH) + r.height;
    const uint32_t want = align_up(r.menuMaxW + kRoomMargin, kRoomAlign);
    const double allowed = capMiB * 1048576.0 / kW3BytesPerRoomPixel;  // pixels of room
    const double fixed = static_cast<double>(eyeW) * r.height;           // the taller part beside the eye
    const uint32_t capW = allowed > fixed && htot
                              ? align_down(static_cast<uint32_t>(std::min(1e9, (allowed - fixed) / static_cast<double>(htot))),
                                           kRoomAlign)
                              : 0;
    const uint32_t d3dW = eyeW < kW3D3D11MaxSize ? align_down(kW3D3D11MaxSize - eyeW, kRoomAlign) : 0;
    r.width = want;
    r.bound = "the headset menu's largest focus view";
    if (capW < r.width) {
        r.width = capW;
        r.bound = "the VRAM cap";
    }
    if (d3dW < r.width) {
        r.width = d3dW;
        r.bound = "Direct3D 11's largest texture (16384)";
    }
    if (r.width < r.needW) {
        r.width = r.needW;
        r.bound = "the launch's focus view (it needs more than the cap)";
    }
    r.maxFocusW = r.width > kRoomMargin ? r.width - kRoomMargin : 0;
    r.maxFocusH = static_cast<uint32_t>(htot);
    r.costMiB = kW3BytesPerRoomPixel *
                (static_cast<double>(r.width) * static_cast<double>(htot) + fixed) / 1048576.0;
    return r;
}

// ---- The live focus size ----

struct W3Focus {
    uint32_t w = 0, h = 0;          // drawn
    uint32_t wantW = 0, wantH = 0;  // asked (the native eye x the live focus scales)
    double scale = 1;               // w / wantW (the density kept, < 1 when clamped)
    bool clamped = false;
};

// The focus view's pixel size for the live focus scales (of the native eye: focus_percent x focus_density), at most
// `maxW` x `maxH` (the room's): larger, scaled down evenly (the box kept, the density lowered).
inline W3Focus w3_focus_size(double nativeW, double nativeH, double focus, double focusHeight, uint32_t maxW, uint32_t maxH) {
    W3Focus f;
    const double fh = focusHeight > 0 ? focusHeight : focus;
    f.wantW = static_cast<uint32_t>(std::max(8.0, std::ceil(nativeW * focus - 1e-6)));
    f.wantH = static_cast<uint32_t>(std::max(8.0, std::ceil(nativeH * fh - 1e-6)));
    double s = 1;
    if (maxW && f.wantW > maxW)
        s = std::min(s, static_cast<double>(maxW) / f.wantW);
    if (maxH && f.wantH > maxH)
        s = std::min(s, static_cast<double>(maxH) / f.wantH);
    f.clamped = s < 1;
    f.scale = s;
    f.w = f.clamped ? std::max<uint32_t>(8, static_cast<uint32_t>(std::floor(f.wantW * s))) : f.wantW;
    f.h = f.clamped ? std::max<uint32_t>(8, static_cast<uint32_t>(std::floor(f.wantH * s))) : f.wantH;
    if (maxW)
        f.w = std::min(f.w, maxW);
    if (maxH)
        f.h = std::min(f.h, maxH);
    return f;
}

// The angle between two box centres (tangents x right, y up off the eye's axis), in degrees.
inline double w3_angle_deg(const float (&a)[2], const float (&b)[2]) {
    const double ax = a[0], ay = a[1], bx = b[0], by = b[1];
    const double dot = ax * bx + ay * by + 1.0;
    const double na = std::sqrt(ax * ax + ay * ay + 1.0), nb = std::sqrt(bx * bx + by * by + 1.0);
    const double c = std::clamp(dot / (na * nb), -1.0, 1.0);
    return std::acos(c) * 57.29577951308232;
}

// ---- W3's compare: what the player would see ----

// One cell of the measure's grid: `kW3Cell` x `kW3Cell` pixels of the eye's screen (the eye's density, low-passed by the
// cell): A the eye's picture there, B the focus picture's over the same part of the screen (resampled to the cell), each
// RGB as displayed (0..1, 8-bit encoded) and valid (1) or not (0: off the eye; B outside the focus rectangle).
inline constexpr uint32_t kW3Cell = 4;
struct W3Cell {
    float a[3];
    float av;
    float b[3];
    float bv;
};
static_assert(sizeof(W3Cell) == 32, "two RGBA32F texels");

// The rule (8-bit steps). The focus picture against the eye's final: interior cells (both valid, not on the box's rim)
// mean and 95th percentile of each cell's largest channel difference; the seam, at the box's edge: the focus picture's
// rim cells against the periphery at the same place (what the eye shows there, continuing past the edge: the jump a player
// sees), and the rim's signed offset (the focus picture brighter or darker than the eye at its edge). Logged with them,
// not judged: the step from the rim to the periphery just outside and the eye's own step there (on a steep gradient the
// difference of those two understates a seam; the rim against the eye at the same place doesn't).
inline constexpr double kW3FocusMean = 4.0, kW3FocusP95 = 14.0;
inline constexpr double kW3Seam = 4.0, kW3RimOffset = 3.0;
// 0.8.0, the focus compare's 95th percentile told detail from look: each interior cell's difference less a fifth of the
// EYE picture's own local contrast there (the range of its 3 x 3 cells round it, largest channel), never below 0. Fine
// detail at twice the density (a fence mesh, a carbon weave, alpha-tested wires a mip level finer) changes a cell's
// coverage, so its difference scales with the contrast of the detail; a wrong look (a seam, an offset, a block drawn in
// the wrong place) doesn't, and smooth areas (sky, road, panels) keep their tolerance near 0. The mean, the rim, the
// seam and the scene compare are unchanged. Measured on the W4 run's failing frame 2325 (fence mesh, carbon weave): the
// raw 95th percentile 20.4 / 24.0 (saved pair re-scored), this one 2.7 / 3.4.
// 0.8.1, the focus compare's mean told detail from look the same way (the mean of those differences, the raw mean
// logged beside it): the W5 run's one failing frame (4875, NVIDIA's frames, view 0: trees, a gravel trap and a glove's
// fabric) had a raw mean 4.02 over 4.0 with its 95th percentile beyond detail 5.07, the rim 2.55 (offset -0.06), the
// replay check 0.00 and the room's scene colour 1.13: the same look at twice the density. The saved pair re-scored: raw
// mean 4.55, beyond detail 0.96; 81% of the raw sum from cells over the median local contrast; smooth cells (contrast
// under 10) 0.54; signed offset -0.30. A wrong look still fails: an exposure jump or a misplaced block on a smooth part
// isn't detail, and on a textured part the rim offset and the 95th percentile beyond detail still catch it. What the
// allowance can hide (a smooth gradient counts as local contrast too, so a uniform exposure step there shrinks beyond
// detail) the interior's signed offset keeps: the box's cells' mean signed difference, the largest channel's, at most
// the mean's own limit (kW3InteriorOffset): finer detail moves coverage both ways (frame 4875: -0.44 / -0.30 / -0.15;
// the W4 run's fence frame 2325: -2.81 at worst), a look fault (exposure, tone, a colour cast) one way.
inline constexpr double kW3DetailShare = 0.2;
inline constexpr double kW3InteriorOffset = 4.0;
// 0.9.0, the focus picture "a few steps darker" on high-contrast views (the 0.8.1 run's frame 2175: the interior's
// offset -2.10, the rim 4.24 off the periphery with its offset -2.95 -> a SEAM; frame 2325 of the W4 run: -2.81). Measured
// (reports\ac-focus-darker.md): the scene itself is NOT darker (the room vs the eye's scene colour in linear light, the
// W2 compares of that run: median x1.004, x1.018 at frame 2175); the replay is exact (0.00); the focus picture is darker in
// linear light (median x0.989, x0.977 at 2175) only through the post's non-linearity (the tone-weighted resolve, sRGB, the
// tone curve, gamma: all concave) acting on the detail the focus view resolves inside an eye pixel; the saved pairs: the
// cells under 10 steps of the eye's local contrast (27-33% of the box) +0.03 / -0.04 / -0.06 / +0.31 off, the median
// cell -0.02 / -0.05 / -0.08 / +0.02, 87-100% of the signed sum from the cells over the median contrast; averaging the
// cells in display values instead of linear light moves it by -0.5 to +0.5 only. So it is the same physical picture at a
// higher density (as a native-resolution render would show), not a look fault. The judge now measures it so:
//  - each cell averaged in LINEAR light (the 8-bit pictures decoded, averaged, re-encoded: what the eye integrates);
//  - the interior's offset judged is the look's: the interquartile mean (the middle half) of the cells' signed
//    differences, largest channel (a look fault, an exposure, tone or colour cast, moves every cell: the middle half moves
//    with it; detail at the focus density moves the high-contrast tail only), the mean signed kept in the line;
//  - the seam judged beyond detail, as the interior's mean and 95th percentile already are (each rim cell's difference
//    less kW3DetailShare x the eye's local contrast there), its offset the rim pairs' interquartile mean; the raw rim and
//    its mean offset kept in the line.
// The limits are unchanged (4.0 / 4.0 / 3.0). The saved pairs re-scored (2175, 2325 x2, 4875): look offsets -0.15 / -0.27
// / -0.35 / +0.09, rim beyond detail 0.90 / 0.33 / 0.17 / 0.69, rim look offsets -0.06 / -0.02 / -0.13 / +0.01: PASS; the
// same pairs with the focus picture made 3-5% darker or brighter (an exposure fault) still FAIL in 11 of 16 (the mean
// offset rule before: 11 of 16).
inline constexpr double kW3Quartile = 0.25;  // the interquartile mean drops this share each side
// The room's scene colour against the eye's, before any post (both tone mapped simply, x / (1 + x), sRGB-encoded): the
// same camera at another density, so tighter.
inline constexpr double kW3SceneMean = 3.0, kW3SceneP95 = 12.0;
inline constexpr size_t kW3MinCells = 64, kW3MinRimPairs = 32;

struct W3Measure {
    size_t cells = 0;
    double mean = 0, p95 = 0, worst = 0;
    bool seamMeasured = false;
    size_t rimPairs = 0;
    double seam = 0, eyeStep = 0, seamExcess = 0, rimOffset = 0;
    double rimDiff = 0;  // the seam judged: the rim against the eye at the same place, mean of the largest channel
    // 0.8.0: the 95th percentile of each interior cell's difference less kW3DetailShare x the eye's local contrast (the
    // focus compare's p95 rule), and the median of that contrast (8-bit steps).
    double p95Detail = 0, contrastP50 = 0;
    double meanDetail = 0;  // 0.8.1: the mean of those differences (the focus compare's mean rule)
    double offset = 0;      // 0.8.1: the interior cells' mean signed difference (B - A), the largest channel's (logged)
    // 0.9.0 (kW3Quartile's note): the look's offsets, judged; the seam beyond detail, judged; and for the log, the share of
    // the signed sum from the cells over the median contrast and B / A of the linear-light luminance over the interior.
    double lookOffset = 0;  // the interior cells' interquartile mean signed difference, the largest channel's
    double rimDetail = 0;   // the rim against the eye at the same place less kW3DetailShare x the eye's local contrast
    double rimLook = 0;     // the rim pairs' interquartile mean signed difference (channels averaged)
    double detailShare = 0; // of the interior's signed sum, the part from cells at or over the median contrast (0..1+)
    double linearRatio = 0; // B / A, the interior's linear-light luminance (0: not measured)
};

// The interquartile mean: the mean of the middle half (kW3Quartile each side dropped) of `v` (sorted here).
inline double w3_iqm(std::vector<double>& v) {
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    const size_t drop = static_cast<size_t>(static_cast<double>(v.size()) * kW3Quartile);
    double s = 0;
    size_t n = 0;
    for (size_t i = drop; i + drop < v.size(); ++i, ++n)
        s += v[i];
    return n ? s / static_cast<double>(n) : 0;
}

// A cell's value back to linear light: the 8-bit pictures' cells are sRGB-encoded (`hdr` false); the scene colour's are
// tone mapped x / (1 + x) and sRGB-encoded (`hdr` true).
inline double w3_linear(float v, bool hdr) {
    const double c = std::clamp(static_cast<double>(v), 0.0, 1.0);
    const double y = c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    return hdr ? (y < 0.999999 ? y / (1.0 - y) : 1e6) : y;
}

// The eye picture's local contrast at cell (x, y): the range of A over its valid 3 x 3 cells, largest channel, 8-bit steps.
inline double w3_local_contrast(const W3Cell* g, uint32_t gw, uint32_t gh, int x, int y) {
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    bool any = false;
    for (int j = y - 1; j <= y + 1; ++j)
        for (int i = x - 1; i <= x + 1; ++i) {
            if (i < 0 || j < 0 || i >= static_cast<int>(gw) || j >= static_cast<int>(gh))
                continue;
            const W3Cell& c = g[static_cast<size_t>(j) * gw + i];
            if (!(c.av > 0.5f))
                continue;
            any = true;
            for (int k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], c.a[k]);
                hi[k] = std::max(hi[k], c.a[k]);
            }
        }
    if (!any)
        return 0;
    return 255.0 * std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
}

inline double w3_max_diff(const float (&x)[3], const float (&y)[3]) {
    return 255.0 * std::max({std::fabs(x[0] - y[0]), std::fabs(x[1] - y[1]), std::fabs(x[2] - y[2])});
}

inline W3Measure w3_measure(const W3Cell* g, uint32_t gw, uint32_t gh, bool seam) {
    W3Measure m;
    if (!g || !gw || !gh)
        return m;
    const auto at = [&](int x, int y) -> const W3Cell* {
        return x < 0 || y < 0 || x >= static_cast<int>(gw) || y >= static_cast<int>(gh) ? nullptr
                                                                                         : &g[static_cast<size_t>(y) * gw + x];
    };
    const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
    std::vector<double> d, detail, contrast, signedCh[3], rimSigned;
    d.reserve(static_cast<size_t>(gw) * gh);
    detail.reserve(static_cast<size_t>(gw) * gh);
    contrast.reserve(static_cast<size_t>(gw) * gh);
    double seamSum = 0, eyeSum = 0, offSum = 0, rimSum = 0, rimDetailSum = 0, signedSum[3] = {0, 0, 0};
    double linA = 0, linB = 0;
    const bool hdr = !seam;  // the scene compare's cells are tone mapped HDR; the focus compares' 8-bit pictures
    for (int y = 0; y < static_cast<int>(gh); ++y)
        for (int x = 0; x < static_cast<int>(gw); ++x) {
            const W3Cell& c = *at(x, y);
            if (!(c.av > 0.5f) || !(c.bv > 0.5f))
                continue;
            bool rim = false;
            for (int k = 0; k < 4; ++k) {
                const W3Cell* n = at(x + dx[k], y + dy[k]);
                if (!n || !(n->bv > 0.5f)) {
                    rim = true;
                    if (seam && n && n->av > 0.5f) {  // the periphery just outside the box
                        seamSum += w3_max_diff(c.b, n->a);
                        eyeSum += w3_max_diff(c.a, n->a);
                        const double rd = w3_max_diff(c.b, c.a);
                        rimSum += rd;
                        rimDetailSum += std::max(0.0, rd - kW3DetailShare * w3_local_contrast(g, gw, gh, x, y));
                        const double so = 255.0 * ((c.b[0] - c.a[0]) + (c.b[1] - c.a[1]) + (c.b[2] - c.a[2])) / 3.0;
                        offSum += so;
                        rimSigned.push_back(so);
                        ++m.rimPairs;
                    }
                }
            }
            if (!rim) {
                const double diff = w3_max_diff(c.a, c.b);
                const double local = w3_local_contrast(g, gw, gh, x, y);
                d.push_back(diff);
                contrast.push_back(local);
                detail.push_back(std::max(0.0, diff - kW3DetailShare * local));
                for (int k = 0; k < 3; ++k) {
                    signedSum[k] += 255.0 * (c.b[k] - c.a[k]);
                    signedCh[k].push_back(255.0 * (c.b[k] - c.a[k]));
                }
                linA += 0.2126 * w3_linear(c.a[0], hdr) + 0.7152 * w3_linear(c.a[1], hdr) + 0.0722 * w3_linear(c.a[2], hdr);
                linB += 0.2126 * w3_linear(c.b[0], hdr) + 0.7152 * w3_linear(c.b[1], hdr) + 0.0722 * w3_linear(c.b[2], hdr);
            }
        }
    if (linA > 0)
        m.linearRatio = linB / linA;
    m.cells = d.size();
    if (!d.empty()) {
        double s = 0;
        for (double v : d)
            s += v;
        m.mean = s / static_cast<double>(d.size());
        std::sort(d.begin(), d.end());
        m.p95 = d[std::min(d.size() - 1, d.size() * 95 / 100)];
        m.worst = d.back();
        double sd = 0;
        for (double v : detail)
            sd += v;
        m.meanDetail = sd / static_cast<double>(detail.size());
        for (int k = 0; k < 3; ++k) {
            const double o = signedSum[k] / static_cast<double>(d.size());
            if (std::fabs(o) > std::fabs(m.offset))
                m.offset = o;
        }
        std::sort(detail.begin(), detail.end());
        m.p95Detail = detail[std::min(detail.size() - 1, detail.size() * 95 / 100)];
        std::vector<double> sortedContrast = contrast;
        std::sort(sortedContrast.begin(), sortedContrast.end());
        m.contrastP50 = sortedContrast[sortedContrast.size() / 2];
        // How much of the mean signed difference (its largest channel's) comes from the cells over the median contrast
        // (before the interquartile mean sorts the channels' lists).
        int big = 0;
        for (int k = 1; k < 3; ++k)
            if (std::fabs(signedSum[k]) > std::fabs(signedSum[big]))
                big = k;
        double all = 0, high = 0;
        for (size_t i = 0; i < contrast.size() && i < signedCh[big].size(); ++i) {
            all += signedCh[big][i];
            if (contrast[i] >= m.contrastP50)
                high += signedCh[big][i];
        }
        m.detailShare = std::fabs(all) > 1e-9 ? high / all : 0.0;
        // The look's offset (0.9.0): each channel's interquartile mean, the largest kept.
        for (int k = 0; k < 3; ++k) {
            const double o = w3_iqm(signedCh[k]);
            if (std::fabs(o) > std::fabs(m.lookOffset))
                m.lookOffset = o;
        }
    }
    if (seam && m.rimPairs) {
        m.seamMeasured = true;
        m.seam = seamSum / static_cast<double>(m.rimPairs);
        m.eyeStep = eyeSum / static_cast<double>(m.rimPairs);
        m.seamExcess = m.seam - m.eyeStep;
        m.rimOffset = offSum / static_cast<double>(m.rimPairs);
        m.rimDiff = rimSum / static_cast<double>(m.rimPairs);
        m.rimDetail = rimDetailSum / static_cast<double>(m.rimPairs);
        m.rimLook = w3_iqm(rimSigned);
    }
    return m;
}

// The verdict on one measure; `why` says what failed.
inline bool w3_measure_pass(bool focus, const W3Measure& m, std::string* why = nullptr) {
    std::string w;
    const auto fail = [&](const std::string& s) { w += (w.empty() ? "" : "; ") + s; };
    if (m.cells < kW3MinCells)
        fail(printf_string("%zu cells compared (under %zu)", m.cells, kW3MinCells));
    const double meanMax = focus ? kW3FocusMean : kW3SceneMean, p95Max = focus ? kW3FocusP95 : kW3SceneP95;
    // The focus picture's mean: detail-aware too (0.8.1); the scene compare's: raw, as before.
    if (focus ? !(m.meanDetail <= meanMax) : !(m.mean <= meanMax))
        fail(focus ? printf_string("mean beyond detail %.2f over %.1f (raw %.2f)", m.meanDetail, meanMax, m.mean)
                   : printf_string("mean %.2f over %.1f", m.mean, meanMax));
    // 0.9.0: the look's offset (the middle half of the cells), not the mean (which the detail at the focus density moves).
    if (focus && !(std::fabs(m.lookOffset) <= kW3InteriorOffset))
        fail(printf_string("the interior %+.2f off the eye (the middle half of the cells' signed differences, largest "
                           "channel; over %.1f)",
                           m.lookOffset, kW3InteriorOffset));
    // The focus picture's p95: detail-aware (kW3DetailShare); the scene compare's: raw, as before.
    if (focus ? !(m.p95Detail <= p95Max) : !(m.p95 <= p95Max))
        fail(focus ? printf_string("95th percentile beyond detail %.2f over %.1f (raw %.2f; less %.1f x the eye's local "
                                   "contrast, median %.1f)",
                                   m.p95Detail, p95Max, m.p95, kW3DetailShare, m.contrastP50)
                   : printf_string("95th percentile %.2f over %.1f", m.p95, p95Max));
    if (focus) {
        if (!m.seamMeasured || m.rimPairs < kW3MinRimPairs)
            fail(printf_string("the box's edge not measured (%zu pairs, %zu wanted)", m.rimPairs, kW3MinRimPairs));
        else {
            // 0.9.0: the seam beyond detail (as the interior's mean and 95th percentile), its offset the look's.
            if (!(m.rimDetail <= kW3Seam))
                fail(printf_string("a SEAM: the focus picture's rim %.2f off the periphery at the same place beyond detail "
                                   "(raw %.2f; over %.1f; the step to the periphery outside %.2f, the eye's own there %.2f)",
                                   m.rimDetail, m.rimDiff, kW3Seam, m.seam, m.eyeStep));
            if (!(std::fabs(m.rimLook) <= kW3RimOffset))
                fail(printf_string("the rim %+.2f off the eye (the middle half of its pairs; mean %+.2f; over %.1f)", m.rimLook,
                                   m.rimOffset, kW3RimOffset));
        }
    }
    if (why)
        *why = w;
    return w.empty();
}

inline std::string w3_measure_text(bool focus, const W3Measure& m) {
    std::string s = printf_string("%zu cells of %ux%u eye pixels: mean %.2f, 95th percentile %.2f, worst %.1f 8-bit steps",
                                  m.cells, kW3Cell, kW3Cell, m.mean, m.p95, m.worst);
    if (focus)
        s += printf_string("; beyond detail (less %.1f x the eye's local contrast, median %.1f): mean %.2f, 95th percentile "
                           "%.2f; the interior's offset %+.2f (the look's: the middle half of the cells; the mean %+.2f, "
                           "%.0f%% of it from the cells at or over the median contrast)",
                           kW3DetailShare, m.contrastP50, m.meanDetail, m.p95Detail, m.lookOffset, m.offset,
                           100.0 * m.detailShare);
    if (focus)
        s += m.seamMeasured ? printf_string("; the box's edge (%zu pairs): the rim against the periphery there %.2f beyond "
                                            "detail (raw %.2f), rim offset %+.2f (the look's; the mean %+.2f); the step to the "
                                            "periphery outside %.2f, the eye's own there %.2f (excess %+.2f)",
                                            m.rimPairs, m.rimDetail, m.rimDiff, m.rimLook, m.rimOffset, m.seam, m.eyeStep,
                                            m.seamExcess)
                            : std::string("; the box's edge not measured");
    // 0.9.0: the brightness in linear light (cells averaged in linear light: the focus compares' 8-bit pictures decoded;
    // the scene compare's tone mapping undone): B / A over the interior.
    if (m.linearRatio > 0)
        s += printf_string("; in linear light B / A x%.4f", m.linearRatio);
    return s;
}

struct W3Compares {
    uint64_t pass = 0, fail = 0;
    double worstMean = 0, worstP95 = 0, worstSeam = 0, worstOffset = 0, worstP95Detail = 0, worstMeanDetail = 0;
    void add(const W3Measure& m, bool ok) {
        (ok ? pass : fail) += 1;
        worstMean = std::max(worstMean, m.mean);
        worstMeanDetail = std::max(worstMeanDetail, m.meanDetail);
        worstP95 = std::max(worstP95, m.p95);
        worstP95Detail = std::max(worstP95Detail, m.p95Detail);
        if (m.seamMeasured) {  // (0.9.0: the judged seam and rim offset)
            worstSeam = std::max(worstSeam, m.rimDetail);
            if (std::fabs(m.rimLook) > std::fabs(worstOffset))
                worstOffset = m.rimLook;
        }
    }
    std::string text(const char* what, bool focus) const {
        if (!pass && !fail)
            return printf_string("%s not measured yet", what);
        std::string s = printf_string("%s %llu/%llu PASS (worst mean %.2f, 95th percentile %.2f", what,
                                      static_cast<unsigned long long>(pass), static_cast<unsigned long long>(pass + fail),
                                      worstMean, worstP95);
        if (focus)
            s += printf_string(" (beyond detail: mean %.2f, 95th percentile %.2f), seam %.2f beyond detail, rim offset %+.2f",
                               worstMeanDetail, worstP95Detail, worstSeam, worstOffset);
        return s + " 8-bit steps)";
    }
};

// ---- The verdict ----

struct W3Tally {
    W2Tally w2;
    W3Room room;
    bool follow = true;
    uint64_t followFrames = 0;   // frames whose box was the core's (follow on, a centre given)
    uint64_t gazeFrames = 0;     // ... from a gaze sample (eye tracking)
    double maxMoveDeg = 0;       // the largest move of a box between two frames
    uint64_t staleGaze = 0;      // frames with no new xrLocateViews since the last frame (the box the frame before's)
    uint64_t lateGaze = 0;       // frames with a newer gaze between the eyes (kept for the next frame)
    uint64_t sizeChanges = 0, clamps = 0;
    uint32_t focusW = 0, focusH = 0;
    uint64_t drawnRecordMismatch = 0;  // a frame whose record isn't the box it was drawn with
    uint64_t recordChecks = 0;
    W3Compares focus, scene;
    double vramMiB = 0;          // the widened textures' extra bytes, as the core counts them
};

inline std::string w3_verdict(const W3Tally& t, bool& pass) {
    std::string failed;
    const auto fail = [&](const std::string& why) { failed += (failed.empty() ? "" : "; ") + why; };
    const W2Tally& w = t.w2;
    if (!w.fits)
        fail(printf_string("the focus view %ux%u doesn't fit the room (%u wide)", t.focusW, t.focusH, w.roomW));
    if (w.coverage < kW2MinCoverage)
        fail(printf_string("%.1f%% of scene draws doubled (under %.0f%%)", w.coverage, kW2MinCoverage));
    if (w.positionNoTwin)
        fail(printf_string("%llu doubled draws whose pixel shader reads SV_Position without a twin",
                           static_cast<unsigned long long>(w.positionNoTwin)));
    if (!w.eyeOrderSeen)
        fail("the eye order not seen");
    if (!w.composed)
        fail("no frame composed with four views");
    if (w.projection == 2)
        fail("the game's projection isn't the recorded eye edges");
    if (t.drawnRecordMismatch)
        fail(printf_string("%llu of %llu frames composed with another box than the one drawn",
                           static_cast<unsigned long long>(t.drawnRecordMismatch),
                           static_cast<unsigned long long>(t.recordChecks)));
    if (t.focus.fail || t.scene.fail)
        fail(printf_string("W3 compares failed: focus picture %llu, scene colour %llu",
                           static_cast<unsigned long long>(t.focus.fail), static_cast<unsigned long long>(t.scene.fail)));
    if (t.focus.pass < kW2MinCompares || t.scene.pass < kW2MinCompares)
        fail(printf_string("too few W3 compares yet (focus %llu, scene %llu PASS; %llu of each wanted)",
                           static_cast<unsigned long long>(t.focus.pass), static_cast<unsigned long long>(t.scene.pass),
                           static_cast<unsigned long long>(kW2MinCompares)));
    pass = failed.empty();
    const std::string gpu =
        w.gpuOnFrames && w.gpuOffFrames
            ? printf_string("the scene parts +%.3f ms with the focus view (%.3f vs %.3f)", w.gpuOn - w.gpuOff, w.gpuOn, w.gpuOff)
            : std::string("the scene parts not A/B-timed yet");
    return printf_string(
        "W3: the box %s: %llu frames following the core's box (%llu from a gaze sample), the largest move in a frame %.2f "
        "deg, %llu frames on the frame before's locate, %llu with a newer gaze between the eyes (kept for the next); "
        "drawn box == composed box in %llu of %llu frames checked; the focus view %ux%u now (%llu live size changes, %llu "
        "clamped to the room); the room %ux%u (%s, cap %.0f MiB, ~%.0f MiB estimated, %.1f MiB widened in all as the "
        "core counts); %llu of %llu scene frames composed; %s; %s; old rule for reference: %s; %s; GPU: %s, the transfer "
        "%.3f ms; CPU %.3f ms a frame -> %s",
        t.follow ? "following (ac_w3_follow 1)" : "fixed (ac_w3_follow 0)", static_cast<unsigned long long>(t.followFrames),
        static_cast<unsigned long long>(t.gazeFrames), t.maxMoveDeg, static_cast<unsigned long long>(t.staleGaze),
        static_cast<unsigned long long>(t.lateGaze),
        static_cast<unsigned long long>(t.recordChecks - t.drawnRecordMismatch),
        static_cast<unsigned long long>(t.recordChecks), t.focusW, t.focusH, static_cast<unsigned long long>(t.sizeChanges),
        static_cast<unsigned long long>(t.clamps), t.room.width, t.room.height, t.room.bound, t.room.capMiB,
        t.room.costMiB, t.vramMiB, static_cast<unsigned long long>(w.composed),
        static_cast<unsigned long long>(w.sceneFrames), t.focus.text("W3 focus picture vs the eye's final", true).c_str(),
        t.scene.text("W3 room vs the eye's scene colour", false).c_str(),
        w.focus.text("focus picture (brightness, cells)").c_str(), w.scene.text("room vs eye scene colour").c_str(),
        gpu.c_str(), w.gpuTransferMs, w.cpuMs,
        pass ? "PASS (the box follows, sizes live, composed as drawn; the focus picture matches the eye with no seam)"
             : ("CHECK (" + failed + ")").c_str());
}

}  // namespace acmod
