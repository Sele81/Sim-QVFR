// Assetto Corsa's mod, W0's pure parts (src/games/ac/mod_w0_logic.h): its settings (defaults, clamps), the room beside
// each eye from the launch's layout (this headset's built ini: periphery 50%, focus 35% -> the focus view 0.7 of the eye;
// a focus view wider than ac_room_percent, a taller one, no layout), and the verdict line (PASS, and each CHECK reason).
// Also Assetto Corsa's identity for this path: no features.multiView (the layer's room beside the eye must not apply).
#include <cstdint>
#include <cstdio>
#include <string>

#include "games/ac/game.h"
#include "games/ac/mod_w0_logic.h"
#include "test_util.h"

using namespace acmod;

int SIM_QVFR_TEST_MAIN() {
    char what[512];
    // ---- Settings ----
    {
        const W0Settings d = w0_settings(-1, -1, -1, -1);
        check(d.widen && d.roomPercent == 70 && d.reportAsked && !d.save,
              "unset: widened, room 70% of the eye, GetDesc answering the asked size, nothing saved");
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
        bool pass = false;
        std::string line = w0_verdict(t, pass);
        check(pass && line == "W0: 3 textures widened (+200.0 MB), eye viewports stock, dims twin on 2.00 draws a frame, 0 "
                              "unhandled size readers, twins 95.0% of scene draws -> PASS",
              ("PASS: " + line).c_str());
        W0Tally bad = t;
        bad.sceneWidened = false;
        bad.sceneViewportsOther = 4;
        bad.unhandled = 2;
        bad.resolvesWidened = 1;
        bad.sceneDrawsVsTwin = 70;
        bad.cameraScreen[0] = 5190;
        line = w0_verdict(bad, pass);
        check(!pass && line.find("eye viewports NOT stock") != std::string::npos &&
                  line.find("-> CHECK (the eye's scene target or depth isn't widened") != std::string::npos &&
                  line.find("4 eye-scene viewports not 0,0 2595x2084") != std::string::npos &&
                  line.find("2 draws read a widened texture's size without a twin") != std::string::npos &&
                  line.find("1 ResolveSubresource calls") != std::string::npos &&
                  line.find("vertex twins on 7.0% of scene draws") != std::string::npos &&
                  line.find("cbCamera's screen 5190x2084, not the offered 2595x2084") != std::string::npos,
              ("CHECK, each reason named: " + line).c_str());
    }
    // ---- Its identity on this path ----
    check(!ac::kGame.features.multiView && !ac::kGame.features.multiViewSwitch &&
              ac::kGame.qvfrImage == simqvfr::games::QvfrImage::SeparateViews,
          "Assetto Corsa: separate views, no features.multiView (the layer's room beside the eye doesn't apply: the mod "
          "offers the periphery's size, qvfr_focus_own_targets), no multi-view badge yet");
    return test_result();
}
