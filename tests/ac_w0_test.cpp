// Assetto Corsa's mod, W0's pure parts (src/games/ac/mod_w0_logic.h): its settings (defaults, clamps), the room beside
// each eye from the launch's layout (this headset's built ini: periphery 50%, focus 35% -> the focus view 0.7 of the eye;
// a focus view wider than ac_room_percent, a taller one, no layout), and the verdict line (PASS with both depth-copy
// checks, and each CHECK reason: a check failed or not run, unseen readers left as they are or not copied).
// Also Assetto Corsa's identity for this path: no features.multiView (the layer's room beside the eye must not apply).
// W1's pure parts (src/games/ac/mod_w1_logic.h, 0.4.0): its settings, the second view's viewport and scissors, the compared
// width, the compare's PASS rule, the verdict (PASS, and each CHECK reason); the mid-scene grid judged at low contrast
// when 1:1 and squeezed are told apart (a cockpit's raw depth).
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "games/ac/game.h"
#include "games/ac/mod_w0_logic.h"
#include "games/ac/mod_w1_logic.h"
#include "test_util.h"

using namespace acmod;

int SIM_QVFR_TEST_MAIN() {
    char what[512];
    // ---- Settings ----
    {
        const W0Settings d = w0_settings(-1, -1, -1, -1);
        check(d.widen && d.roomPercent == 70 && d.reportAsked && !d.save && d.unseenCopy,
              "unset: widened, room 70% of the eye, GetDesc answering the asked size, nothing saved, unseen readers "
              "copied");
        check(!w0_settings(-1, -1, -1, -1, 0).unseenCopy && w0_settings(-1, -1, -1, -1, 1).unseenCopy,
              "ac_unseen_copy 0 / 1");
        check(!d.checks && w0_settings(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 1).checks,
              "ac_checks (0.9.0): off by default (a player's launch: no self-checks), 1 turns them on");
        const W0Settings o = w0_settings(0, 5, 0, 1), big = w0_settings(1, 999, 1, 0);
        check(!o.widen && o.roomPercent == W0Settings::kMinRoomPercent && !o.reportAsked && o.save &&
                  big.roomPercent == W0Settings::kMaxRoomPercent,
              "set: as given, the room clamped to 10..200%");
    }
    // ---- The room ----
    {
        // This headset at the built ini's sizes: native 5190x4168, periphery 50% -> 2595x2084, focus 35% -> 1817x1459.
        const LayoutScales l = {0.5, 0.35, 0.35, 1, 1};
        const Room r = room_for(2595, 2084, l, 70);
        std::snprintf(what, sizeof(what), "2595x2084 at 50/35: the focus view %ux%u, needs %u, room %u x %u", r.focusW,
                      r.focusH, r.neededW, r.width, r.height);
        check(r.focusW == 1817 && r.focusH == 1459 && r.neededW == 1833 && r.width == 1840 && r.height == 0, what);
        const Room small = room_for(2595, 2084, l, 20);
        check(small.width == 1840, "ac_room_percent below what the focus view needs: the need wins");
        const Room wide = room_for(2595, 2084, l, 100);
        check(wide.width == 2600, "ac_room_percent above it: that share (2595, rounded up to 8)");
        const LayoutScales tall = {0.4, 0.5, 0.5, 1, 1};
        const Room t = room_for(2076, 1667, tall, 70);
        std::snprintf(what, sizeof(what), "periphery 40%%, focus 50%%: the focus view %ux%u taller than the eye 1667: room %u "
                                          "x %u",
                      t.focusW, t.focusH, t.width, t.height);
        check(t.focusW == 2595 && t.focusH == 2084 && t.width == 2616 && t.height == align_up(2084 - 1667 + kRoomMargin, 8),
              what);
        const Room none = room_for(2595, 2084, LayoutScales{}, 70);
        check(none.focusW == 0 && none.width == align_up(1817, 8) && none.height == 0,
              "no layout known: ac_room_percent alone");
        const LayoutScales cropped = {0.5, 0.35, 0.35, 0.9, 0.9};
        const Room c = room_for(2336, 1876, cropped, 70);
        check(c.focusW == 1817 && c.width == 1840, "the FOV crop: the native eye from the cropped periphery");
    }
    // ---- The verdict ----
    {
        W0Tally t;
        t.texturesWidened = 3;
        t.extraBytes = 200ull << 20;
        t.sceneWidened = t.depthWidened = true;
        t.sceneFrames = 600;
        t.sceneViewports = 6000;
        t.dimsDraws = 1200;
        t.sceneDraws = 1000;
        t.sceneDrawsVsTwin = 950;
        t.cameraRead = true;
        t.cameraScreen[0] = 2595;
        t.cameraScreen[1] = 2084;
        t.offeredW = 2595;
        t.offeredH = 2084;
        t.unseenReaders = 1;
        t.copies = 1200;
        t.postCheck = t.midCheck = t.negativeCheck = 1;
        t.copiesThrough = 1200;
        t.resolvesWidened = 2;  // replaced or through: not a failure by itself
        bool pass = false;
        std::string line = w0_verdict(t, pass);
        check(pass && line == "W0: 3 textures widened (+200.0 MB), eye viewports stock, dims twin on 2.00 draws a frame, 0 "
                              "unhandled size readers, unseen readers 1 (copies 2.00 a frame), twins 95.0% of scene draws, "
                              "the game's copies and resolves on widened textures 1200 through / 0 replaced / 0 dropped "
                              "-> PASS (post copy, mid-scene copy, negative control FAIL as it must)",
              ("PASS: " + line).c_str());
        W0Tally noNegative = t;
        noNegative.negativeCheck = 0;
        line = w0_verdict(noNegative, pass);
        check(pass && line.find("-> PASS (post copy, mid-scene copy)") != std::string::npos,
              ("PASS without a negative control (not drawn again): " + line).c_str());
        W0Tally blind = t;
        blind.negativeCheck = 2;
        line = w0_verdict(blind, pass);
        check(pass && line.find("negative control PASSED (the check can't tell a squeezed copy at that frame)") !=
                          std::string::npos,
              ("a negative control that passed is said (the check can't tell there): " + line).c_str());
        W0Tally mid = t;
        mid.midCheck = 2;
        mid.notCopied = 600;
        line = w0_verdict(mid, pass);
        check(!pass && line.find("the mid-scene depth copy isn't the eye's depth") != std::string::npos &&
                  line.find("600 reads of a widened texture by shaders the core never saw made left as they are "
                            "(ac_unseen_copy 0)") != std::string::npos &&
                  line.find("checks: post copy PASS, mid-scene copy FAIL") != std::string::npos,
              ("CHECK: the mid-scene copy FAIL (ac_unseen_copy 0): " + line).c_str());
        W0Tally unchecked = t;
        unchecked.postCheck = 0;
        unchecked.copiesSkipped = 3;
        line = w0_verdict(unchecked, pass);
        check(!pass && line.find("the post's depth copy wasn't checked") != std::string::npos &&
                  line.find("3 reads of a widened texture by shaders the core never saw made not copied") !=
                      std::string::npos &&
                  line.find("checks: post copy not checked, mid-scene copy PASS") != std::string::npos,
              ("CHECK: a check not run, views not copied: " + line).c_str());
        W0Tally bad = t;
        bad.sceneWidened = false;
        bad.sceneViewportsOther = 4;
        bad.unhandled = 2;
        bad.copiesFailed = 1200;
        bad.sceneDrawsVsTwin = 70;
        bad.cameraScreen[0] = 5190;
        line = w0_verdict(bad, pass);
        check(!pass && line.find("eye viewports NOT stock") != std::string::npos &&
                  line.find("-> CHECK (the eye's scene target or depth isn't widened") != std::string::npos &&
                  line.find("4 eye-scene viewports not 0,0 2595x2084") != std::string::npos &&
                  line.find("2 draws read a widened texture's size without a twin") != std::string::npos &&
                  line.find("1200 copies or resolves on a widened texture dropped (neither through with matching sizes "
                            "nor replaced") != std::string::npos &&
                  line.find("vertex twins on 7.0% of scene draws") != std::string::npos &&
                  line.find("cbCamera's screen 5190x2084, not the offered 2595x2084") != std::string::npos,
              ("CHECK, each reason named: " + line).c_str());
    }
    // ---- The game's copies and resolves around widened textures ----
    {
        CopySide wideDepth, readCopy, wideCopy, plainDrawable, wideColour, plainResolve;
        wideDepth = {true, true, 39, 4, 4435, 2084, 2595, 2084, 0x48, 0, 1};
        readCopy = {true, false, 39, 4, 2595, 2084, 2595, 2084, 0x8, 0, 1};      // CSP's read-only copy, as asked
        wideCopy = {true, true, 39, 4, 4435, 2084, 2595, 2084, 0x8, 0, 1};       // the same widened
        plainDrawable = {true, false, 39, 4, 2595, 2084, 2595, 2084, 0x48, 0, 1};
        wideColour = {true, true, 10, 4, 4435, 2084, 2595, 2084, 0x28, 0, 1};
        plainResolve = {true, false, 10, 1, 2595, 2084, 2595, 2084, 0x28, 0, 1};
        check(plan_copy(wideDepth, wideCopy, false, true, true) == CopyPlan::Through,
              "both widened, the same real size: through");
        check(plan_copy(wideDepth, readCopy, false, true, false) == CopyPlan::Cannot &&
                  plan_copy(wideDepth, readCopy, false, false, false) == CopyPlan::Fails,
              "widened -> a read-only copy as asked: cannot (no draw writes it); ac_copy_fix 0: dropped");
        check(plan_copy(wideDepth, plainDrawable, false, true, true) == CopyPlan::Replace &&
                  plan_copy(plainDrawable, wideDepth, false, true, true) == CopyPlan::Replace,
              "widened <-> a drawable texture of the asked size: replaced (either way)");
        check(plan_copy(wideDepth, plainDrawable, true, true, true) == CopyPlan::ThroughStockFails &&
                  plan_copy(wideColour, plainResolve, false, true, true) == CopyPlan::ThroughStockFails,
              "a region of a multisampled texture, or different sample counts: through (refused at any size)");
        check(plan_copy(plainDrawable, readCopy, false, true, false) == CopyPlan::Through,
              "neither widened: through");
        check(plan_resolve(wideColour, plainResolve, true, true) == CopyPlan::Replace &&
                  plan_resolve(wideColour, plainResolve, false, true) == CopyPlan::Fails &&
                  plan_resolve(wideColour, plainResolve, true, false) == CopyPlan::Cannot,
              "a resolve from a widened source into the asked size: replaced (0: dropped; no render target: cannot)");
        CopySide otherSize = plainResolve;
        otherSize.width = otherSize.askedW = 1024;
        check(plan_resolve(wideColour, otherSize, true, true) == CopyPlan::ThroughStockFails,
              "a resolve between the game's own different sizes: through (stock fails it too)");
        const W0Settings s = w0_settings(-1, -1, -1, -1, -1, 0, 0);
        check(w0_settings(-1, -1, -1, -1).anyBind && w0_settings(-1, -1, -1, -1).copyFix && !s.anyBind && !s.copyFix,
              "ac_widen_any_bind and ac_copy_fix: on unless set to 0");
    }
    // ---- What a pass's shader is fed: sizes in its constants (0.3.5) ----
    {
        check(w0_settings(-1, -1, -1, -1).depthCopyFix && !w0_settings(-1, -1, -1, -1, -1, -1, -1, 0).depthCopyFix,
              "ac_depth_copy_fix: on unless set to 0");
        // Custom Shaders Patch's cbData { gRegion@0, gSize@16 } as the headset fed it (the real width) and as asked.
        const float real[8] = {0, 0, 1, 1, 4435, 2084, 0, 0}, asked[8] = {0, 0, 1, 1, 2595, 2084, 0, 0};
        std::string t1, t2, t3, t4;
        const SizeHint h1 = flag_sizes(real, 8, 0, 4435, 2595, t1), h2 = flag_sizes(asked, 8, 0, 4435, 2595, t2);
        std::snprintf(what, sizeof(what), "the real width at +16: %s (%s); the asked: %s (%s)", size_hint_name(h1),
                      t1.c_str(), size_hint_name(h2), t2.c_str());
        check(h1 == SizeHint::Real && t1 == "gSize-like value 4435 at +16 (the REAL width)" && h2 == SizeHint::Asked &&
                  t2 == "gSize-like value 2595 at +16 (the asked width)",
              what);
        const float other[6] = {1.0f / 4435, 2595.0f / 4435, 4435.0f / 2595, 1.0f / 2595, 1920, 0.5f};
        const SizeHint h3 = flag_sizes(other, 6, 32, 4435, 2595, t3);
        std::snprintf(what, sizeof(what), "reciprocals and ratios flagged at their offsets (from +32): %s -> %s", t3.c_str(),
                      size_hint_name(h3));
        check(h3 == SizeHint::Real && t3.find("at +32 (1 / the REAL width)") != std::string::npos &&
                  t3.find("at +36 (asked / real)") != std::string::npos &&
                  t3.find("at +40 (real / asked)") != std::string::npos &&
                  t3.find("at +44 (1 / the asked width)") != std::string::npos && t3.find("1920") == std::string::npos,
              what);
        const float none[4] = {1, 2, 3, 1920};
        check(flag_sizes(none, 4, 0, 4435, 2595, t4) == SizeHint::None && t4.empty(), "no width-like value: None");
    }
    // ---- The mid-scene check's grid: contrast and the squeeze detector ----
    {
        // A depth over a 64-wide eye (real 100): a ramp with steps; B as the eye's own, as squeezed, as uniform.
        const uint32_t eyeW = 64, realW = 100, rows = 8;
        const auto depth = [](uint32_t x, uint32_t y) { return 0.2f + 0.01f * static_cast<float>((x * 7 + y * 3) % 50); };
        std::vector<GridPoint> same, squeezed, flat;
        for (uint32_t y = 0; y < rows; ++y)
            for (uint32_t x = 0; x < eyeW; ++x) {
                const uint32_t sx = static_cast<uint32_t>((x + 0.5) * realW / eyeW);
                const bool valid = sx < eyeW;
                GridPoint p;
                p.a = depth(x, y);
                p.s = valid ? depth(sx, y) : depth(eyeW - 1, y);
                p.valid = valid ? 1.0f : 0.0f;
                p.b = p.a;
                same.push_back(p);
                p.b = valid ? p.s : 1.0f;  // the squeezed copy: the eye's depth at sx, far past the eye's part
                squeezed.push_back(p);
                p.a = p.b = p.s = 0.9995f;
                flat.push_back(p);
            }
        const GridVerdict vs = grid_verdict(same.data(), same.size(), realW, eyeW),
                          vq = grid_verdict(squeezed.data(), squeezed.size(), realW, eyeW),
                          vf = grid_verdict(flat.data(), flat.size(), realW, eyeW);
        std::snprintf(what, sizeof(what), "the grid: the eye's own %s; squeezed %s; uniform %s", grid_text(vs).c_str(),
                      grid_text(vq).c_str(), grid_text(vf).c_str());
        check(vs.kind == GridKind::Same && vq.kind == GridKind::Squeezed && vf.kind == GridKind::TooUniform &&
                  grid_text(vq).find("-> the copy is the eye's depth squeezed to 0.640 of its width") != std::string::npos &&
                  grid_text(vf).find("-> not judged: the depth is too uniform at this moment") != std::string::npos,
              what);
        // A copy that averages its samples (CSP's) against sample 0: a few edge points differ, still the eye's own.
        std::vector<GridPoint> edges = same;
        for (size_t i = 0; i < edges.size(); i += 40)
            edges[i].b += 0.05f;
        check(grid_verdict(edges.data(), edges.size(), realW, eyeW).kind == GridKind::Same,
              "a few edge points apart (2.5%): still the eye's own (the closest 95% judged)");
        // A cockpit's raw depth (0.4.0): a contrast of ~0.005 near 1, the copy the eye's own: judged 1:1 (the squeezed
        // picture 6% of the contrast away); squeezed alike; told apart by less than 3% of the contrast: not judged.
        {
            std::vector<GridPoint> low, lowSq, lowFlat;
            for (const GridPoint& q : same) {
                GridPoint p = q;
                p.a = 0.995f + (q.a - 0.2f) * 0.01f;
                p.s = 0.995f + (q.s - 0.2f) * 0.01f;
                p.b = p.a;
                low.push_back(p);
                p.b = p.valid > 0.5f ? p.s : 1.0f;
                lowSq.push_back(p);
                p.b = p.a;
                p.s = p.a + 1e-6f;  // the two pictures alike (a uniform patch): no judgement
                lowFlat.push_back(p);
            }
            const GridVerdict l1 = grid_verdict(low.data(), low.size(), realW, eyeW),
                              l2 = grid_verdict(lowSq.data(), lowSq.size(), realW, eyeW),
                              l3 = grid_verdict(lowFlat.data(), lowFlat.size(), realW, eyeW);
            std::snprintf(what, sizeof(what), "the grid at low contrast: the eye's own %s; squeezed %s; alike %s",
                          grid_text(l1).c_str(), grid_text(l2).c_str(), grid_text(l3).c_str());
            check(l1.contrast < kGridMinContrast && l1.kind == GridKind::Same && l2.kind == GridKind::Squeezed &&
                      l3.kind == GridKind::TooUniform,
                  what);
        }
        check(mid_outcome(1, GridKind::TooUniform) == 0 && mid_outcome(1, GridKind::Squeezed) == 2 &&
                  mid_outcome(1, GridKind::Same) == 1 && mid_outcome(2, GridKind::Same) == 2 &&
                  mid_outcome(1, GridKind::Unknown) == 1,
              "the mid-scene outcome: not judged on a uniform depth, FAIL when squeezed, else the compare's");
    }
    // ---- The constants dump's size-like values (0.3.6) ----
    {
        check(w0_settings(-1, -1, -1, -1).stretchMeasure && !w0_settings(-1, -1, -1, -1).dumpShaders &&
                  !w0_settings(-1, -1, -1, -1, -1, -1, -1, -1, 0).stretchMeasure &&
                  w0_settings(-1, -1, -1, -1, -1, -1, -1, -1, -1, 1).dumpShaders,
              "ac_stretch_measure on and ac_dump_shaders off unless set");
        const SizeSet sizes = {4435, 2595, 2084, 2084};
        uint32_t w[12] = {};
        const float fl[8] = {4435, 1.0f / 2595, 2217.5f, 4435.0f / 2595, 2084, 0.5f, 1.0f / 1042, 7};
        std::memcpy(w, fl, sizeof(fl));
        w[8] = 2595;  // as int32
        w[9] = 1297;  // half the asked width, as int32 (1297.5 within 0.5)
        w[10] = 1;
        w[11] = 0;
        const std::string f = flag_values(w, 12, 16, sizes);
        std::snprintf(what, sizeof(what), "flag_values: %s", f.c_str());
        check(f.find("+16 float 4435 = the REAL width") != std::string::npos &&
                  f.find("+20 float 0.000385356 = 1 / the asked width") != std::string::npos &&
                  f.find("+24 float 2217.5 = half the REAL width") != std::string::npos &&
                  f.find("+28 float 1.70906 = real / asked width") != std::string::npos &&
                  f.find("+32 float 2084 = the height") != std::string::npos &&
                  f.find("+40 float 0.000959693 = 1 / half the height") != std::string::npos &&
                  f.find("+48 int 2595 = the asked width") != std::string::npos &&
                  f.find("+52 int 1297 = half the asked width") != std::string::npos && f.find("+36 ") == std::string::npos &&
                  f.find("+44 ") == std::string::npos && f.find("+56 ") == std::string::npos,
              what);
    }
    // ---- Stretch candidates: the measured geometry (0.3.6) ----
    {
        // A structured picture (not monotone along x) over a 128-wide eye, real 219 (the headset's 0.585).
        const uint32_t eyeW = 128, realW = 219, rows = 32;
        const auto pic = [](uint32_t x, uint32_t y) {
            return 0.5f + 0.3f * static_cast<float>(std::sin(0.37 * x) * std::cos(0.23 * y)) + 0.001f * static_cast<float>(x);
        };
        const auto ramp = [](uint32_t x, uint32_t) { return 0.1f + 0.004f * static_cast<float>(x); };
        // `out`: B from (a, s, x, y, valid). `picture` the source.
        const auto make = [&](auto&& picture, auto&& out) {
            std::vector<MeasurePoint> p;
            for (uint32_t y = 0; y < rows; ++y)
                for (uint32_t x = 0; x < eyeW; ++x) {
                    const uint32_t sx = static_cast<uint32_t>((x + 0.5) * realW / eyeW);
                    MeasurePoint q;
                    q.a0 = q.aAvg = picture(x, y);
                    q.s0 = q.sAvg = picture(std::min(sx, eyeW - 1), y);
                    q.valid = sx < eyeW ? 1.0f : 0.0f;
                    q.b = out(q.aAvg, q.sAvg, x, y, sx < eyeW);
                    p.push_back(q);
                }
            return p;
        };
        struct Case {
            const char* name;
            std::vector<MeasurePoint> p;
            bool sample0;
            Geometry want;
            bool byRank;
        };
        const auto copy1 = [](float a, float, uint32_t, uint32_t, bool) { return a; };
        const auto copyS = [](float, float s, uint32_t, uint32_t, bool in) { return in ? s : 1.0f; };
        const auto tone1 = [](float a, float, uint32_t, uint32_t, bool) { return std::exp(3.0f * a); };
        const auto toneS = [](float, float s, uint32_t, uint32_t, bool in) { return in ? std::exp(3.0f * s) : 20.0f; };
        std::vector<Case> cases;
        cases.push_back({"a copy 1:1", make(pic, copy1), true, Geometry::OneToOne, false});
        cases.push_back({"a copy squeezed (the room past the eye: 1.0)", make(pic, copyS), true, Geometry::Squeezed, false});
        cases.push_back({"a tone function 1:1", make(pic, tone1), false, Geometry::OneToOne, true});
        cases.push_back({"a tone function squeezed", make(pic, toneS), false, Geometry::Squeezed, true});
        cases.push_back({"a uniform picture", make([](uint32_t, uint32_t) { return 0.9995f; }, copy1), true,
                         Geometry::LowContrast, false});
        cases.push_back({"a ramp along x, a tone function squeezed (1:1 and squeezed pictures alike)", make(ramp, toneS),
                         true, Geometry::Undecided, true});
        // The stretch that didn't correct it: the eye's own up to x 70, then the texel there over the rest (a reader
        // that clamps its texel to the asked width, stretched).
        const auto clamp = [&](float a, float, uint32_t x, uint32_t y, bool) { return x < 70 ? a : pic(69, y); };
        cases.push_back({"1:1 on the left only (a clamped reader, stretched)", make(pic, clamp), true, Geometry::Neither,
                         true});
        for (const Case& c : cases) {
            const MeasureVerdict v = measure_verdict(c.p.data(), c.p.size(), c.sample0);
            std::snprintf(what, sizeof(what), "%s: %s", c.name, measure_text(v).c_str());
            check(v.kind == c.want && (c.want == Geometry::LowContrast || v.byRank == c.byRank), what);
        }
        // A colour (the average alone): sample 0 differs from the average, the output is the average.
        std::vector<MeasurePoint> colour = make(pic, copy1);
        for (MeasurePoint& q : colour) {
            q.a0 += 0.2f;
            q.s0 -= 0.2f;
        }
        check(measure_verdict(colour.data(), colour.size(), false).kind == Geometry::OneToOne,
              "a colour source judged by its samples' average");
        check(measure_verdict(colour.data(), 10, true).kind == Geometry::Undecided, "too few points: not judged");
        // The state machine.
        bool retry = false, gaveUp = false;
        check(stretch_next(StretchState::Undecided, Geometry::OneToOne, 1, retry, gaveUp) == StretchState::Fine &&
                  stretch_next(StretchState::Undecided, Geometry::Squeezed, 1, retry, gaveUp) == StretchState::Stretched &&
                  stretch_next(StretchState::Stretched, Geometry::OneToOne, 1, retry, gaveUp) == StretchState::Verified &&
                  stretch_next(StretchState::Stretched, Geometry::Neither, 1, retry, gaveUp) == StretchState::Reverted &&
                  stretch_next(StretchState::Stretched, Geometry::Squeezed, 1, retry, gaveUp) == StretchState::Reverted &&
                  stretch_next(StretchState::Fine, Geometry::Squeezed, 1, retry, gaveUp) == StretchState::Fine &&
                  stretch_next(StretchState::Verified, Geometry::Neither, 1, retry, gaveUp) == StretchState::Verified,
              "undecided -> fine | stretched -> verified | reverted; fine and verified stay");
        const StretchState low = stretch_next(StretchState::Undecided, Geometry::LowContrast, 3, retry, gaveUp);
        check(low == StretchState::Undecided && retry && !gaveUp, "low contrast: tried again");
        const StretchState spent = stretch_next(StretchState::Stretched, Geometry::LowContrast, kStretchMaxTries, retry,
                                                gaveUp);
        check(spent == StretchState::Stretched && !retry && gaveUp,
              "the tries spent: left as it is (stretched, not verified)");
        // 0.3.7: a rescalable candidate (its sample-scale twin): squeezed -> rescaled -> verified | the stretch.
        check(stretch_next(StretchState::Undecided, Geometry::Squeezed, 1, retry, gaveUp, true) == StretchState::Rescaled &&
                  stretch_next(StretchState::Undecided, Geometry::OneToOne, 1, retry, gaveUp, true) == StretchState::Fine &&
                  stretch_next(StretchState::Rescaled, Geometry::OneToOne, 1, retry, gaveUp, true) ==
                      StretchState::RescaleVerified &&
                  stretch_next(StretchState::Rescaled, Geometry::Squeezed, 1, retry, gaveUp, true) == StretchState::Stretched &&
                  stretch_next(StretchState::Rescaled, Geometry::Neither, 1, retry, gaveUp, true) == StretchState::Stretched &&
                  stretch_next(StretchState::RescaleVerified, Geometry::Squeezed, 1, retry, gaveUp, true) ==
                      StretchState::RescaleVerified &&
                  stretch_next(StretchState::NotRead, Geometry::Squeezed, 1, retry, gaveUp, true) == StretchState::NotRead,
              "rescalable: squeezed -> rescaled -> verified | the stretch (the fallback); verified and not read stay");
        const StretchState lowR = stretch_next(StretchState::Rescaled, Geometry::LowContrast, 2, retry, gaveUp, true);
        check(lowR == StretchState::Rescaled && retry && !gaveUp, "rescaled, low contrast: tried again");
    }
    // ---- The stretched copy's exactness (mod_asked_copy.h), as the GPU computes it in float ----
    {
        const uint32_t sizes[2][2] = {{2595, 4435}, {200, 360}};
        for (const auto& sz : sizes) {
            const uint32_t asked = sz[0], real = sz[1];
            const float scale = static_cast<float>(asked) / static_cast<float>(real);  // the copy's cbuffer
            const auto held = [&](uint32_t j) { return static_cast<uint32_t>(std::floor((j + 0.5f) * scale)); };
            uint32_t wrong = 0, neighbourSame = 0;
            for (uint32_t i = 0; i < asked; ++i) {
                const float u = (i + 0.5f) / static_cast<float>(asked);  // a full-screen pass's texture coordinate
                const auto j = static_cast<uint32_t>(std::floor(u * static_cast<float>(real)));  // floor(u * realW)
                wrong += held(j) != i ? 1 : 0;
                neighbourSame += j + 1 < real && held(j + 1) == i ? 1 : 0;  // a filter's "next texel" in source units
            }
            std::snprintf(what, sizeof(what), "asked %u, real %u: a reader taking floor(u * real) reads the eye's own texel "
                                              "at every pixel (%u wrong); its next texel in source units is the same eye "
                                              "texel at %u of %u pixels (a neighbour-reading filter's limit)",
                          asked, real, wrong, neighbourSame, asked);
            check(wrong == 0 && neighbourSame > 0 && neighbourSame < asked, what);
        }
    }
    // ---- The verdict with stretch candidates ----
    {
        W0Tally t;
        t.texturesWidened = 3;
        t.sceneWidened = t.depthWidened = true;
        t.sceneFrames = 600;
        t.postCheck = t.midCheck = 1;
        t.stretchFine = 3;
        t.stretchVerified = 1;
        bool pass = false;
        std::string line = w0_verdict(t, pass);
        check(pass && line.find(" 0 dropped, stretch candidates 3 fine / 1 stretched / 0 undecided / 0 reverted -> PASS") !=
                          std::string::npos,
              ("every candidate judged: PASS, the counts said: " + line).c_str());
        t.stretchUndecided = 1;
        t.stretchReverted = 2;
        line = w0_verdict(t, pass);
        check(!pass && line.find("1 stretch candidates not judged yet") != std::string::npos &&
                  line.find("2 stretch candidates squeezed and not corrected by the stretch") != std::string::npos,
              ("a candidate undecided or reverted: CHECK: " + line).c_str());
        // 0.3.7: rescaled-and-verified and not-read candidates pass; the line names them only when there are any.
        t.stretchUndecided = t.stretchReverted = 0;
        t.stretchRescaled = 2;
        t.stretchNotRead = 1;
        line = w0_verdict(t, pass);
        check(pass && line.find(" 0 dropped, stretch candidates 3 fine / 1 stretched / 0 undecided / 0 reverted / 2 rescaled "
                                "/ 1 not read -> PASS") != std::string::npos,
              ("rescaled and not-read candidates: PASS, counted: " + line).c_str());
    }
    // ---- Its identity on this path ----
    check(!ac::kGame.features.multiView && ac::kGame.features.multiViewSwitch &&
              ac::kGame.qvfrImage == simqvfr::games::QvfrImage::SeparateViews,
          "Assetto Corsa: separate views, no features.multiView (the layer's room beside the eye doesn't apply: the mod "
          "offers the periphery's size, qvfr_focus_own_targets), the multi-view Rendering card (multiViewSwitch: the "
          "focus view drawn with each eye since 0.9.0)");
    // ---- W1 (0.4.0) ----
    {
        const W1Settings d = w1_settings(-1);
        check(!d.on && !d.instancing && !d.ab && !d.viewsPerDraw && d.pixelTwins && d.compareEvery == 150,
              "W1 unset: off by itself (W2, on by default, turns it on), the service's backend, no A/B frames (0.9.0), "
              "NVIDIA's two views kept on across a run, pixel twins, compares every 150 scene frames (with ac_checks)");
        const W1Settings o = w1_settings(1, 1, 0, 1, 0);
        check(o.on && o.instancing && !o.ab && o.viewsPerDraw && !o.pixelTwins, "W1 set: as given");
        check(w1_instancing_doubles(2) && w1_instancing_doubles(3) && w1_instancing_doubles(4) &&
                  w1_instancing_doubles(5) && !w1_instancing_doubles(6) && !w1_instancing_doubles(7) &&
                  !w1_instancing_doubles(19),
              "instancing doubles Draw, DrawIndexed and their instanced forms; not the indirect ones nor DrawAuto");
        const float vp[4] = {0, 0, 2595, 2084};
        float moved[4];
        w1_shift(vp, 2595, moved);
        const long r[4] = {10, 20, 2000, 2084};
        long rm[4];
        w1_shift_rect(r, 2595, rm);
        check(moved[0] == 2595 && moved[1] == 0 && moved[2] == 2595 && moved[3] == 2084 && rm[0] == 2605 && rm[1] == 20 &&
                  rm[2] == 4595 && rm[3] == 2084,
              "the second view's viewport and scissor: the game's moved right by the asked width");
        check(w1_compare_width(2595, 4435) == 1840 && w1_compare_width(200, 360) == 160 && w1_compare_width(100, 400) == 100 &&
                  w1_compare_width(200, 200) == 0,
              "the compared width: the room's, at most the eye's");
        check(w1_compare_pass(1.0, 1.0, 0.0, 0, 0) && w1_compare_pass(1.009, 0.991, 1.9, 0, 0) &&
                  !w1_compare_pass(1.02, 1.0, 0.0, 0, 0) && !w1_compare_pass(1.0, 0.98, 0.0, 0, 0) &&
                  !w1_compare_pass(1.0, 1.0, 2.5, 0, 0) && !w1_compare_pass(1.0, 1.0, 0.0, 1, 0),
              "the compare's PASS: brightness and cell median within 0.01, differing cells at most 2%, alignment 0,0");
        W1Tally t;
        t.nvidia = true;
        t.sceneFrames = 600;
        t.sceneDraws = 600000;
        t.doubled = 600000;
        t.skips[static_cast<uint32_t>(W1Skip::OffFrame)] = 30000;
        t.positionTwins = 500000;
        t.colour.add(1.0, 1.0, 0.0, true);
        t.colour.add(1.002, 0.999, 0.1, true);
        t.depth.add(1.0, 1.0, 0.0, true);
        t.depth.add(1.0, 1.0, 0.0, true);
        t.cpuMs = 0.8;
        t.gpuOn = 4.1;
        t.gpuOff = 3.0;
        t.gpuOnFrames = t.gpuOffFrames = 30;
        t.toggles = 4;
        bool pass = false;
        const std::string ok = w1_verdict(t, pass);
        std::snprintf(what, sizeof(what), "W1 verdict: %s", ok.c_str());
        check(pass && ok.find("W1: NVIDIA's multi-view rendering, doubled 100.0% of scene draws (600000 of 600000; eye "
                              "alone: an A/B frame without it 30000)") != std::string::npos &&
                  ok.find("compares colour 2/2 PASS (worst: brightness 1.0020, cell median 0.9990, differing 0.10%), "
                          "depth 2/2 PASS") != std::string::npos &&
                  ok.find("GPU (the eyes' scene parts) 4.100 ms a frame with it, 3.000 without (+1.100 ms, 30/30 A/B "
                          "frames)") != std::string::npos &&
                  ok.find("-> PASS (the room is the eye's own picture; the eye's part stock)") != std::string::npos,
              what);
        W1Tally c = t;
        c.doubled = 590000;
        c.skips[static_cast<uint32_t>(W1Skip::VsRefused)] = 10000;
        c.positionNoTwin = 3;
        c.depth.add(1.05, 1.0, 0.0, false);
        const std::string bad = w1_verdict(c, pass);
        std::snprintf(what, sizeof(what), "W1 verdict CHECK: %s", bad.c_str());
        check(!pass && bad.find("a vertex shader the service refused a twin 10000") != std::string::npos &&
                  bad.find("-> CHECK (98.3% of scene draws doubled (under 99%") != std::string::npos &&
                  bad.find("3 doubled draws whose pixel shader reads SV_Position without a twin") != std::string::npos &&
                  bad.find("room vs eye compares failed: colour 0, depth 1") != std::string::npos,
              what);
        W1Tally e;
        const std::string none = w1_verdict(e, pass);
        check(!pass && none.find("W1: instancing,") != std::string::npos &&
                  none.find("no scene draw into widened targets seen") != std::string::npos &&
                  none.find("too few compares yet (colour 0, depth 0 PASS; 2 of each wanted)") != std::string::npos &&
                  none.find("GPU not timed yet") != std::string::npos,
              "W1 verdict with nothing seen: CHECK, no draws, no compares");
        check(std::string(w1_skip_name(W1Skip::Indirect)) == "indirect or DrawAuto with instancing" &&
                  std::string(w1_skip_name(W1Skip::None)) == "doubled",
              "the eye-alone reasons' names");
    }
    return test_result();
}
