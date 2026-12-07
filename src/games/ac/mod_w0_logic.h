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
    bool unseenCopy = true;       // ac_unseen_copy: a shader the core never saw made that reads a widened multisampled
                                  // texture reads an asked-size copy of it (0: as it is, for A/B)
    bool anyBind = true;          // ac_widen_any_bind: every eye-size multisampled texture widened, whatever its bind
                                  // flags (CSP's read-only copy of the depth too); 0: render targets and depths only
                                  // (0.3.3's rule, for A/B)
    bool copyFix = true;          // ac_copy_fix: a copy or resolve between a widened texture and one of the asked size
                                  // (which D3D11 drops) done by W0 on the eye's part; 0: observed and logged only
    static constexpr uint32_t kMinRoomPercent = 10, kMaxRoomPercent = 200;
};

// The settings as given (each -1 when unset), clamped.
inline W0Settings w0_settings(int widen, long long roomPercent, int reportAsked, int save, int unseenCopy = -1,
                              int anyBind = -1, int copyFix = -1) {
    W0Settings s;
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
    pass = failed.empty();
    const double perFrame = t.sceneFrames ? static_cast<double>(t.dimsDraws) / t.sceneFrames : 0.0;
    const double copiesPerFrame = t.sceneFrames ? static_cast<double>(t.copies) / t.sceneFrames : 0.0;
    const std::string negative = t.negativeCheck == 1   ? ", negative control FAIL as it must"
                                 : t.negativeCheck == 2 ? ", negative control PASSED (the check can't tell a squeezed "
                                                          "copy at that frame)"
                                                        : "";
    return printf_string("W0: %llu textures widened (+%.1f MB), eye viewports %s, dims twin on %.2f draws a frame, %llu "
                         "unhandled size readers, unseen readers %llu (copies %.2f a frame), twins %.1f%% of scene draws, "
                         "the game's copies and resolves on widened textures %llu through / %llu replaced / %llu dropped "
                         "-> %s",
                         static_cast<unsigned long long>(t.texturesWidened), t.extraBytes / (1024.0 * 1024.0),
                         t.sceneViewportsOther ? "NOT stock" : "stock", perFrame,
                         static_cast<unsigned long long>(t.unhandled), static_cast<unsigned long long>(t.unseenReaders),
                         copiesPerFrame, twins, static_cast<unsigned long long>(t.copiesThrough),
                         static_cast<unsigned long long>(t.copiesReplaced),
                         static_cast<unsigned long long>(t.copiesFailed),
                         pass ? ("PASS (post copy, mid-scene copy" + negative + ")").c_str()
                              : ("CHECK (" + failed + "; checks: post copy " + check_word(t.postCheck) +
                                 ", mid-scene copy " + check_word(t.midCheck) + negative + ")")
                                    .c_str());
}

}  // namespace acmod
