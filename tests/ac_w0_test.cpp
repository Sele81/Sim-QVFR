// Assetto Corsa's mod, W0's pure parts (src/games/ac/mod_w0_logic.h): its settings (defaults, clamps), the room beside
// each eye from the launch's layout (this headset's built ini: periphery 50%, focus 35% -> the focus view 0.7 of the eye;
// a focus view wider than ac_room_percent, a taller one, no layout), and the verdict line (PASS with both depth-copy
// checks, and each CHECK reason: a check failed or not run, unseen readers left as they are or not copied).
// Also Assetto Corsa's identity for this path: no features.multiView (the layer's room beside the eye must not apply).
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "games/ac/game.h"
#include "games/ac/mod_w0_logic.h"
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
        check(mid_outcome(1, GridKind::TooUniform) == 0 && mid_outcome(1, GridKind::Squeezed) == 2 &&
                  mid_outcome(1, GridKind::Same) == 1 && mid_outcome(2, GridKind::Same) == 2 &&
                  mid_outcome(1, GridKind::Unknown) == 1,
              "the mid-scene outcome: not judged on a uniform depth, FAIL when squeezed, else the compare's");
    }
    // ---- Its identity on this path ----
    check(!ac::kGame.features.multiView && !ac::kGame.features.multiViewSwitch &&
              ac::kGame.qvfrImage == simqvfr::games::QvfrImage::SeparateViews,
          "Assetto Corsa: separate views, no features.multiView (the layer's room beside the eye doesn't apply: the mod "
          "offers the periphery's size, qvfr_focus_own_targets), no multi-view badge yet");
    return test_result();
}
