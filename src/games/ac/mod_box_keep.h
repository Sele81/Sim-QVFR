// The focus boxes kept inside a view (0.9.2, the FOV crop): the mod's rule (mod_w2_logic.h, W2's box), alone and std-only
// so the core's side of Assetto Corsa's live crop (crop_live.h, layer/views.cpp) keeps the boxes by the same rule.
#pragma once

#include <algorithm>
#include <cmath>

namespace acmod {

// Moves the two eyes' box centres (tangents x right, y up; `centre[v]` for view v over `eye[v]`: left, right, up, down)
// so that each box (`fx` x `fy` of its eye's tangent width and height, as w2_focus_tan draws it) lies inside its eye's
// view: one shift per axis for both eyes, as small as can be (their disparity, the depth convergence, kept), or where no
// one shift fits both, each eye on its own (centred on an axis where the box is larger than its view). Nothing moves
// for a box already inside. Returns whether anything moved; `together` false when the eyes were moved apart.
struct W2BoxKeep {
    bool moved = false, together = true;
    float dx[2] = {0, 0}, dy[2] = {0, 0};  // each view's shift (tangents)
};

inline W2BoxKeep w2_keep_boxes_inside(const float (&eye)[2][4], double fx, double fy, float (&centre)[2][2]) {
    W2BoxKeep k;
    for (int axis = 0; axis < 2; ++axis) {
        double lo[2], hi[2];
        for (int v = 0; v < 2; ++v) {
            const double low = axis == 0 ? eye[v][0] : eye[v][3], high = axis == 0 ? eye[v][1] : eye[v][2];
            const double half = (high - low) * (axis == 0 ? fx : fy) / 2;
            lo[v] = low + half - centre[v][axis];
            hi[v] = high - half - centre[v][axis];
        }
        const double l = std::max(lo[0], lo[1]), h = std::min(hi[0], hi[1]);
        double s[2];
        if (l <= h + 1e-9) {
            s[0] = s[1] = std::clamp(0.0, l, std::max(l, h));
        } else {
            k.together = false;
            for (int v = 0; v < 2; ++v)
                s[v] = lo[v] <= hi[v] ? std::clamp(0.0, lo[v], hi[v]) : (lo[v] + hi[v]) / 2;
        }
        for (int v = 0; v < 2; ++v) {
            if (std::fabs(s[v]) < 1e-6)  // (inside within rounding: a box as wide as its view)
                continue;
            k.moved = true;
            centre[v][axis] = static_cast<float>(centre[v][axis] + s[v]);
            (axis == 0 ? k.dx : k.dy)[v] = static_cast<float>(s[v]);
        }
    }
    if (!k.moved)
        k.together = true;
    return k;
}

}  // namespace acmod
