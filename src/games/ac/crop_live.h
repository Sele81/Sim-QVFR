// Assetto Corsa's FOV crop changed live (the core's side; pure): the game keeps the crop it started with (it takes its
// projection once per race), and the crop asked since shows as a mask wherever it is tighter (quad/fov_crop.h
// shown_crop, the composed eye's rect: shown_rect). The focus boxes are kept inside that shown crop before the mod gets
// them (layer/views.cpp, qvfr_set_gaze), by the mod's own rule (mod_box_keep.h w2_keep_boxes_inside: one shift per axis
// for both eyes, the convergence kept), so the mod's own keep inside the launch's crop then has nothing to move.
#pragma once

#include "../../quad/fov_crop.h"
#include "mod_box_keep.h"

namespace ac {

// `located`: each eye's view as located (the launch's crop: left, right, up, down tangents); `fx` x `fy` the box's shares
// of that view (the core's box_x / box_y, as the mod gets them); `centre`: each eye's box centre (tangents), moved in
// place. Nothing moves when `shown` masks nothing beyond `launch`.
inline acmod::W2BoxKeep keep_boxes_in_shown(const float (&located)[2][4], const simqvfr::FovCrop& launch,
                                            const simqvfr::FovCrop& shown, double fx, double fy, float (&centre)[2][2]) {
    if (!simqvfr::crop_masks(shown, launch))
        return {};
    float view[2][4];
    for (int e = 0; e < 2; ++e)
        simqvfr::shown_tangents(located[e], launch, shown, e, view[e]);
    // The box keeps its size (a share of the located view); w2_keep_boxes_inside takes it as a share of the view it keeps
    // the box inside. Both eyes' views shrink by the same share, so one ratio holds for both.
    const double locW = located[0][1] - located[0][0], locH = located[0][2] - located[0][3];
    const double viewW = view[0][1] - view[0][0], viewH = view[0][2] - view[0][3];
    if (!(viewW > 0) || !(viewH > 0))
        return {};
    return acmod::w2_keep_boxes_inside(view, fx * locW / viewW, fy * locH / viewH, centre);
}

}  // namespace ac
