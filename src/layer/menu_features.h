// What the headset menu offers for a game's features (layer/menu.cpp menu_launch_sizes takes it first, then the run's
// own refinements: ACE's API path, the D3D11 layer's path, an adapter's QVFR). Pure, so the tests read a game's menu from
// its GameFeatures as the layer does (settings_menu_test: Assetto Corsa).
#pragma once

#include "games/game.h"
#include "quad/settings_menu.h"

namespace simqvfr::layer {

// `features` as game_features() gives it (its liveResolution the adapter's answer for this run); `peripheryNextStart`
// the adapter's or mod's qvfr_periphery_next_start.
inline void menu_game_features(MenuLaunch& m, const games::GameFeatures& features, bool peripheryNextStart) {
    m.cropPage = features.fovCrop;
    m.helmetPage = features.helmet;
    m.objectDetail = features.objectDetail;  // X-Plane only
    m.sharpening = features.sharpening;      // and the Color page with it (a game whose compositor runs)
    m.eyeOff = features.eyeOff;
    m.showcase = features.showcase;
    m.focusMask = features.focusMask;  // the pixels saved leave out what it skips (LMU)
    m.liveResolution = features.liveResolution;
    // A game whose periphery waits for its next start while its focus sizes are live (its adapter or mod says so).
    m.peripheryNextStart = m.liveResolution && peripheryNextStart;
    // The crop held at the launch's until the game's next start (GameFeatures::peripheryNextStart with fovCrop; the
    // layer's crop_held): the View page says so.
    m.cropNextStart = features.fovCrop && features.peripheryNextStart;
}

}  // namespace simqvfr::layer
