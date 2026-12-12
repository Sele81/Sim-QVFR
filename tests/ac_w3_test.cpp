// Assetto Corsa's mod, W3's pure parts (src/games/ac/mod_w3_logic.h, 0.6.0): its settings; the room rule (the headset
// menu's largest focus view, the VRAM cap, Direct3D 11's limit, never under the launch's need; the owner's headset and the
// extremes); the live focus size and its clamp; the box's move in degrees; W3's compare rule on synthetic pictures (a
// clean match, detail noise, a natural edge along the box's edge, a REAL seam that must FAIL, a uniform offset, too few
// cells); 0.8.0: the 95th percentile beyond detail (a fine pattern off in coverage PASSES, a block on a textured part
// still FAILS); the verdict (PASS, and its CHECK reasons).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "games/ac/mod_w3_logic.h"
#include "test_util.h"

using namespace acmod;

namespace {

// A grid of gw x gh cells: A valid everywhere, B valid inside the box [bx0, bx1) x [by0, by1). A a smooth pattern.
struct Pictures {
    uint32_t gw = 60, gh = 50, bx0 = 10, bx1 = 50, by0 = 8, by1 = 42;
    std::vector<W3Cell> cells;
    Pictures() {
        cells.resize(static_cast<size_t>(gw) * gh);
        for (uint32_t y = 0; y < gh; ++y)
            for (uint32_t x = 0; x < gw; ++x) {
                W3Cell& c = at(x, y);
                c.a[0] = 0.4f + 0.2f * std::sin(x * 0.3f);
                c.a[1] = 0.5f + 0.2f * std::cos(y * 0.25f);
                c.a[2] = 0.3f + 0.1f * std::sin((x + y) * 0.2f);
                c.av = 1;
                const bool in = x >= bx0 && x < bx1 && y >= by0 && y < by1;
                for (int ch = 0; ch < 3; ++ch)
                    c.b[ch] = in ? c.a[ch] : 0;
                c.bv = in ? 1.0f : 0.0f;
            }
    }
    W3Cell& at(uint32_t x, uint32_t y) { return cells[static_cast<size_t>(y) * gw + x]; }
    bool rim(uint32_t x, uint32_t y) const { return x == bx0 || x == bx1 - 1 || y == by0 || y == by1 - 1; }
    bool inside(uint32_t x, uint32_t y) const { return x >= bx0 && x < bx1 && y >= by0 && y < by1; }
    W3Measure measure() const { return w3_measure(cells.data(), gw, gh, true); }
};

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    char what[600];
    // ---- Settings ----
    {
        const W3Settings d = w3_settings(-1);
        check(d.on && d.follow && d.roomCapMiB == 0, "unset (0.9.0): on, the box following, the VRAM cap automatic");
        const W3Settings s = w3_settings(1, 0, 99999);
        check(s.on && !s.follow && s.roomCapMiB == W3Settings::kMaxCapMiB, "set: as given, the cap clamped to 4096 MiB");
        check(w3_settings(1, 1, 10).roomCapMiB == W3Settings::kMinCapMiB, "a tiny cap raised to 64 MiB");
        check(d.boxAtEye && !w3_settings(1, -1, -1, 0).boxAtEye,
              "ac_w3_box_at_eye: on by default (0.9.0: the 0.8.1 run's box 16.9 ms old at the eye, the latest locate 0.73 "
              "ms), 0 takes the box at the frame's start (0.8.0)");
        W3Latency l;
        check(w3_latency_text(l) == "the box's latency: no frame timed yet", "the latency line before a frame");
        l.frames = l.timed = 10;
        l.boxToEye0 = 0;
        l.eye0ToEye1 = 10;
        l.afterEye1 = 10;
        l.boxAgeMs = 80;
        l.latestAgeMs = 80;
        l.takeToEye0Ms = 30;
        check(w3_latency_text(l).find("stereo locates a frame 0.00 between the box's take and the first eye's scene start, "
                                      "1.00 between the eyes, 1.00 after the second eye's start; the box's locate 8.00 ms "
                                      "old at the first eye's scene start (the take 3.00 ms before it)") != std::string::npos,
              "the latency line: locates per window, ages averaged over the timed frames");
    }
    // ---- The automatic cap ----
    check(w3_auto_cap_mib(0) == 256 && w3_auto_cap_mib(8ull << 30) == 256 && w3_auto_cap_mib(16ull << 30) == 512 &&
              w3_auto_cap_mib(24ull << 30) == 768 && w3_auto_cap_mib(48ull << 30) == 1024,
          "the automatic cap: 1/32 of the GPU's memory, 256 to 1024 MiB (none known: 256)");
    // ---- The room ----
    const LayoutScales owner = {0.5, 0.35, 0.35, 1, 1};
    {
        // The owner's headset (native 5190x4168, periphery 50%: the eye 2595x2084), focus 35% x 35% at 100%: the launch's
        // focus view 1817x1459; a 16 GB GPU: 512 MiB.
        const W3Room r = w3_room(2595, 2084, owner, 512);
        std::snprintf(what, sizeof(what),
                      "the owner's headset at 512 MiB: room %ux%u (bound: %s), the focus view up to %ux%u, launch %ux%u, "
                      "need %u, menu's largest %ux%u, ~%.1f MiB",
                      r.width, r.height, r.bound, r.maxFocusW, r.maxFocusH, r.launchW, r.launchH, r.needW, r.menuMaxW,
                      r.menuMaxH, r.costMiB);
        check(r.width == 3064 && r.height == 0 && r.maxFocusW == 3048 && r.maxFocusH == 2084 && r.launchW == 1817 &&
                  r.launchH == 1459 && r.needW == 1840 && r.menuMaxW == 20760 && r.menuMaxH == 16672 &&
                  std::string(r.bound) == "the VRAM cap" && r.costMiB <= 512.0 && r.costMiB > 505.0,
              what);
        // At 1024 MiB: twice the width (the cap still binds; the headset menu's largest is 4x the native eye).
        const W3Room big = w3_room(2595, 2084, owner, 1024);
        check(big.width == 6128 && std::string(big.bound) == "the VRAM cap", "1024 MiB: the room 6128 wide");
        // A cap under the launch's need: the launch's need wins (and says so).
        const W3Room small = w3_room(2595, 2084, owner, 64);
        check(small.width == 1840 && small.maxFocusW == 1824 &&
                  std::string(small.bound) == "the launch's focus view (it needs more than the cap)",
              "a cap under the launch's need: the launch's room (1840), said");
        // No cap to speak of: Direct3D 11's largest texture binds.
        const W3Room huge = w3_room(2595, 2084, owner, 1e6);
        check(huge.width == 13784 && std::string(huge.bound) == "Direct3D 11's largest texture (16384)",
              "a huge cap: the widened texture at most 16384 wide");
        // A small headset (native 2000x2000), a big cap: the menu's largest view itself.
        const W3Room menu = w3_room(1000, 1000, owner, 1e6);
        check(menu.width == align_up(8000 + kRoomMargin, kRoomAlign) &&
                  std::string(menu.bound) == "the headset menu's largest focus view",
              "a small headset and a big cap: the menu's largest focus view (4x the native eye) and the margin");
        // A launch focus view taller than the eye: the room taller, as W0 made it; the cost counts the part beside the eye.
        const LayoutScales tall = {0.5, 0.35, 0.7, 1, 1};
        const W3Room t = w3_room(2595, 2084, tall, 512);
        check(t.height == 856 && t.maxFocusH == 2940 && t.width == 1840 &&
                  std::string(t.bound) == "the launch's focus view (it needs more than the cap)",
              "a launch focus view taller than the eye: the room 856 taller, as the launch needs (over the cap: said)");
    }
    // ---- The live focus size ----
    {
        const W3Room r = w3_room(2595, 2084, owner, 512);
        const W3Focus a = w3_focus_size(r.nativeW, r.nativeH, 0.35, 0.35, r.maxFocusW, r.maxFocusH);
        check(a.w == 1817 && a.h == 1459 && !a.clamped, "the launch's sizes: 1817x1459, no clamp");
        const W3Focus b = w3_focus_size(r.nativeW, r.nativeH, 0.5, 0.35, r.maxFocusW, r.maxFocusH);
        check(b.w == 2595 && b.h == 1459 && !b.clamped, "a wider box live: 2595x1459 (fits)");
        const W3Focus c = w3_focus_size(r.nativeW, r.nativeH, 0.7, 0.7, r.maxFocusW, r.maxFocusH);
        std::snprintf(what, sizeof(what), "density 200%% at the 35%% box (3633x2918 asked): clamped to %ux%u, scale %.3f",
                      c.w, c.h, c.scale);
        check(c.clamped && c.wantW == 3633 && c.wantH == 2918 && c.h <= 2084 && c.w <= 3048 &&
                  std::fabs(static_cast<double>(c.w) / c.h - 3633.0 / 2918.0) < 0.01,
              what);
        const W3Focus d = w3_focus_size(r.nativeW, r.nativeH, 1.4, 0.35, r.maxFocusW, r.maxFocusH);
        check(d.clamped && d.w >= 3047 && d.w <= 3048 && d.h < 1459, "a very wide view: clamped by the room's width, the shape kept");
    }
    // ---- The box's move ----
    {
        const float a[2] = {0, 0}, b[2] = {static_cast<float>(std::tan(10.0 * 3.14159265358979 / 180)), 0};
        check(close_to(w3_angle_deg(a, b), 10.0, 1e-3) && close_to(w3_angle_deg(a, a), 0.0, 1e-6),
              "the box's move in degrees");
    }
    // ---- W3's compare rule ----
    {
        Pictures p;
        const W3Measure m = p.measure();
        std::snprintf(what, sizeof(what), "identical pictures: %s", w3_measure_text(true, m).c_str());
        check(m.cells > 1000 && m.mean < 1e-6 && m.seamMeasured && m.rimPairs > 100 && std::fabs(m.seamExcess) < 1e-6 &&
                  w3_measure_pass(true, m),
              what);
    }
    {
        // Detail: B off A by up to 4 steps in a pattern (what MSAA and twice the density give): PASS.
        Pictures p;
        for (uint32_t y = 0; y < p.gh; ++y)
            for (uint32_t x = 0; x < p.gw; ++x)
                if (p.inside(x, y))
                    for (int ch = 0; ch < 3; ++ch)
                        p.at(x, y).b[ch] += static_cast<float>(static_cast<int>((x * 7 + y * 13 + ch * 5) % 9) - 4) / 255.0f;
        const W3Measure m = p.measure();
        std::string why;
        std::snprintf(what, sizeof(what), "detail noise up to 4 steps: %s", w3_measure_text(true, m).c_str());
        check(w3_measure_pass(true, m, &why) && m.mean > 1.5 && m.mean < 4, (std::string(what) + " " + why).c_str());
    }
    {
        // A natural edge in the scene right along the box's left edge (dark outside, light inside), the focus picture
        // matching the eye: the eye's own step is large, the excess none: PASS.
        Pictures p;
        for (uint32_t y = 0; y < p.gh; ++y)
            for (uint32_t x = 0; x < p.gw; ++x) {
                const float v = x < p.bx0 ? 0.1f : 0.8f;
                for (int ch = 0; ch < 3; ++ch) {
                    p.at(x, y).a[ch] = v;
                    if (p.inside(x, y))
                        p.at(x, y).b[ch] = v;
                }
            }
        const W3Measure m = p.measure();
        std::snprintf(what, sizeof(what), "a natural edge along the box: %s", w3_measure_text(true, m).c_str());
        check(m.eyeStep > 20 && std::fabs(m.seamExcess) < 1e-4 && w3_measure_pass(true, m), what);
    }
    {
        // A REAL seam: the focus picture's rim 12 steps brighter than the eye (the interior exact): must FAIL on the seam.
        Pictures p;
        for (uint32_t y = 0; y < p.gh; ++y)
            for (uint32_t x = 0; x < p.gw; ++x)
                if (p.inside(x, y) && p.rim(x, y))
                    for (int ch = 0; ch < 3; ++ch)
                        p.at(x, y).b[ch] += 12.0f / 255.0f;
        const W3Measure m = p.measure();
        std::string why;
        const bool ok = w3_measure_pass(true, m, &why);
        std::snprintf(what, sizeof(what), "a real seam (the rim 12 steps brighter): %s -> %s", w3_measure_text(true, m).c_str(),
                      why.c_str());
        check(!ok && m.mean < 1e-4 && m.rimDiff > kW3Seam && close_to(m.rimOffset, 12.0, 0.01) &&
                  why.find("SEAM") != std::string::npos,
              what);
    }
    {
        // A uniform offset (exposure off by 6 steps): the interior's offset (0.8.1; the mean before) and the rim offset
        // FAIL.
        Pictures p;
        for (uint32_t y = 0; y < p.gh; ++y)
            for (uint32_t x = 0; x < p.gw; ++x)
                if (p.inside(x, y))
                    for (int ch = 0; ch < 3; ++ch)
                        p.at(x, y).b[ch] += 6.0f / 255.0f;
        const W3Measure m = p.measure();
        std::string why;
        check(!w3_measure_pass(true, m, &why) && why.find("interior +6.00") != std::string::npos &&
                  why.find("rim") != std::string::npos,
              ("a uniform 6-step offset FAILS: " + why).c_str());
        // A colour cast inside the box only (red 6 steps up, the rim exact: a tint the rim doesn't show): the interior's
        // offset FAILS on its own.
        Pictures q;
        for (uint32_t y = 0; y < q.gh; ++y)
            for (uint32_t x = 0; x < q.gw; ++x)
                if (q.inside(x, y) && !q.rim(x, y))
                    q.at(x, y).b[0] += 6.0f / 255.0f;
        const W3Measure n = q.measure();
        check(!w3_measure_pass(true, n, &why) && why.find("interior +6.00") != std::string::npos &&
                  why.find("rim") == std::string::npos,
              ("a 6-step red cast inside the box FAILS on the interior's offset alone: " + why).c_str());
    }
    {
        // 0.8.1: the W5 run's frame 4875 in shape: the whole box textured (foliage, gravel, a glove's fabric: cells
        // alternating 0.2 / 0.7, 127 steps of local contrast), the focus picture's coverage 4% off at twice the density
        // in every textured cell (5.1 steps), the rim exact: the raw mean over 4 (the 0.8.0 rule FAILED), beyond detail
        // under it: PASS.
        Pictures p;
        for (uint32_t y = 0; y < p.gh; ++y)
            for (uint32_t x = 0; x < p.gw; ++x) {
                const bool odd = (x + y) % 2 != 0;
                const float v = odd ? 0.7f : 0.2f;
                for (int ch = 0; ch < 3; ++ch) {
                    p.at(x, y).a[ch] = v;
                    if (p.inside(x, y))
                        p.at(x, y).b[ch] = p.rim(x, y) ? v : v + (odd ? -0.02f : 0.02f);
                }
            }
        const W3Measure m = p.measure();
        std::string why;
        const bool ok = w3_measure_pass(true, m, &why);
        std::snprintf(what, sizeof(what), "detail at twice the density over the whole box: %s -> %s",
                      w3_measure_text(true, m).c_str(), why.c_str());
        check(ok && m.mean > kW3FocusMean && m.meanDetail <= kW3FocusMean, what);
        // The same textured box with a real look fault: 8 steps brighter everywhere (an exposure jump): the rim offset
        // FAILS (the rim is part of the box: it moves with it).
        Pictures q = p;
        for (uint32_t y = 0; y < q.gh; ++y)
            for (uint32_t x = 0; x < q.gw; ++x)
                if (q.inside(x, y))
                    for (int ch = 0; ch < 3; ++ch)
                        q.at(x, y).b[ch] = q.at(x, y).a[ch] + 8.0f / 255.0f;
        const W3Measure n = q.measure();
        check(!w3_measure_pass(true, n, &why) && why.find("rim") != std::string::npos,
              ("an 8-step exposure jump on a textured box still FAILS: " + why).c_str());
    }
    {
        // 0.9.0, the focus picture "a few steps darker" on high-contrast views (the 0.8.1 run's frame 2175): the whole box
        // and its rim textured with bright specks (a fifth of the cells 0.85, the rest 0.3: 140 steps of local contrast),
        // the focus picture's specks 25 steps darker (the post's concave curve on the detail resolved at twice the
        // density), everything else exact. The 0.8.1 rule FAILED it (the mean signed -5 over 4, the raw rim 5 over 4, the
        // rim's mean offset -5 over 3); it is the same look: the middle half of the cells exact, the rim beyond detail 0.
        Pictures p;
        for (uint32_t y = 0; y < p.gh; ++y)
            for (uint32_t x = 0; x < p.gw; ++x) {
                const bool speck = (x * 3 + y * 7) % 5 == 0;
                const float v = speck ? 0.85f : 0.3f;
                for (int ch = 0; ch < 3; ++ch) {
                    p.at(x, y).a[ch] = v;
                    if (p.inside(x, y))
                        p.at(x, y).b[ch] = speck ? v - 25.0f / 255.0f : v;
                }
            }
        const W3Measure m = p.measure();
        std::string why;
        const bool ok = w3_measure_pass(true, m, &why);
        std::snprintf(what, sizeof(what), "darker detail at twice the density: %s -> %s", w3_measure_text(true, m).c_str(),
                      why.c_str());
        check(ok && m.offset < -kW3InteriorOffset && m.rimDiff > kW3Seam && m.rimOffset < -kW3RimOffset &&
                  std::fabs(m.lookOffset) < 0.01 && m.rimDetail < 0.01 && std::fabs(m.rimLook) < 0.01 &&
                  m.detailShare > 0.99,
              what);
        // The same box with an exposure fault on top (the focus picture 6 steps darker everywhere): FAILS on the look's
        // offset inside and at the rim.
        Pictures q = p;
        for (uint32_t y = 0; y < q.gh; ++y)
            for (uint32_t x = 0; x < q.gw; ++x)
                if (q.inside(x, y))
                    for (int ch = 0; ch < 3; ++ch)
                        q.at(x, y).b[ch] -= 6.0f / 255.0f;
        const W3Measure n = q.measure();
        check(!w3_measure_pass(true, n, &why) && why.find("interior -6.00") != std::string::npos &&
                  why.find("the rim -6.00") != std::string::npos,
              ("an exposure fault on that box still FAILS (inside and at the rim): " + why).c_str());
        // The linear-light ratio: B / A of the interior's luminance (the cells are sRGB-encoded 8-bit pictures).
        check(m.linearRatio > 0.5 && m.linearRatio < 1.0 && n.linearRatio < m.linearRatio,
              "the linear-light ratio: the darker specks under 1, the exposure fault further under");
    }
    {
        // Something drawn in the wrong place inside the box (a block of 8x8 cells 60 steps off): the 95th percentile FAILS.
        Pictures p;
        for (uint32_t y = 20; y < 32; ++y)
            for (uint32_t x = 20; x < 36; ++x)
                for (int ch = 0; ch < 3; ++ch)
                    p.at(x, y).b[ch] = 0.95f;
        const W3Measure m = p.measure();
        std::string why;
        check(!w3_measure_pass(true, m, &why) && why.find("95th") != std::string::npos,
              ("a misplaced block FAILS: " + why).c_str());
    }
    {
        // 0.8.0, detail vs look. A fine pattern (a fence mesh, a carbon weave) over a twelfth of the box: the eye shows it
        // at its density (cells alternating 0.25 / 0.85: the wires' coverage), the focus picture at twice the density with
        // the wires' coverage 15% different (a finer mip, a thinner wire): 23 steps in every pattern cell, so the raw 95th
        // percentile is over 14 (the old rule FAILED, as at the W4 run's frame 2325); the difference is under a fifth of
        // the eye's own local contrast there: PASS, the mean, rim and seam untouched.
        Pictures p;
        for (uint32_t y = 0; y < p.gh; ++y)
            for (uint32_t x = 0; x < p.gw; ++x) {
                if (!(x >= 18 && x < 28 && y >= 15 && y < 25))
                    continue;
                const float v = (x + y) % 2 ? 0.85f : 0.25f;
                const float vb = (x + y) % 2 ? 0.85f - 0.15f * 0.6f : 0.25f + 0.15f * 0.6f;
                for (int ch = 0; ch < 3; ++ch) {
                    p.at(x, y).a[ch] = v;
                    p.at(x, y).b[ch] = vb;
                }
            }
        const W3Measure m = p.measure();
        std::string why;
        const bool ok = w3_measure_pass(true, m, &why);
        std::snprintf(what, sizeof(what), "a fine pattern 15%% off in coverage: %s -> %s", w3_measure_text(true, m).c_str(),
                      why.c_str());
        check(ok && m.p95 > kW3FocusP95 && m.p95Detail <= kW3FocusP95 && m.mean <= kW3FocusMean, what);
    }
    {
        // A wrong look on a textured part of the box is still caught: the same pattern, the focus picture 60 steps brighter
        // over a block of it (something drawn in the wrong place, an exposure jump): FAILS on the 95th percentile.
        Pictures p;
        for (uint32_t y = 0; y < p.gh; ++y)
            for (uint32_t x = 0; x < p.gw; ++x) {
                if (!(x >= 14 && x < 34 && y >= 12 && y < 30))
                    continue;
                const float v = (x + y) % 2 ? 0.65f : 0.35f;
                for (int ch = 0; ch < 3; ++ch) {
                    p.at(x, y).a[ch] = v;
                    p.at(x, y).b[ch] = v + ((x >= 18 && x < 30 && y >= 14 && y < 26) ? 60.0f / 255.0f : 0.0f);
                }
            }
        const W3Measure m = p.measure();
        std::string why;
        check(!w3_measure_pass(true, m, &why) && why.find("95th") != std::string::npos && m.p95Detail > kW3FocusP95,
              ("a 60-step block on a textured part FAILS: " + why).c_str());
    }
    {
        // The scene compare: no seam rule; a grid too small FAILS.
        Pictures p;
        const W3Measure m = w3_measure(p.cells.data(), p.gw, p.gh, false);
        check(!m.seamMeasured && w3_measure_pass(false, m), "the scene compare: no seam measured, PASS when equal");
        const W3Measure tiny = w3_measure(p.cells.data(), 8, 8, false);
        check(!w3_measure_pass(false, tiny), "too few cells FAIL");
    }
    // ---- The verdict ----
    {
        W3Tally t;
        t.w2.fits = true;
        t.w2.coverage = 100;
        t.w2.eyeOrderSeen = true;
        t.w2.composed = 900;
        t.w2.sceneFrames = 900;
        t.w2.projection = 1;
        t.room = w3_room(2595, 2084, owner, 512);
        t.followFrames = 880;
        t.gazeFrames = 870;
        t.maxMoveDeg = 3.2;
        t.recordChecks = 900;
        t.focusW = 1817;
        t.focusH = 1459;
        W3Measure good;
        good.cells = 1000;
        good.mean = 2;
        good.p95 = 8;
        good.seamMeasured = true;
        good.rimPairs = 200;
        for (int i = 0; i < 3; ++i) {
            t.focus.add(good, true);
            t.scene.add(good, true);
        }
        t.w2.focus.add(0.99, 0.99, 28, 0, 0, false);  // W2's rule failing: reference only
        bool pass = false;
        const std::string v = w3_verdict(t, pass);
        check(pass && v.find("-> PASS (") != std::string::npos && v.find("old rule for reference") != std::string::npos &&
                  v.find("880 frames following") != std::string::npos,
              ("PASS with W2's old rule failing (reference only): " + v).c_str());
        W3Tally m = t;
        m.drawnRecordMismatch = 2;
        check(!(w3_verdict(m, pass), pass) && w3_verdict(m, pass).find("composed with another box") != std::string::npos,
              "CHECK when a frame's record isn't the box drawn");
        W3Tally s = t;
        s.focus.add(good, false);
        check(!(w3_verdict(s, pass), pass) && w3_verdict(s, pass).find("W3 compares failed") != std::string::npos,
              "CHECK when a W3 compare failed");
        W3Tally f = t;
        f.scene = W3Compares();
        check(!(w3_verdict(f, pass), pass) && w3_verdict(f, pass).find("too few W3 compares") != std::string::npos,
              "CHECK with too few compares");
    }
    return test_result();
}
