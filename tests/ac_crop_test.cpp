// Assetto Corsa's mod 0.9.2, the FOV crop (src/games/ac/mod_w2_logic.h, mod_w0_logic.h, mod_w3_logic.h with the core's
// quad/fov_crop.h and quad/views4_layout.h), pure: at several crops and on several headset FOV shapes (symmetric, the
// asymmetric eye of the W5 run's headset, a wide canted one) the cropped eye the layer locates keeps the kept share of
// each axis; the size the layer offers is the periphery over that share, and the mod's native eye, focus view, room and
// W3 room read back from it as without a crop; the box keeps its angular size (the core's cropped share) and stays inside
// the cropped view (w2_keep_boxes_inside: one shift for both eyes, the convergence kept; each eye alone where no one
// shift fits), a box inside never moving; the atlas holds the cropped eyes; the self-check's crop line (w2_crop_check)
// passes on the located frustum and fails on the uncropped one or a crop changed under the game; the crop held at the
// launch's for a game that takes its view once (held_crop).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include "games/ac/crop_live.h"
#include "games/ac/mod_w2_logic.h"
#include "games/ac/mod_w3_logic.h"
#include "quad/fov_crop.h"
#include "quad/views4_layout.h"
#include "test_util.h"

using namespace acmod;

namespace {

struct Shape {
    const char* name;
    float tan[2][4];  // each eye's uncropped tangents: left, right, up, down
};

// Tangents as fov_crop.h takes them (radians in an XrFovf).
XrFovf fov_of(const float (&t)[4]) {
    return {std::atan(t[0]), std::atan(t[1]), std::atan(t[2]), std::atan(t[3])};
}
void tan_of(const XrFovf& f, float (&t)[4]) {
    t[0] = std::tan(f.angleLeft);
    t[1] = std::tan(f.angleRight);
    t[2] = std::tan(f.angleUp);
    t[3] = std::tan(f.angleDown);
}

// A focus projection's first eight floats as the game's cbCamera holds them for `t` (D3D-style, row-major as W2's
// projection check reads them: +64 P00, +72 P02, +84 P11, +88 P12).
void projection_of(const float (&t)[4], float (&p)[8]) {
    for (float& v : p)
        v = 0;
    p[0] = 2.0f / (t[1] - t[0]);
    p[2] = (t[1] + t[0]) / (t[1] - t[0]);
    p[5] = 2.0f / (t[2] - t[3]);
    p[6] = (t[2] + t[3]) / (t[2] - t[3]);
}

bool inside(const float (&eye)[4], float cx, float cy, double fx, double fy) {
    float b[4];
    w2_focus_tan(eye, cx, cy, fx, fy, b);
    const float e = 1e-5f;
    return b[0] >= eye[0] - e && b[1] <= eye[1] + e && b[2] <= eye[2] + e && b[3] >= eye[3] - e;
}

}  // namespace

