// Offline check of Assetto Corsa's mod probe, its pure parts (games/ac/mod_probe_logic.h): passes as runs of draws
// into the same targets, the eye rules by structure on a frame shaped as the live game drew it (each eye: a clear of the
// MSAA depth, its scene, a depth-only pass, eye-size non-MSAA side passes and a downsample chain, back to the scene in
// two groups, the post chain and its eye-size 8-bit targets), with and without the depth clears seen, the ambiguous
// cases, and cbCamera's fields, the eyes' off-axis comparison and their distance from 320-byte blobs.
#include <cstdint>
#include <cstring>
#include <string>

#include "games/ac/mod_probe_logic.h"
#include "test_util.h"

using namespace acmod;

namespace {

constexpr uint32_t kW = 5190, kH = 4168, kHalfW = 2595, kHalfH = 2084;  // the offered eye size in the live run
constexpr uint32_t kRgba16f = 10, kRgba8 = 28, kD32 = 40, kR32f = 41, kR11G11B10 = 26;

// Fake D3D11 objects: only their addresses matter.
char objects[64];
const void* obj(int i) { return &objects[i]; }

struct Bind {
    const void* rtv = nullptr;
    Target color;
    const void* dsv = nullptr;
    Target depth;
};

Target target(int resource, uint32_t w, uint32_t h, uint32_t format, uint32_t samples) {
    Target t;
    t.resource = obj(resource);
    t.width = w;
    t.height = h;
    t.format = format;
    t.samples = samples;
    return t;
}

void bind(FrameOutline& f, const Bind& b) {
    TargetKey key;
    key.count = b.rtv ? 1 : 0;
    key.rtv[0] = b.rtv;
    key.dsv = b.dsv;
    f.targets(key, b.rtv != nullptr, b.rtv ? 1 : 0, b.color, b.dsv != nullptr, b.depth);
}

void draws(FrameOutline& f, uint32_t n, int kind = kIndexed, uint32_t instances = 0) {
    bool opened = false;
    for (uint32_t i = 0; i < n; ++i)
        f.draw(kind, instances, opened);
}

void pass(FrameOutline& f, const Bind& b, uint32_t n, int kind = kPlain) {
    bind(f, b);
    draws(f, n, kind);
}

// Views (view i's resource is object i + 32).
const Bind kShadow = {nullptr, {}, obj(1), target(33, 4096, 4096, kD32, 1)};
const Bind kMirror = {obj(2), target(34, 1024, 256, kRgba16f, 4), obj(3), target(35, 1024, 256, kD32, 4)};
const Bind kCube = {obj(4), target(36, 512, 512, kRgba16f, 1), obj(5), target(37, 512, 512, kD32, 1)};
const Bind kScene = {obj(6), target(38, kW, kH, kRgba16f, 4), obj(7), target(39, kW, kH, kD32, 4)};
const Bind kDepthOnly = {nullptr, {}, obj(7), target(39, kW, kH, kD32, 4)};
const Bind kSideR11 = {obj(8), target(40, kW, kH, kR11G11B10, 1), nullptr, {}};
const Bind kChain = {obj(9), target(41, kHalfW, kHalfH, kR11G11B10, 1), nullptr, {}};
const Bind kSideR32 = {obj(10), target(42, kW, kH, kR32f, 1), nullptr, {}};
const Bind kSmall = {obj(11), target(43, 256, 256, kRgba16f, 1), nullptr, {}};
const Bind kPost16 = {obj(12), target(44, kW, kH, kRgba16f, 1), nullptr, {}};
const Bind kFinalA = {obj(13), target(45, kW, kH, kRgba8, 1), nullptr, {}};
const Bind kFinalB = {obj(14), target(46, kW, kH, kRgba8, 1), nullptr, {}};
const Bind kOther8 = {obj(15), target(47, kW, kH, kRgba8, 1), nullptr, {}};
const Bind kWindow = {obj(16), target(48, 3840, 2160, kRgba8, 1), nullptr, {}};

// One eye as the live game drew it: 18 passes, scene draws 406 + 26 + 1 in three groups, 8 side passes between the
// groups (3 of them at the eye's size), ending in its own 8-bit target drawn in three passes.
void eye(FrameOutline& f, const Bind& final, bool clearSeen) {
    if (clearSeen)
        f.clear(true, kScene.depth);
    bind(f, kScene);
    draws(f, 405);
    draws(f, 1, kIndirect);
    pass(f, kDepthOnly, 1);  // side 1
    pass(f, kSideR11, 1);    // side 2, eye size
    pass(f, kChain, 1);      // sides 3-6: a downsample chain
    pass(f, kSmall, 1);
    pass(f, kChain, 1);
    pass(f, kSmall, 1);
    pass(f, kSideR32, 1);  // side 7, eye size
    pass(f, kScene, 26, kIndexed);
    pass(f, kPost16, 1);  // side 8, eye size
    pass(f, kScene, 1);
    pass(f, kPost16, 1);  // the post chain
    pass(f, kChain, 1);
    pass(f, final, 1);
    pass(f, kPost16, 1);
    pass(f, final, 1);
    pass(f, kChain, 1);
    pass(f, final, 1);
}

FrameOutline real_frame(bool clearSeen) {
    FrameOutline f;
    f.begin(kW, kH);
    pass(f, kWindow, 66);  // the desktop window, 8-bit but not the eye's size
    pass(f, kShadow, 300, kIndexed);
    pass(f, kMirror, 80, kIndexed);
    pass(f, kCube, 60, kIndexed);
    f.clear(true, kMirror.depth);  // not the eye's size: not an outline entry
    eye(f, kFinalA, clearSeen);
    eye(f, kFinalB, clearSeen);
    f.finish();
    return f;
}

void check_real_eyes(const FrameOutline& f, const char* what) {
    const auto& eyes = f.eyes();
    const std::string w = std::string(what) + ": ";
    check(eyes.size() == 2, (w + "exactly two eyes").c_str());
    if (eyes.size() != 2)
        return;
    check(eyes[0].sceneGroups == 3 && eyes[1].sceneGroups == 3, (w + "each eye's three scene groups").c_str());
    check(eyes[0].total() == 433 && eyes[1].total() == 433 && eyes[0].draws[kIndirect] == 1,
          (w + "each eye's scene draws across its groups (406 + 26 + 1), one indirect").c_str());
    check(eyes[0].sidePasses == 8 && eyes[0].sideEyeSizeCount == 3 &&
              eyes[0].sideEyeSize.find("pass 6 R11G11B10_FLOAT x1") != std::string::npos &&
              eyes[0].sideEyeSize.find("pass 11 R32_FLOAT x1") != std::string::npos,
          (w + "the side passes between its groups, the eye-size ones with their formats").c_str());
    check(eyes[0].hasFinal && eyes[0].final.resource == kFinalA.color.resource && eyes[0].finalPasses == 3 &&
              eyes[1].hasFinal && eyes[1].final.resource == kFinalB.color.resource && eyes[1].finalPasses == 3,
          (w + "each eye's own final 8-bit target, drawn in three passes").c_str());
    check(eyes[0].firstPass == 4 && eyes[1].firstPass == 22, (w + "each eye from its first scene group").c_str());
    int sceneA = 0, sceneB = 0;
    for (const Pass& p : f.passes()) {
        sceneA += p.scene && p.eye == 0;
        sceneB += p.scene && p.eye == 1;
    }
    check(sceneA == 3 && sceneB == 3, (w + "the scene groups marked with their eye").c_str());
}

void real_frames() {
    const FrameOutline cleared = real_frame(true);
    check(cleared.rule() == EyeRule::Clear && cleared.depth_clears() == 2 && cleared.clears().size() == 2,
          "with the depth clears seen: the clear rule decides (the mirror's clear isn't an entry)");
    check_real_eyes(cleared, "clear rule");
    check(!cleared.eyes().empty() && cleared.eyes()[0].how.find("clear rule") != std::string::npos &&
              cleared.notes().empty(),
          "clear rule: how, and nothing ambiguous");
    check(cleared.rule_counts() == "clear rule 2 eyes (2 eye-size MSAA depth clears), final rule 2 eyes",
          "both rules' counts for the log");
    check(cleared.clears()[0].beforePass == 4 && cleared.passes()[4].eyeStart && cleared.passes()[22].eyeStart &&
              !cleared.passes()[12].eyeStart && !cleared.passes()[14].eyeStart,
          "the eye starts marked for the camera (not the scene's returns)");

    const FrameOutline uncleared = real_frame(false);
    check(uncleared.rule() == EyeRule::Final && uncleared.clears().empty(), "no clear seen: the final rule decides");
    check_real_eyes(uncleared, "final rule");
    check(uncleared.passes()[4].eyeStart && uncleared.passes()[22].eyeStart && !uncleared.passes()[12].eyeStart,
          "final rule: the eye starts marked too");
    const std::string line = describe_pass(7, uncleared.passes()[4]);
    check(line.find("frame 7 pass 4: 406 draws") != std::string::npos &&
              line.find("5190x4168 R16G16B16A16_FLOAT x4") != std::string::npos &&
              line.find("depth 5190x4168 D32_FLOAT x4") != std::string::npos && line.find("[eye A scene]") != std::string::npos,
          "a pass line: draws, the target's size, format and samples, the depth, the eye");
    check(describe_pass(7, uncleared.passes()[17]).find("[eye-size 8-bit]") != std::string::npos,
          "a final 8-bit pass marked as such");
    check(describe_clear(3, cleared.clears()[0]).find("frame 3 clear before pass 4: eye-size MSAA depth 5190x4168 D32_FLOAT x4") !=
              std::string::npos,
          "a clear's outline line");
}

void ambiguous_cases() {
    {
        FrameOutline f;
        f.begin(kW, kH);
        eye(f, kFinalA, false);
        eye(f, kFinalB, false);
        eye(f, kFinalB, false);
        f.finish();
        check(f.eyes().size() == 3 && !f.notes().empty() && f.notes()[0].find("ambiguous: 3 eyes") != std::string::npos,
              "three eyes: kept apart and noted as ambiguous");
    }
    {
        FrameOutline f;
        f.begin(kW, kH);
        eye(f, kFinalA, true);
        f.finish();
        check(f.eyes().size() == 1 && f.rule() == EyeRule::Clear && !f.notes().empty(), "one eye: noted");
    }
    {
        // A depth clear only before the second eye: the clear rule can't place the first, the final rule decides.
        FrameOutline f;
        f.begin(kW, kH);
        eye(f, kFinalA, false);
        eye(f, kFinalB, true);
        f.finish();
        check(f.rule() == EyeRule::Final && f.eyes().size() == 2 &&
                  f.rule_counts().find("a scene group before any of them") != std::string::npos,
              "a scene before any depth clear: the final rule, and the log says why");
    }
    {
        // Three depth clears with scenes and no 8-bit target: neither rule gives two.
        FrameOutline f;
        f.begin(kW, kH);
        for (int i = 0; i < 3; ++i) {
            f.clear(true, kScene.depth);
            pass(f, kScene, 10, kIndexed);
        }
        f.finish();
        check(f.eyes().size() == 3 && f.rule() == EyeRule::Clear && !f.notes().empty(), "three clears: ambiguous");
    }
    {
        // An 8-bit eye-size pass that isn't the last: the eye ended in the last one of its span.
        FrameOutline f;
        f.begin(kW, kH);
        pass(f, kScene, 10, kIndexed);
        pass(f, kOther8, 1);
        pass(f, kFinalA, 1);
        f.finish();
        check(f.eyes().size() == 1 && f.eyes()[0].final.resource == kFinalA.color.resource && f.eyes()[0].finalPasses == 1,
              "the final target: the last 8-bit pass after the scene");
    }
}

void same_targets_rebound() {
    FrameOutline f;
    f.begin(kW, kH);
    bind(f, kScene);
    draws(f, 10);
    bind(f, kScene);  // the same views again: the same pass
    draws(f, 10);
    f.clear(true, kScene.depth);  // a clear ends the pass
    draws(f, 5);
    f.finish();
    check(f.pass_count() == 2 && f.passes()[0].total() == 20 && f.passes()[1].total() == 5,
          "the same targets bound again: one pass; a clear between: two");
}

void no_eye_at_another_size() {
    FrameOutline f;
    f.begin(kW + 2, kH);  // a render scale: the targets aren't the offered size
    eye(f, kFinalA, true);
    f.finish();
    check(f.eyes().empty() && f.clears().empty(), "an MSAA pass not at the offered size is no eye");
    check(f.has_best_miss() && f.best_miss().width == kW, "the miss names the eye-like target for the log");
    FrameOutline unknown;
    unknown.begin(0, 0);  // no size offered yet
    eye(unknown, kFinalA, true);
    unknown.finish();
    check(unknown.eyes().empty(), "no offered size: nothing recognised");
    check(is_8bit_colour(28) && is_8bit_colour(29) && is_8bit_colour(87) && !is_8bit_colour(10) && !is_8bit_colour(24),
          "the 8-bit formats");
}

// A 320-byte cbCamera as the capture showed it: view @0, projection @64, MVP inverse @128, camera position @192,
// screen size @224, previous view-projection @240; the eyes differ in the projection's term at +72.
void camera_blob(uint8_t (&bytes)[kCameraBytes], float offAxis, float x) {
    std::memset(bytes, 0, sizeof(bytes));
    float f[kCameraBytes / 4] = {};
    for (int i = 0; i < 16; ++i)
        f[i] = i % 5 == 0 ? 1.0f : 0.0f;  // the view: identity
    f[12] = -x;                           // its translation
    const float projection[16] = {0.62f, 0, offAxis, 0, 0, 0.78f, 0, 0, 0, 0, 0, 0.1f, 0, 0, 1, 0};
    std::memcpy(&f[16], projection, sizeof(projection));
    f[48] = x;
    f[49] = 1.2f;
    f[50] = 3.0f;
    f[51] = 1.0f;
    f[56] = 5190;
    f[57] = 4168;
    f[58] = 1.0f / 5190;
    f[59] = 1.0f / 4168;
    std::memcpy(bytes, f, sizeof(f));
}

void camera() {
    uint8_t a[kCameraBytes], b[kCameraBytes];
    camera_blob(a, -0.16857f, -0.032f);
    camera_blob(b, 0.16857f, 0.032f);
    const Camera ca = parse_camera(a), cb = parse_camera(b);
    check(kOffAxisIndex == 2 && ca.offAxis == -0.16857f && ca.projection[2] == -0.16857f && cb.offAxis == 0.16857f,
          "cbCamera: the off-axis term is the float at +72, the projection's third");
    check(ca.projection[0] == 0.62f && ca.projection[5] == 0.78f && ca.projection[14] == 1.0f,
          "cbCamera: the projection's 16 floats from +64");
    check(ca.view[0] == 1 && ca.view[12] == 0.032f && ca.position[0] == -0.032f && ca.position[2] == 3.0f,
          "cbCamera: the view from +0, the position from +192");
    check(ca.screen[0] == 5190 && ca.screen[1] == 4168 && close_to(ca.screen[2], 1.0 / 5190, 1e-9),
          "cbCamera: the screen size from +224");
    check(close_to(camera_distance(ca, cb), 0.064, 1e-6), "the two cameras' distance (an IPD of 64 mm)");
    ProjectionDiff d = compare_projections(ca, cb);
    check(d.match == ProjectionMatch::OffAxisOnly && d.otherTerms == 0, "two eyes differing only in the off-axis term");
    const std::string diff = describe_projection_diff(ca, cb);
    check(diff.find("differ only in the off-axis term (+72): -0.16857 / 0.16857") != std::string::npos &&
              diff.find("positions 0.0640 m apart") != std::string::npos,
          "the comparison's line: both off-axis values and the distance");
    check(compare_projections(ca, ca).match == ProjectionMatch::Same, "the same projection twice: the same");
    uint8_t c[kCameraBytes];
    camera_blob(c, 0.16857f, 0.032f);
    float wider = 0.7f;
    std::memcpy(c + kProjectionOffset, &wider, 4);  // another horizontal scale (an asymmetric FOV)
    d = compare_projections(ca, parse_camera(c));
    check(d.match == ProjectionMatch::Other && d.otherTerms == 1 && close_to(d.maxOther, 0.08, 1e-6),
          "another term differing too: counted, with its size");
    float nan = std::nanf("");
    std::memcpy(c + kProjectionOffset + 20, &nan, 4);
    check(compare_projections(ca, parse_camera(c)).otherTerms == 2, "a NaN term counts as different");
    const std::string line = describe_camera(ca);
    check(line.find("projection (+64) [0.62 0 -0.16857 0]") != std::string::npos &&
              line.find("view (+0) [1 0 0 0]") != std::string::npos && line.find("[0.032 0 0 1]") != std::string::npos &&
              line.find("off-axis (+72) -0.16857") != std::string::npos &&
              line.find("position (+192) -0.032 1.2 3 1") != std::string::npos &&
              line.find("screen (+224) 5190 4168") != std::string::npos,
          "the camera's line: the view and projection by rows, the off-axis term, the position, the screen size");
}

void settings_and_kinds() {
    ProbeSettings s = probe_settings(-1, -1, -1);
    check(!s.on && s.frames == 3 && s.every == 600, "unset: off (a diagnostic since S1), 3 frames described, a summary every 600");
    s = probe_settings(0, 100, 5000000);
    check(!s.on && s.frames == ProbeSettings::kMaxFrames && s.every == ProbeSettings::kMaxEvery, "clamped");
    check(draw_kind(SQVFR_D3D11_DRAW_INDEXED) == kIndexed && draw_kind(SQVFR_D3D11_DRAW) == kPlain &&
              draw_kind(SQVFR_D3D11_DRAW_INSTANCED) == kInstanced &&
              draw_kind(SQVFR_D3D11_DRAW_INDEXED_INSTANCED) == kInstanced &&
              draw_kind(SQVFR_D3D11_DRAW_INSTANCED_INDIRECT) == kIndirect && draw_kind(SQVFR_D3D11_DRAW_AUTO) == kAuto &&
              draw_kind(SQVFR_D3D11_UNMAP) == -1,
          "draw kinds by the SDK's entries");
    check(format_name(10) == "R16G16B16A16_FLOAT" && format_name(29) == "R8G8B8A8_UNORM_SRGB" &&
              format_name(999) == "format 999",
          "format names");
    check(slot_list(0) == "none" && slot_list(0x2003) == "0 1 13", "slot lists");
    // ac_probe_at: the driving frames described.
    check(s.at.empty(), "ac_probe_at unset (0.9.0): no frame described (a developer's: ac_probe_at=600,1500)");
    check(probe_at("1500, 600,600,x,0,-3") == std::vector<uint64_t>{600, 1500} && probe_at("none").empty() &&
              probe_at("0").empty() && probe_at("-").empty() && probe_at("1,2,3,4,5,6,7,8,9,10").size() == ProbeSettings::kMaxAt,
          "ac_probe_at: a sorted distinct list, the rest skipped; none/0/- for none; at most 8");
    Pass p;
    p.index = 84;
    p.draws[kPlain] = 1;
    p.hasColor = true;
    p.colorCount = 1;
    p.color.width = 5200;
    p.color.height = 4176;
    p.color.format = 10;
    p.color.samples = 1;
    p.reads = "t0 R16G16B16A16_FLOAT x4";
    p.note = "[post eye 0] [kept]";
    const std::string line = describe_pass(600, p);
    check(line.find(", reads t0 R16G16B16A16_FLOAT x4") != std::string::npos &&
              line.size() > p.note.size() && line.compare(line.size() - p.note.size(), p.note.size(), p.note) == 0,
          "a described pass line: what it reads, then the cut's decision last");
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    real_frames();
    ambiguous_cases();
    same_targets_rebound();
    no_eye_at_another_size();
    camera();
    settings_and_kinds();
    return test_result();
}
