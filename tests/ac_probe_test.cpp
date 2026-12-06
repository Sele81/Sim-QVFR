// Offline check of Assetto Corsa's mod probe, its pure parts (games/ac/mod_probe_logic.h): passes as runs of draws
// into the same targets, the eye pass rule by structure on a frame shaped as the RenderDoc capture of the stock game
// showed it (shadows, mirror, cube map, two eye passes each with side passes, resolves and a post chain), the ambiguous
// cases, and cbCamera's fields and the eyes' off-axis comparison from 320-byte blobs.
#include <cstdint>
#include <cstring>
#include <string>

#include "games/ac/mod_probe_logic.h"
#include "test_util.h"

using namespace acmod;

namespace {

constexpr uint32_t kW = 5190, kH = 4168;  // the offered eye size in the capture
constexpr uint32_t kRgba16f = 10, kRgba8 = 28, kR32Typeless = 39, kR11G11B10 = 26;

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

// Views and their resources (view i's resource is object i + 32).
const Bind kShadow = {nullptr, {}, obj(1), target(33, 4096, 4096, 40, 1)};
const Bind kMirror = {obj(2), target(34, 1024, 256, kRgba16f, 4), obj(3), target(35, 1024, 256, kR32Typeless, 4)};
const Bind kCube = {obj(4), target(36, 512, 512, kRgba16f, 1), obj(5), target(37, 512, 512, kR32Typeless, 1)};
const Bind kEyeScene = {obj(6), target(38, kW, kH, kRgba16f, 4), obj(7), target(39, kW, kH, kR32Typeless, 4)};
const Bind kSide = {obj(8), target(40, 256, 256, kRgba16f, 1), nullptr, {}};
const Bind kPostBig = {obj(9), target(41, kW, kH, kR11G11B10, 1), nullptr, {}};
const Bind kPostSmall = {obj(10), target(42, 82, 66, kRgba16f, 1), nullptr, {}};
const Bind kFinalA = {obj(11), target(43, kW, kH, kRgba8, 1), nullptr, {}};
const Bind kFinalB = {obj(12), target(44, kW, kH, kRgba8, 1), nullptr, {}};

// One eye as the capture showed it: 420+17+27+31 draws with small side passes between, a resolve, ~85 post passes from
// eye size down, ending in its own eye-size RGBA8 target.
void eye(FrameOutline& f, const Bind& final) {
    bind(f, kEyeScene);
    draws(f, 420);
    bind(f, kSide);
    draws(f, 2);
    bind(f, kEyeScene);
    draws(f, 17);
    draws(f, 3, kInstanced, 40);
    bind(f, kSide);
    draws(f, 1);
    bind(f, kEyeScene);
    draws(f, 27, kPlain);
    bind(f, kSide);
    draws(f, 1);
    bind(f, kEyeScene);
    draws(f, 31);
    draws(f, 5, kIndirect);
    f.resolve(kEyeScene.color.resource);
    for (int i = 0; i < 42; ++i) {
        bind(f, kPostBig);
        draws(f, 1, kPlain);
        bind(f, kPostSmall);
        draws(f, 1, kPlain);
    }
    bind(f, final);
    draws(f, 1, kPlain);
}

void stock_frame() {
    FrameOutline f;
    f.begin(kW, kH, true);
    bind(f, kShadow);
    draws(f, 300);
    bind(f, kMirror);
    draws(f, 80);
    bind(f, kCube);
    draws(f, 60);
    eye(f, kFinalA);
    eye(f, kFinalB);
    f.finish();

    const auto& eyes = f.eyes();
    check(eyes.size() == 2, "the stock frame: two eyes recognised");
    if (eyes.size() != 2)
        return;
    check(eyes[0].scenePasses == 4 && eyes[1].scenePasses == 4,
          "each eye's scene goes on past its small side passes (four runs into the eye target)");
    check(eyes[0].total() == 420 + 17 + 3 + 27 + 31 + 5 && eyes[1].total() == eyes[0].total(),
          "each eye's scene draws counted, the side passes' not");
    check(eyes[0].draws[kInstanced] == 3 && eyes[0].maxInstances == 40 && eyes[0].indirectDraws == 5 &&
              eyes[0].draws[kPlain] == 27,
          "instanced (largest instance count), indirect and plain draws per eye");
    check(eyes[0].resolved && eyes[1].resolved, "the resolve of each eye's target noted");
    check(eyes[0].hasFinal && eyes[0].final.resource == kFinalA.color.resource && eyes[0].final.format == kRgba8 &&
              eyes[1].hasFinal && eyes[1].final.resource == kFinalB.color.resource,
          "each eye ended in its own eye-size RGBA8 target");
    check(eyes[0].postPasses == 43 && eyes[1].postPasses == 43, "the eye-size post passes after each eye counted");
    check(eyes[0].how.find("first pass into an MSAA x4") != std::string::npos &&
              eyes[1].how.find("again, after eye A's 43 post passes and its resolve (the same target)") != std::string::npos,
          "how each eye was recognised");
    check(f.notes().size() == 2, "no ambiguity noted (only the two resolves)");
    // shadow, mirror, cube, then per eye: 4 scene + 3 side + 84 post + 1 final
    check(f.pass_count() == 3 + 2 * (4 + 3 + 84 + 1) && f.passes().size() == f.pass_count(), "every pass outlined");
    const Pass& first = f.passes()[3];
    check(first.eye == 0 && first.total() == 420 && first.hasDepth && first.color.samples == 4,
          "eye A's first pass: 420 draws, MSAA x4 with depth");
    check(f.passes()[0].eye < 0 && !f.passes()[0].hasColor && f.passes()[0].hasDepth,
          "the shadow pass: depth only, not an eye");
    check(f.passes()[1].eye < 0, "the mirror (MSAA with depth, another size) is not an eye");
    const std::string line = describe_pass(7, first);
    check(line.find("frame 7 pass 3: 420 draws") != std::string::npos &&
              line.find("5190x4168 R16G16B16A16_FLOAT x4") != std::string::npos &&
              line.find("depth 5190x4168 R32_TYPELESS x4") != std::string::npos &&
              line.find("[eye A scene]") != std::string::npos,
          "a pass line: draws, the target's size, format and samples, the depth, the eye");
    check(f.has_best_miss() && f.best_miss().width == 1024, "the largest non-eye MSAA pass with depth: the mirror");
}

void same_targets_rebound() {
    FrameOutline f;
    f.begin(kW, kH, true);
    bind(f, kEyeScene);
    draws(f, 10);
    bind(f, kEyeScene);  // the same views again: the same pass
    draws(f, 10);
    f.finish();
    check(f.pass_count() == 1 && f.passes()[0].total() == 20, "the same targets bound again: one pass");
}

void no_eye_at_another_size() {
    FrameOutline f;
    f.begin(kW + 2, kH, true);  // a render scale: the targets aren't the offered size
    eye(f, kFinalA);
    f.finish();
    check(f.eyes().empty(), "an MSAA pass not at the offered size is no eye");
    check(f.has_best_miss() && f.best_miss().width == kW, "the miss names the eye-like target for the log");
    FrameOutline unknown;
    unknown.begin(0, 0, true);  // no size offered yet
    eye(unknown, kFinalA);
    unknown.finish();
    check(unknown.eyes().empty(), "no offered size: nothing recognised");
}

void ambiguous_cases() {
    {
        FrameOutline f;
        f.begin(kW, kH, true);
        eye(f, kFinalA);
        eye(f, kFinalB);
        eye(f, kFinalB);
        f.finish();
        bool noted = false;
        for (const std::string& n : f.notes())
            noted |= n.find("further eye scene candidate") != std::string::npos;
        check(f.eyes().size() == 3 && noted, "a third eye candidate: kept apart and noted as ambiguous");
    }
    {
        FrameOutline f;
        f.begin(kW, kH, true);
        eye(f, kFinalA);
        f.finish();
        bool noted = false;
        for (const std::string& n : f.notes())
            noted |= n.find("eye B not recognised") != std::string::npos;
        check(f.eyes().size() == 1 && noted, "one eye only: noted");
    }
    {
        // A resolve in the middle of the scene (a game resolving for refraction) doesn't end the eye.
        FrameOutline f;
        f.begin(kW, kH, true);
        bind(f, kEyeScene);
        draws(f, 100);
        f.resolve(kEyeScene.color.resource);
        bind(f, kSide);
        draws(f, 1);
        bind(f, kEyeScene);
        draws(f, 50);
        f.finish();
        check(f.eyes().size() == 1 && f.eyes()[0].total() == 150 && f.eyes()[0].scenePasses == 2,
              "a mid-scene resolve: the eye goes on");
    }
    {
        // Another MSAA target at the offered size while eye A is open: a new eye, marked ambiguous in how.
        const Bind other = {obj(13), target(45, kW, kH, kRgba16f, 4), obj(14), target(46, kW, kH, kR32Typeless, 4)};
        FrameOutline f;
        f.begin(kW, kH, true);
        bind(f, kEyeScene);
        draws(f, 10);
        bind(f, other);
        draws(f, 10);
        f.finish();
        check(f.eyes().size() == 2 && f.eyes()[1].how.find("ambiguous") != std::string::npos,
              "a second eye target with no post pass between: ambiguous");
    }
    {
        // A summary frame keeps no pass list, but counts the eyes.
        FrameOutline f;
        f.begin(kW, kH, false);
        eye(f, kFinalA);
        eye(f, kFinalB);
        f.finish();
        check(f.passes().empty() && f.eyes().size() == 2 && f.draw_count() > 1000, "a summary frame: eyes, no pass list");
    }
}

// A 320-byte cbCamera as the capture showed it: view @0, projection @64, MVP inverse @128, camera position @192,
// screen size @224, previous view-projection @240; the eyes differ in the projection's term at +72.
void camera_blob(uint8_t (&bytes)[kCameraBytes], float offAxis) {
    std::memset(bytes, 0, sizeof(bytes));
    float f[kCameraBytes / 4] = {};
    for (int i = 0; i < 16; ++i)
        f[i] = i % 5 == 0 ? 1.0f : 0.0f;  // the view: identity
    const float projection[16] = {0.62f, 0, offAxis, 0, 0, 0.78f, 0, 0, 0, 0, 0, 0.1f, 0, 0, 1, 0};
    std::memcpy(&f[16], projection, sizeof(projection));
    f[56] = 5190;
    f[57] = 4168;
    f[58] = 1.0f / 5190;
    f[59] = 1.0f / 4168;
    std::memcpy(bytes, f, sizeof(f));
}

void camera() {
    uint8_t a[kCameraBytes], b[kCameraBytes];
    camera_blob(a, -0.16857f);
    camera_blob(b, 0.16857f);
    const Camera ca = parse_camera(a), cb = parse_camera(b);
    check(kOffAxisIndex == 2 && ca.offAxis == -0.16857f && ca.projection[2] == -0.16857f && cb.offAxis == 0.16857f,
          "cbCamera: the off-axis term is the float at +72, the projection's third");
    check(ca.projection[0] == 0.62f && ca.projection[5] == 0.78f && ca.projection[14] == 1.0f,
          "cbCamera: the projection's 16 floats from +64");
    check(ca.screen[0] == 5190 && ca.screen[1] == 4168 && close_to(ca.screen[2], 1.0 / 5190, 1e-9),
          "cbCamera: the screen size from +224");
    ProjectionDiff d = compare_projections(ca, cb);
    check(d.match == ProjectionMatch::OffAxisOnly && d.otherTerms == 0, "two eyes differing only in the off-axis term");
    check(describe_projection_diff(ca, cb).find("differ only in the off-axis term (+72): -0.16857 / 0.16857") !=
              std::string::npos,
          "the comparison's line names both off-axis values");
    check(compare_projections(ca, ca).match == ProjectionMatch::Same, "the same projection twice: the same");
    uint8_t c[kCameraBytes];
    camera_blob(c, 0.16857f);
    float wider = 0.7f;
    std::memcpy(c + kProjectionOffset, &wider, 4);  // another horizontal scale (an asymmetric FOV)
    d = compare_projections(ca, parse_camera(c));
    check(d.match == ProjectionMatch::Other && d.otherTerms == 1 && close_to(d.maxOther, 0.08, 1e-6),
          "another term differing too: counted, with its size");
    float nan = std::nanf("");
    std::memcpy(c + kProjectionOffset + 20, &nan, 4);
    check(compare_projections(ca, parse_camera(c)).otherTerms == 2, "a NaN term counts as different");
    const std::string line = describe_camera(ca);
    check(line.find("[0.62 0 -0.16857 0]") != std::string::npos && line.find("off-axis (+72) -0.16857") != std::string::npos &&
              line.find("screen (+224) 5190 4168") != std::string::npos,
          "the camera's line: the projection by rows, the off-axis term, the screen size");
}

void settings_and_kinds() {
    ProbeSettings s = probe_settings(-1, -1, -1);
    check(s.on && s.frames == 3 && s.every == 600, "unset: on, 3 frames described, a summary every 600");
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
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    stock_frame();
    same_targets_rebound();
    no_eye_at_another_size();
    ambiguous_cases();
    camera();
    settings_and_kinds();
    return test_result();
}