int SIM_QVFR_TEST_MAIN() {
    char what[600];
    const Shape shapes[] = {
        {"symmetric", {{-1.0f, 1.0f, 1.0f, -1.0f}, {-1.0f, 1.0f, 1.0f, -1.0f}}},
        // The W5 run's headset (session-20261209: angles -0.9613/0.7948/0.7775/-0.7775 rad): the outer side wider
        {"asymmetric (the W5 run's)", {{-1.4322f, 1.0190f, 0.9843f, -0.9843f}, {-1.0190f, 1.4322f, 0.9843f, -0.9843f}}},
        // A wide canted headset's eye as located in its own (turned) frame: far wider outside, taller up than down
        {"wide canted", {{-2.6f, 0.85f, 1.25f, -1.4f}, {-0.85f, 2.6f, 1.25f, -1.4f}}},
    };
    const simqvfr::FovCrop crops[] = {
        simqvfr::fov_crop(0, 0, 0, 0),
        simqvfr::fov_crop(10, 20, 15, 5),
        simqvfr::fov_crop(0, 0, 40, 0),
        simqvfr::fov_crop(40, 40, 40, 40),  // each side's most: 20% of each axis kept
        simqvfr::fov_crop(25, 0, 0, 30),
    };
    const uint32_t natives[][2] = {{5190, 4168}, {2064, 2208}, {3840, 3840}};
    const double outers[] = {0.5, 0.75, 1.0};
    int n = 0;
    for (const Shape& sh : shapes)
        for (const simqvfr::FovCrop& crop : crops) {
            // ---- The cropped eye the layer locates (views.cpp crop_fov): each axis keeps its share ----
            float eye[2][4];
            for (int v = 0; v < 2; ++v) {
                tan_of(simqvfr::crop_fov(fov_of(sh.tan[v]), crop, v), eye[v]);
                const double w = sh.tan[v][1] - sh.tan[v][0], h = sh.tan[v][2] - sh.tan[v][3];
                const double cw = eye[v][1] - eye[v][0], ch = eye[v][2] - eye[v][3];
                std::snprintf(what, sizeof(what), "%s, crop %.0f/%.0f/%.0f/%.0f, view %d: the located eye keeps %.3f x %.3f "
                              "of the tangents (asked %.3f x %.3f), inside the uncropped one",
                              sh.name, crop.top * 100, crop.bottom * 100, crop.outer * 100, crop.inner * 100, v, cw / w,
                              ch / h, crop.kept_width(), crop.kept_height());
                check(std::fabs(cw / w - crop.kept_width()) < 1e-4 && std::fabs(ch / h - crop.kept_height()) < 1e-4 &&
                          eye[v][0] >= sh.tan[v][0] - 1e-5f && eye[v][1] <= sh.tan[v][1] + 1e-5f &&
                          eye[v][2] <= sh.tan[v][2] + 1e-5f && eye[v][3] >= sh.tan[v][3] - 1e-5f,
                      what);
                // The outer side is the temple's: the left eye loses it on the left, the right eye on the right.
                const double cutLeft = (eye[v][0] - sh.tan[v][0]) / w;
                check(std::fabs(cutLeft - (v == 0 ? crop.outer : crop.inner)) < 1e-4, "the outer side mirrored per eye");
            }
            for (const auto& nat : natives)
                for (double outer : outers) {
                    // ---- The size offered (session.cpp: the native eye x outer_width(), outer_height()) ----
                    const simqvfr::Views4Layout lay = simqvfr::views4_layout(outer, 0.25, 0.25, crop.kept_width(), crop.kept_height());
                    const uint32_t W = static_cast<uint32_t>(nat[0] * lay.outer_width()),
                                   H = static_cast<uint32_t>(nat[1] * lay.outer_height());
                    // ---- The mod's sizes from it (SqvfrLayout's scales with the crop's shares) ----
                    LayoutScales l;
                    l.outer = lay.outer;
                    l.focus = lay.focus;
                    l.focusHeight = lay.focusHeight;
                    l.cropWidth = lay.cropWidth;
                    l.cropHeight = lay.cropHeight;
                    const Room r = room_for(W, H, l, 70);
                    const W3Room w3 = w3_room(W, H, l, 1024);
                    const uint32_t wantFocusW = static_cast<uint32_t>(std::ceil(nat[0] * 0.25 - 1e-6)),
                                   wantFocusH = static_cast<uint32_t>(std::ceil(nat[1] * 0.25 - 1e-6));
                    // The native eye read back within the rounding of the offered size (a pixel of it, scaled up: 10
                    // native pixels at the periphery 50% with 20% kept), the focus view within that share of it.
                    const double slackW = 1.0 / (outer * crop.kept_width()) + 1e-3,
                                 slackH = 1.0 / (outer * crop.kept_height()) + 1e-3;
                    const uint32_t focusSlackW = static_cast<uint32_t>(std::ceil(slackW * 0.25)) + 1,
                                   focusSlackH = static_cast<uint32_t>(std::ceil(slackH * 0.25)) + 1;
                    std::snprintf(what, sizeof(what),
                                  "%s, crop kept %.2f x %.2f, native %ux%u, periphery %.2f: offered %ux%u; the mod's "
                                  "native eye %.1f x %.1f, its focus view %ux%u (asked %ux%u), the room %u wide (needs %u), "
                                  "W3's %u (the launch's %ux%u)",
                                  sh.name, crop.kept_width(), crop.kept_height(), nat[0], nat[1], outer, W, H, w3.nativeW,
                                  w3.nativeH, r.focusW, r.focusH, wantFocusW, wantFocusH, r.width, r.neededW, w3.width,
                                  w3.launchW, w3.launchH);
                    check(std::fabs(w3.nativeW - nat[0]) <= slackW && std::fabs(w3.nativeH - nat[1]) <= slackH &&
                              r.focusW + focusSlackW >= wantFocusW && r.focusW <= wantFocusW + 1 &&
                              r.focusH + focusSlackH >= wantFocusH && r.focusH <= wantFocusH + 1 && r.width >= r.neededW && w3.width >= w3.needW &&
                              w3.launchW == r.focusW && w3.launchH == r.focusH,
                          what);
                    // ---- The atlas holds the cropped eyes and the focus views ----
                    const uint32_t ew[2] = {W, W}, eh[2] = {H, H};
                    const W2Atlas a = w2_atlas_layout(ew, eh, r.focusW, r.focusH, w3.maxFocusW, 0);
                    check(a.cw >= W && a.ch >= H && a.cw >= r.focusW && a.ch >= r.focusH && a.w == 2 * a.cw &&
                              std::fabs(a.uv[0][2] * a.w - W) < 0.5f && std::fabs(a.uv[0][3] * a.h - H) < 0.5f &&
                              std::fabs(a.uv[3][0] * a.w - a.cw) < 0.5f && std::fabs(a.uv[3][1] * a.h - a.ch) < 0.5f,
                          "the atlas: each cropped eye and its focus view in a cell of their own");
                    ++n;
                }
            // ---- The box: the core's share of the cropped view keeps its angular size ----
            const double fx = simqvfr::cropped_share(0.25, crop.kept_width()),
                         fy = simqvfr::cropped_share(0.25, crop.kept_height());
            for (int v = 0; v < 2; ++v) {
                float b[4];
                w2_focus_tan(eye[v], 0, 0, fx, fy, b);
                const double fullW = sh.tan[v][1] - sh.tan[v][0], fullH = sh.tan[v][2] - sh.tan[v][3];
                const bool fits = 0.25 / crop.kept_width() <= 1 && 0.25 / crop.kept_height() <= 1;
                check(!fits || (std::fabs((b[1] - b[0]) - 0.25 * fullW) < 1e-4 && std::fabs((b[2] - b[3]) - 0.25 * fullH) < 1e-4),
                      "the box 25% of the uncropped eye whatever the crop (cropped_share)");
            }
            // ---- The box kept inside the cropped view ----
            // A box already inside (centred, or a small gaze near the middle) doesn't move: byte for byte as before.
            {
                float c[2][2] = {{0.5f * (eye[0][0] + eye[0][1]), 0.5f * (eye[0][2] + eye[0][3])},
                                 {0.5f * (eye[1][0] + eye[1][1]), 0.5f * (eye[1][2] + eye[1][3])}};
                const float before[2][2] = {{c[0][0], c[0][1]}, {c[1][0], c[1][1]}};
                const W2BoxKeep k = w2_keep_boxes_inside(eye, fx, fy, c);
                check(!k.moved && k.together && c[0][0] == before[0][0] && c[0][1] == before[0][1] &&
                          c[1][0] == before[1][0] && c[1][1] == before[1][1],
                      "a box inside its view: nothing moves");
            }
            // The gaze past each edge and corner, converged (a disparity between the eyes): both boxes inside, moved by
            // one shift (the disparity kept), as little as can be (each box touching an edge it was past).
            const float gazes[][2] = {{-3, 0}, {3, 0}, {0, 3}, {0, -3}, {-3, 3}, {3, -3}, {-0.4f, 0.9f}, {1.2f, -1.1f}};
            for (const auto& g : gazes) {
                const float disparity = 0.02f;  // the right eye's box a little left of the left eye's (a near point)
                float c[2][2] = {{g[0], g[1]}, {g[0] - disparity, g[1]}};
                const W2BoxKeep k = w2_keep_boxes_inside(eye, fx, fy, c);
                const bool in = inside(eye[0], c[0][0], c[0][1], fx, fy) && inside(eye[1], c[1][0], c[1][1], fx, fy);
                std::snprintf(what, sizeof(what),
                              "%s, crop %.0f/%.0f/%.0f/%.0f, gaze %.2f, %.2f: both boxes inside (%s), %s",
                              sh.name, crop.top * 100, crop.bottom * 100, crop.outer * 100, crop.inner * 100, g[0], g[1],
                              in ? "yes" : "NO", k.together ? "one shift, the disparity kept" : "each eye on its own");
                check(in && (!k.together || std::fabs((c[0][0] - c[1][0]) - disparity) < 1e-5f), what);
                // As little as can be: one shift per axis moves the boxes until one of them touches the edge it was past.
                if (k.together) {
                    bool touchX = k.dx[0] == 0, touchY = k.dy[0] == 0;
                    for (int v = 0; v < 2; ++v) {
                        float b[4];
                        w2_focus_tan(eye[v], c[v][0], c[v][1], fx, fy, b);
                        touchX = touchX || std::fabs(b[0] - eye[v][0]) < 1e-4f || std::fabs(b[1] - eye[v][1]) < 1e-4f;
                        touchY = touchY || std::fabs(b[2] - eye[v][2]) < 1e-4f || std::fabs(b[3] - eye[v][3]) < 1e-4f;
                    }
                    check(touchX && touchY && k.dx[0] == k.dx[1] && k.dy[0] == k.dy[1],
                          "the least shift, the same for both eyes: a box on the edge it was past");
                }
            }
            // ---- The self-check's crop line ----
            {
                float p[8];
                projection_of(eye[0], p);
                const W2CropCheck pass = w2_crop_check(p, eye[0], crop.kept_width(), crop.kept_height());
                const std::string line = w2_crop_check_text(pass, crop.kept_width(), crop.kept_height());
                std::snprintf(what, sizeof(what), "the game drew the located (cropped) eye: PASS (%s)", line.c_str());
                check(pass.pass && line.find("-> PASS") != std::string::npos &&
                          std::fabs(pass.fullW - (sh.tan[0][1] - sh.tan[0][0])) < 1e-3,
                      what);
                if (crop.on()) {
                    projection_of(sh.tan[0], p);  // the uncropped frustum: the crop never reached the game
                    const W2CropCheck fail = w2_crop_check(p, eye[0], crop.kept_width(), crop.kept_height());
                    check(!fail.pass && w2_crop_check_text(fail, crop.kept_width(), crop.kept_height()).find("-> FAIL") !=
                                            std::string::npos,
                          "the game drew the uncropped eye while the layer located the cropped one: FAIL");
                }
            }
        }
    check(n == 3 * 5 * 3 * 3, "every headset x crop x native size x periphery");
    // Each eye moved on its own where no one shift fits both (a disparity larger than the room the box has).
    {
        const float eye[2][4] = {{-1, 1, 1, -1}, {-1, 1, 1, -1}};
        float c[2][2] = {{0.9f, 0}, {-0.9f, 0}};  // boxes 0.5 wide in a 2-wide view: no one shift keeps both
        const W2BoxKeep k = w2_keep_boxes_inside(eye, 0.75, 0.25, c);
        check(k.moved && !k.together && inside(eye[0], c[0][0], c[0][1], 0.75, 0.25) &&
                  inside(eye[1], c[1][0], c[1][1], 0.75, 0.25),
              "no one shift fits both: each eye's box kept inside on its own");
        float big[2][2] = {{0.3f, 0}, {0.3f, 0}};
        w2_keep_boxes_inside(eye, 1.0, 0.25, big);
        check(std::fabs(big[0][0]) < 1e-6f && std::fabs(big[1][0]) < 1e-6f, "a box as wide as its view: centred");
    }
    // A crop changed under the game (the frustum it took at the start against another located now): FAIL.
    {
        const float started[4] = {-1.4322f, 1.0190f, 0.9843f, -0.9843f};
        float now[4];
        tan_of(simqvfr::crop_fov(fov_of(started), simqvfr::fov_crop(10, 10, 10, 10), 0), now);
        float p[8];
        projection_of(started, p);
        check(!w2_crop_check(p, now, 0.8, 0.8).pass, "a crop moved under a game that took its frustum once: FAIL");
    }
    // ---- The crop held at the launch's (layer/live_ini.cpp crop_held: Assetto Corsa) ----
    {
        const simqvfr::FovCrop launch = simqvfr::fov_crop(10, 10, 0, 0), asked = simqvfr::fov_crop(20, 0, 5, 5);
        const simqvfr::FovCrop held = simqvfr::held_crop(asked, launch, true), live = simqvfr::held_crop(asked, launch, false);
        check(held.top == launch.top && held.bottom == launch.bottom && held.outer == launch.outer &&
                  held.inner == launch.inner && live.top == asked.top && live.outer == asked.outer,
              "held: the launch's crop until the next start; otherwise the asked one at once (every other game)");
    }
    // ---- 0.9.3: the asked crop shown live as a mask (quad/fov_crop.h, games/ac/crop_live.h) ----
    {
        using simqvfr::FovCrop;
        const FovCrop launch = simqvfr::fov_crop(10, 10, 0, 0), asked = simqvfr::fov_crop(20, 0, 5, 5);
        const FovCrop shown = simqvfr::shown_crop(asked, launch);
        check(std::fabs(shown.top - 0.20) < 1e-12 && std::fabs(shown.bottom - 0.10) < 1e-12 &&
                  std::fabs(shown.outer - 0.05) < 1e-12 && std::fabs(shown.inner - 0.05) < 1e-12,
              "shown per side: the larger of the asked and the launch's (top 20, bottom 10, outer 5, inner 5)");
        check(simqvfr::crop_waits(asked, launch) && simqvfr::crop_masks(shown, launch),
              "bottom asked looser: it waits; top, outer, inner tighter: masked");
        check(!simqvfr::crop_waits(launch, launch) && !simqvfr::crop_masks(simqvfr::shown_crop(launch, launch), launch) &&
                  !simqvfr::crop_masks(simqvfr::shown_crop(FovCrop{}, FovCrop{}), FovCrop{}),
              "asked = the launch's (and no crop at all): nothing masked, nothing waits");
        check(simqvfr::crop_waits(FovCrop{}, launch) && !simqvfr::crop_masks(simqvfr::shown_crop(FovCrop{}, launch), launch),
              "the crop turned off mid-race: everything waits, nothing masked (the launch's shown)");
        // An asymmetric eye pair (left eye: outer on the left), the launch's crop located, the shown tangents and rect.
        const float full[2][4] = {{-1.4f, 1.0f, 1.0f, -1.2f}, {-1.0f, 1.4f, 1.0f, -1.2f}};
        float located[2][4];
        for (int e = 0; e < 2; ++e) {
            const XrFovf f = simqvfr::crop_fov({std::atan(full[e][0]), std::atan(full[e][1]), std::atan(full[e][2]),
                                                std::atan(full[e][3])},
                                               launch, e);
            located[e][0] = std::tan(f.angleLeft);
            located[e][1] = std::tan(f.angleRight);
            located[e][2] = std::tan(f.angleUp);
            located[e][3] = std::tan(f.angleDown);
            float view[4];
            simqvfr::shown_tangents(located[e], launch, shown, e, view);
            const double w = full[e][1] - full[e][0], h = full[e][2] - full[e][3];
            check(std::fabs(view[0] - (full[e][0] + 0.05 * w)) < 1e-4 && std::fabs(view[1] - (full[e][1] - 0.05 * w)) < 1e-4 &&
                      std::fabs(view[2] - (full[e][2] - 0.20 * h)) < 1e-4 &&
                      std::fabs(view[3] - (full[e][3] + 0.10 * h)) < 1e-4,
                  e == 0 ? "shown tangents, left eye: the uncropped eye cut by the shown crop"
                         : "shown tangents, right eye (outer on the right)");
            const simqvfr::ShownRect r = simqvfr::shown_rect(located[e], 2000, 1600, view);
            const double lw = located[e][1] - located[e][0], lh = located[e][2] - located[e][3];
            check(r.w > 0 && r.h > 0 && r.x >= 0 && r.y >= 0 && r.x + r.w <= 2000 && r.y + r.h <= 1600 &&
                      r.tan[0] >= view[0] - 1e-6 && r.tan[1] <= view[1] + 1e-6 && r.tan[2] <= view[2] + 1e-6 &&
                      r.tan[3] >= view[3] - 1e-6 && (r.tan[0] - view[0]) * 2000 / lw < 1.001 &&
                      (view[2] - r.tan[2]) * 1600 / lh < 1.001,
                  "the shown rect: inside the image and the shown view, within a pixel of it");
            check(std::fabs(r.tan[0] - (located[e][0] + lw * r.x / 2000)) < 1e-5 &&
                      std::fabs(r.tan[3] - (located[e][2] - lh * (r.y + r.h) / 1600)) < 1e-5,
                  "the shown rect's FOV is the one its pixels cover (nothing stretched)");
            const simqvfr::ShownRect same = simqvfr::shown_rect(located[e], 2000, 1600, located[e]);
            check(same.x == 0 && same.y == 0 && same.w == 2000 && same.h == 1600,
                  "the launch's own view: the whole image (no mask)");
        }
        // The focus boxes kept inside the shown crop, the convergence kept; nothing moves without a mask.
        const double fx = 0.3, fy = 0.3;
        float centre[2][2] = {{-0.10f, 0.45f}, {-0.14f, 0.45f}};  // looking up, the boxes converged (0.04 apart)
        const acmod::W2BoxKeep k = ac::keep_boxes_in_shown(located, launch, shown, fx, fy, centre);
        float view0[4], view1[4];
        simqvfr::shown_tangents(located[0], launch, shown, 0, view0);
        simqvfr::shown_tangents(located[1], launch, shown, 1, view1);
        const double halfH = (located[0][2] - located[0][3]) * fy / 2;
        check(k.moved && k.together && centre[0][1] + halfH <= view0[2] + 1e-5 && centre[1][1] + halfH <= view1[2] + 1e-5 &&
                  centre[0][1] + halfH > view0[2] - 1e-4,
              "the boxes moved down to the shown top (their size kept), by one shift (the convergence kept)");
        check(std::fabs((centre[0][0] - centre[1][0]) - 0.04f) < 1e-6, "their disparity as it was");
        float still[2][2] = {{-0.10f, 0.45f}, {-0.14f, 0.45f}};
        const acmod::W2BoxKeep none = ac::keep_boxes_in_shown(located, launch, launch, fx, fy, still);
        check(!none.moved && still[0][1] == 0.45f, "no mask (shown = the launch's): nothing moves, as before");
        float inside[2][2] = {{0, 0}, {0, 0}};
        check(!ac::keep_boxes_in_shown(located, launch, shown, fx, fy, inside).moved, "a box inside: nothing moves");
    }
    return test_result();
}
