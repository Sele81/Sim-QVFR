// Assetto Corsa's mod, W2's pure parts (src/games/ac/mod_w2_logic.h, 0.5.0): its settings; the focus view's geometry
// (the box's edges, its picture on the eye, the focus viewport in the room, the twins' remap against the SDK's
// multi_view_remap and against the pixel mapping it must make, for the eye's whole viewport and another one, the
// scissor mapped and clamped, the fit's rectangle); the atlas the core composes from; the colour transfer's reference
// (a known per-channel tone curve recovered within an 8-bit step, empty bins filled, nothing fitted = the identity); the
// compare rule and the verdict (PASS, and each CHECK reason).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "games/ac/mod_w2_logic.h"
#include "mod_api/mod_multi_view.hpp"
#include "test_util.h"

using namespace acmod;

int SIM_QVFR_TEST_MAIN() {
    char what[512];
    // ---- Settings ----
    {
        const W2Settings d = w2_settings(-1);
        check(d.on && !d.follow && d.residualPercent == 100 && !d.ab && d.compareEvery == 150,
              "unset (0.9.0): on (the shipped behaviour), the box fixed without W3, the residual at 100%, no A/B frames, "
              "compares every 150 scene frames (with ac_checks)");
        const W2Settings s = w2_settings(1, 1, 999, 0);
        check(s.on && s.follow && s.residualPercent == W2Settings::kMaxResidualPercent && !s.ab,
              "set: as given, the residual clamped to 200%");
    }
    // ---- Geometry ----
    {
        // An off-axis eye (this headset's kind), 2595x2084 at the periphery's 50%; the box 35% of its tangents, centred
        // on the view axis; the focus view 1817x1459 (the native 5190x4168 x 0.35).
        const float eye[4] = {-1.2f, 0.9f, 1.0f, -1.1f};
        float focus[4];
        w2_focus_tan(eye, 0, 0, 0.35, 0.35, focus);
        check(close_to(focus[0], -0.3675, 1e-5) && close_to(focus[1], 0.3675, 1e-5) && close_to(focus[2], 0.3675, 1e-5) &&
                  close_to(focus[3], -0.3675, 1e-5),
              "the box's edges: 0.35 of the eye's tangent width and height round the centre");
        const W2Rect f = w2_on_eye(eye, focus, 2595, 2084);
        std::snprintf(what, sizeof(what), "the focus picture on the eye: %.2f,%.2f %.2fx%.2f", f.x, f.y, f.w, f.h);
        check(close_to(f.x, (1.2 - 0.3675) / 2.1 * 2595, 1e-2) && close_to(f.w, 0.735 / 2.1 * 2595, 1e-2) &&
                  close_to(f.y, (1.0 - 0.3675) / 2.1 * 2084, 1e-2) && close_to(f.h, 0.735 / 2.1 * 2084, 1e-2),
              what);
        const W2Rect fv = w2_focus_viewport(2595, 1817, 1459);
        check(fv.x == 2595 + kW2Gap && fv.y == 0 && fv.w == 1817 && fv.h == 1459 && w2_fits(fv, 2595 + 1840, 2084) &&
                  !w2_fits(fv, 2595 + 1800, 2084) && !w2_fits(fv, 2595 + 1840, 1400),
              "the focus viewport: beside the eye past the gap, its own size; it fits the 1840 room, not 1800 or a lower one");
        // The remap for the eye's whole viewport is the SDK's from the edges.
        float abcd[4];
        check(w2_remap({0, 0, 2595, 2084}, f, abcd), "the remap for the whole eye");
        const sqvfr::MultiViewRemap r = sqvfr::multi_view_remap(eye, focus);
        std::snprintf(what, sizeof(what), "the remap from pixels (%.5f %.5f %.5f %.5f) = multi_view_remap from the edges "
                                          "(%.5f %.5f %.5f %.5f)",
                      abcd[0], abcd[1], abcd[2], abcd[3], r.a, r.b, r.c, r.d);
        check(close_to(abcd[0], r.a, 1e-4) && close_to(abcd[1], r.b, 1e-4) && close_to(abcd[2], r.c, 1e-4) &&
                  close_to(abcd[3], r.d, 1e-4),
              what);
        // Any viewport: a point drawn in viewport v at NDC (x, y) lands, through the remap and the focus viewport, where
        // the eye pixel it shows maps to in the focus view.
        const W2Rect vps[2] = {{0, 0, 2595, 2084}, {100, 50, 1200, 900}};
        double worst = 0;
        for (const W2Rect& v : vps) {
            float k[4];
            w2_remap(v, f, k);
            for (float x = -1; x <= 1.001f; x += 0.25f)
                for (float y = -1; y <= 1.001f; y += 0.25f) {
                    const float px = v.x + (x + 1) / 2 * v.w, py = v.y + (1 - y) / 2 * v.h;  // the eye pixel
                    float qx, qy;
                    w2_eye_to_focus(px, py, f, fv, qx, qy);
                    const float x2 = k[0] * x + k[1], y2 = k[2] * y + k[3];
                    const float sx = fv.x + (x2 + 1) / 2 * fv.w, sy = fv.y + (1 - y2) / 2 * fv.h;  // drawn there
                    worst = std::fmax(worst, std::fmax(std::fabs(sx - qx), std::fabs(sy - qy)));
                }
        }
        std::snprintf(what, sizeof(what), "the remap puts every eye pixel where the focus view shows it, for the eye's "
                                          "viewport and another (worst %.5f pixels)",
                      worst);
        check(worst < 0.02, what);
        // The pixel-position remap from the same rectangles reads a focus pixel as the eye pixel it shows.
        sqvfr::MultiViewPixelRemap pr;
        const float vpf[4] = {fv.x, fv.y, fv.w, fv.h}, onEye[4] = {f.x, f.y, f.w, f.h};
        sqvfr::multi_view_pixel_remap(pr, 0, vpf, onEye);
        float qx, qy;
        w2_eye_to_focus(1000.5f, 800.5f, f, fv, qx, qy);
        const float ex = qx * pr.area[0].scaleOffset[0] + pr.area[0].scaleOffset[2],
                    ey = qy * pr.area[0].scaleOffset[1] + pr.area[0].scaleOffset[3];
        check(close_to(ex, 1000.5, 1e-2) && close_to(ey, 800.5, 1e-2), "the pixel remap undoes the focus mapping");
        // The scissor: the eye's whole rect -> the focus viewport (clamped); a part of it -> its part; one outside -> empty.
        long out[4];
        w2_scissor({0, 0, 2595, 2084}, f, fv, out);
        check(out[0] == 2603 && out[1] == 0 && out[2] == 2603 + 1817 && out[3] == 1459, "the whole eye's scissor: the focus viewport");
        w2_scissor({1200, 900, 1400, 1100}, f, fv, out);
        float ax, ay, bx, by;
        w2_eye_to_focus(1200, 900, f, fv, ax, ay);
        w2_eye_to_focus(1400, 1100, f, fv, bx, by);
        check(out[0] == static_cast<long>(std::floor(ax)) && out[1] == static_cast<long>(std::floor(ay)) &&
                  out[2] == static_cast<long>(std::ceil(bx)) && out[3] == static_cast<long>(std::ceil(by)),
              "a part of the eye's scissor: the same part of the focus view, outward");
        w2_scissor({0, 0, 50, 50}, f, fv, out);
        check(out[2] == out[0] || out[3] == out[1], "a scissor outside the box: empty in the focus view");
        uint32_t fit[4];
        check(w2_fit_rect(f, 2595, 2084, fit) && fit[0] == static_cast<uint32_t>(std::floor(f.x)) &&
                  fit[2] == static_cast<uint32_t>(std::ceil(f.x + f.w)) - fit[0],
              "the fit's rectangle: the focus picture's, whole pixels outward");
        const W2Rect edge = {2500, 2000, 400, 300};
        check(w2_fit_rect(edge, 2595, 2084, fit) && fit[0] == 2500 && fit[2] == 95 && fit[3] == 84,
              "clipped to the eye where the box runs off it");
        check(!w2_fit_rect({2590, 2080, 400, 300}, 2595, 2084, fit), "too little of it on the eye: no fit");
        // The self-checks' rectangles: A the eye's whole pixels inside the focus rectangle, B the matching part of the
        // focus view, inside it (from the focus viewport's origin, or 0,0).
        int32_t ca[4], cb[4];
        check(w2_compare_rects(f, fv, 2595, 2084, fv.x, fv.y, ca, cb) && ca[0] == static_cast<int32_t>(std::ceil(f.x)) &&
                  ca[2] == static_cast<int32_t>(std::floor(f.x + f.w)) - ca[0] && cb[0] >= static_cast<int32_t>(fv.x) &&
                  cb[0] + cb[2] <= static_cast<int32_t>(fv.x + fv.w) && cb[1] + cb[3] <= static_cast<int32_t>(fv.h) &&
                  std::abs(cb[2] - ca[2] * 2) <= 2 && std::abs(cb[3] - ca[3] * 2) <= 2,
              "the compares' rectangles: inside the focus picture on the eye, B inside the focus view, twice A's size");
        check(w2_compare_rects(f, fv, 2595, 2084, 0, 0, ca, cb) && cb[0] >= 0 && cb[0] + cb[2] <= 1817,
              "B from the focus picture's own origin");
    }
    // ---- The atlas ----
    {
        const uint32_t ew[2] = {2595, 2595}, eh[2] = {2084, 2084};
        const W2Atlas a = w2_atlas_layout(ew, eh, 1817, 1459);
        check(a.cw == 2595 && a.ch == 2084 && a.w == 5190 && a.h == 4168, "the atlas: two cells across, two down");
        check(close_to(a.uv[1][0], 0.5, 1e-6) && close_to(a.uv[1][2], 0.5, 1e-6) && close_to(a.uv[2][1], 0.5, 1e-6) &&
                  close_to(a.uv[3][0], 0.5, 1e-6) && close_to(a.uv[3][2], 1817.0 / 5190, 1e-6) &&
                  close_to(a.uv[3][3], 1459.0 / 4168, 1e-6),
              "each view's region: the eyes on top, each focus picture under its eye, at its own size");
        const W2Atlas b = w2_atlas_layout(ew, eh, 3000, 2500);
        check(b.cw == 3000 && b.ch == 2500, "a focus view larger than the eye: the cells its size");
        // 0.9.1: the cell held at the room's largest focus view (2976 x 2084): one atlas size whatever the live focus
        // size, the focus pictures still at their own size in it.
        const W2Atlas c = w2_atlas_layout(ew, eh, 1817, 1459, 2976, 2084);
        const W2Atlas d = w2_atlas_layout(ew, eh, 2520, 2024, 2976, 2084);
        check(c.cw == 2976 && c.ch == 2084 && c.w == 5952 && c.h == 4168 && d.w == c.w && d.h == c.h &&
                  close_to(c.uv[1][0], 0.5, 1e-6) && close_to(c.uv[0][2], 2595.0 / 5952, 1e-6) &&
                  close_to(c.uv[3][0], 0.5, 1e-6) && close_to(c.uv[3][1], 0.5, 1e-6) &&
                  close_to(c.uv[3][2], 1817.0 / 5952, 1e-6) && close_to(d.uv[2][2], 2520.0 / 5952, 1e-6),
              "the cell held at the room's largest focus view: one atlas size, each region at its own size");
    }
    // ---- The transfer's reference ----
    {
        // A per-channel tone curve (x / (1 + x), gamma 1 / 2.2, each channel scaled differently) over HDR colours spread
        // over 12 stops: recovered at 200 test colours within an 8-bit step.
        std::vector<float> pre, post;
        const auto tone = [](float x, int ch) {
            const float s = ch == 0 ? 1.0f : ch == 1 ? 0.9f : 0.75f;
            return std::pow(s * x / (1 + s * x), 1 / 2.2f);
        };
        for (int i = 0; i < 20000; ++i) {
            const float t = static_cast<float>(i) / 20000;
            const float base = std::exp2(-8 + 12 * t);
            const float c[3] = {base, base * (0.5f + 0.5f * std::sin(i * 0.37f) * 0.5f + 0.25f), base * 0.6f};
            for (int ch = 0; ch < 3; ++ch) {
                pre.push_back(c[ch]);
                post.push_back(tone(c[ch], ch));
            }
        }
        const W2Curve c = w2_fit(pre.data(), post.data(), pre.size() / 3);
        double worst = 0;
        for (int i = 0; i < 200; ++i) {
            const float x = std::exp2(-7 + 10 * static_cast<float>(i) / 200);
            for (int ch = 0; ch < 3; ++ch)
                worst = std::fmax(worst, std::fabs(w2_apply(c, ch, x) - tone(x, ch)));
        }
        std::snprintf(what, sizeof(what), "the fit recovers a per-channel tone curve (worst %.4f, an 8-bit step %.4f; "
                                          "bins used %u/%u/%u)",
                      worst, 1 / 255.0, c.used[0], c.used[1], c.used[2]);
        check(worst < 1.0 / 255 && c.used[0] > 20, what);
        // Empty bins filled between their neighbours; nothing fitted at all: the colour as it is.
        uint32_t sums[3][kW2Bins] = {}, counts[3][kW2Bins] = {};
        sums[0][10] = static_cast<uint32_t>(0.2f * kW2Fixed * 10);
        counts[0][10] = 10;
        sums[0][20] = static_cast<uint32_t>(0.6f * kW2Fixed * 10);
        counts[0][20] = 10;
        counts[0][30] = 1;  // too few: unused
        const W2Curve e = w2_curve(sums, counts);
        check(close_to(e.y[0][15], 0.4, 1e-3) && close_to(e.y[0][5], 0.2, 1e-3) && close_to(e.y[0][40], 0.6, 1e-3) &&
                  e.used[0] == 2,
              "a bin without pixels: interpolated between its used neighbours, flat past the ends");
        const float mid = std::exp2(kW2LogMin + 40.5f * (kW2LogMax - kW2LogMin) / kW2Bins);
        check(e.used[1] == 0 && close_to(e.y[1][40], std::fmin(mid, 1.0f), 1e-5) && w2_bin(1e-9f) == 0 &&
                  w2_bin(1e9f) == kW2Bins - 1,
              "a channel with nothing fitted: the colour as it is (clamped); the bins' ends catch the rest");
    }
    // ---- The compare rule and the verdict ----
    {
        check(w2_compare_pass(true, 1.03, 0.97, 12, 0, 0) && !w2_compare_pass(true, 1.07, 1, 0, 0, 0) &&
                  !w2_compare_pass(true, 1, 1, 20, 0, 0) && !w2_compare_pass(true, 1, 1, 0, 1, 0) &&
                  w2_compare_pass(false, 1.02, 1.02, 8, 0, 0) && !w2_compare_pass(false, 1.04, 1, 0, 0, 0),
              "the compare rule: the focus picture within 5% (15% of the cells), the room within 3% (10%), aligned");
        W2Tally t;
        t.sceneFrames = 600;
        t.composed = 598;
        t.notComposed = 1;
        t.eyeOrderSeen = true;
        t.focusW = 1817;
        t.focusH = 1459;
        t.roomW = 1840;
        t.density = 2.0;
        t.coverage = 100;
        t.projection = 1;
        for (int i = 0; i < 4; ++i) {
            t.focus.add(1.01, 0.99, 3, 0, 0, true);
            t.scene.add(1.0, 1.0, 1, 0, 0, true);
        }
        t.gpuOn = 3.9;
        t.gpuOff = 2.4;
        t.gpuOnFrames = 50;
        t.gpuOffFrames = 3;
        t.gpuTransferMs = 0.4;
        t.gpuTransferFrames = 50;
        bool pass = false;
        const std::string line = w2_verdict(t, pass);
        check(pass && line.find("W2: the focus view 1817x1459 in the room (2.00x the eye's density), 598 of 600 scene "
                                "frames composed") == 0 &&
                  line.find("-> PASS (the focus view composed") != std::string::npos &&
                  line.find("+1.500 ms with the focus view") != std::string::npos,
              ("the verdict PASSes: " + line).c_str());
        const auto fails = [&](W2Tally u, const char* why) {
            bool p = true;
            const std::string l = w2_verdict(u, p);
            return !p && l.find(why) != std::string::npos;
        };
        W2Tally u = t;
        u.eyeOrderSeen = false;
        u.eyeOrderAssumed = true;
        check(fails(u, "the eye order ASSUMED"), "CHECK: the eye order only assumed");
        u = t;
        u.fits = false;
        check(fails(u, "doesn't fit the room"), "CHECK: the focus view doesn't fit");
        u = t;
        u.coverage = 90;
        check(fails(u, "90.0% of scene draws doubled"), "CHECK: too few draws doubled");
        u = t;
        u.focus.add(1.2, 1, 0, 0, 0, false);
        check(fails(u, "compares failed: focus picture 1"), "CHECK: a focus compare failed");
        u = t;
        u.scene = W2Compares();
        check(fails(u, "too few compares yet"), "CHECK: too few compares");
        u = t;
        u.composed = 0;
        check(fails(u, "no frame composed"), "CHECK: nothing composed");
        u = t;
        u.projection = 2;
        check(fails(u, "the game's projection isn't the recorded eye edges"), "CHECK: the projection mismatch");
    }
    return test_result();
}
