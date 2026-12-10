// Whether the focus views go to the runtime as a layer of their own (focus_layer) at a launch: the keys as read from the
// ini, the game and whether the layer composes its picture -> the mode and why (layer/config.cpp logs it). Pure, so a
// test can hold it for every game (ac_release_test: Assetto Corsa's clean ini stays on the composed path).
#pragma once

#include <cstring>

namespace simqvfr {

struct FocusLayerPick {
    int mode = 0;  // 0 composed as before, 1 a second projection layer, 2 a quad layer per eye (a test)
    enum class Why { Off, On, NotThisRelease, NotApplicable } why = Why::Off;
    bool oldKeyIgnored = false;  // off, and 2.0.2's [quad] focus_layer=1 still in the ini (no longer read)
};

// quadKey: [quad] focus_layer_on (default 0); testKey: [experiment] focus_layer (99 unset; 1 on for a test in any game
// the layer composes, 2 the quads); oldQuadKey: 2.0.2's [quad] focus_layer (0 unset). gameId: the game's id ("ace",
// "acc", "lmu", "ac", ...); composedHere: the layer composes this game's picture (ACE's API path, or a D3D11 game with
// separate views or eye columns).
// [quad] focus_layer_on=1 turns it on for ACE and ACC only in this release: every other game the layer composes (LMU,
// X-Plane, Assetto Corsa) keeps the composed picture (colour correction and a focus size that grows live aren't handled
// on the focus layer's path there yet); [experiment] focus_layer=1 turns it on there for a test.
inline FocusLayerPick focus_layer_pick(unsigned quadKey, unsigned testKey, unsigned oldQuadKey, const char* gameId,
                                       bool composedHere) {
    FocusLayerPick p;
    p.mode = testKey == 2 ? 2 : quadKey != 0 ? 1 : 0;
    p.oldKeyIgnored = p.mode == 0 && oldQuadKey != 0;
    const bool releaseGame = std::strcmp(gameId, "ace") == 0 || std::strcmp(gameId, "acc") == 0;
    if (p.mode == 1 && composedHere && !releaseGame && testKey != 1) {
        p.mode = 0;
        p.why = FocusLayerPick::Why::NotThisRelease;
    } else if (p.mode != 0 && !composedHere) {
        p.mode = 0;
        p.why = FocusLayerPick::Why::NotApplicable;
    } else if (p.mode != 0) {
        p.why = FocusLayerPick::Why::On;
    }
    return p;
}

}  // namespace simqvfr
