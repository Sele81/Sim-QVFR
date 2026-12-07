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
#include <string>

#include "mod_probe_logic.h"

namespace acmod {

// ---- Settings ----

struct W0Settings {
    bool widen = true;            // ac_widen: the eye-size multisampled textures made wider (0: as the game asks)
    uint32_t roomPercent = 70;    // ac_room_percent: the extra width as a share of the eye's (at least what the focus
                                  // view needs at the launch's layout)
    bool reportAsked = true;      // ac_widen_report_asked: a widened texture's GetDesc answers the size the game asked
    bool save = false;            // ac_save: eye 0's final saved at the scene frames ac_probe_at names (a developer's)
    static constexpr uint32_t kMinRoomPercent = 10, kMaxRoomPercent = 200;
};

// The settings as given (each -1 when unset), clamped.
inline W0Settings w0_settings(int widen, long long roomPercent, int reportAsked, int save) {
    W0Settings s;
    if (widen >= 0)
        s.widen = widen != 0;
    if (roomPercent >= 0)
        s.roomPercent = static_cast<uint32_t>(
            std::clamp<long long>(roomPercent, W0Settings::kMinRoomPercent, W0Settings::kMaxRoomPercent));
    if (reportAsked >= 0)
        s.reportAsked = reportAsked != 0;
    if (save >= 0)
        s.save = save != 0;
    return s;
}

// ---- The room ----

// The launch's layout as far as the room needs it (SqvfrLayout's): the periphery's and the focus view's linear scales
// of the native eye, and the periphery's kept share (the FOV crop).
struct LayoutScales {
    double outer = 0, focus = 0, focusHeight = 0, cropWidth = 1, cropHeight = 1;
};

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
    bool cameraRead = false;
    float cameraScreen[2] = {};       // cbCamera's screen size (+224)
    uint32_t offeredW = 0, offeredH = 0;
};

// "W0: N textures widened (+X MB), eye viewports stock, dims twin on K draws a frame, 0 unhandled size readers, twins V%
// of scene draws -> PASS|CHECK (what failed)".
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
    if (t.resolvesWidened)
        fail(printf_string("%llu ResolveSubresource calls on a widened texture",
                           static_cast<unsigned long long>(t.resolvesWidened)));
    const double twins = t.sceneDraws ? 100.0 * t.sceneDrawsVsTwin / t.sceneDraws : 0.0;
    if (t.sceneDraws && twins < 90.0)
        fail(printf_string("vertex twins on %.1f%% of scene draws (the device not hooked from its creation?)", twins));
    if (t.cameraRead && (std::fabs(t.cameraScreen[0] - static_cast<float>(t.offeredW)) > 0.5f ||
                         std::fabs(t.cameraScreen[1] - static_cast<float>(t.offeredH)) > 0.5f))
        fail(printf_string("cbCamera's screen %gx%g, not the offered %ux%u", t.cameraScreen[0], t.cameraScreen[1],
                           t.offeredW, t.offeredH));
    pass = failed.empty();
    const double perFrame = t.sceneFrames ? static_cast<double>(t.dimsDraws) / t.sceneFrames : 0.0;
    return printf_string("W0: %llu textures widened (+%.1f MB), eye viewports %s, dims twin on %.2f draws a frame, %llu "
                         "unhandled size readers, twins %.1f%% of scene draws -> %s",
                         static_cast<unsigned long long>(t.texturesWidened), t.extraBytes / (1024.0 * 1024.0),
                         t.sceneViewportsOther ? "NOT stock" : "stock", perFrame,
                         static_cast<unsigned long long>(t.unhandled), twins,
                         pass ? "PASS" : ("CHECK (" + failed + ")").c_str());
}

}  // namespace acmod
