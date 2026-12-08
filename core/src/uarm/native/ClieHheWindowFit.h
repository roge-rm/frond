#pragma once
// The Handheld Engine CLIEs' window sizes the desktop fits a scale to: the body either side of the
// LCD, the jog tab and the strip below. A test checks them against deviceControlsWidth and
// deviceControlsHeight.

enum class ClieHhe { ux50, ux40, th55, vz90 };

struct ClieHheFitSize { int width, height; };

// The UX and VZ90 have their jogs on the front, so the jog placement changes nothing; the TH55's
// tab (its jog is on the back) sits left of the body beside the LCD unless hidden. keyboard hides
// the UX's keyboard rows only.
inline ClieHheFitSize clieHheWindowFit(ClieHhe model, bool keyboard, bool jogHidden, bool jogBesideKeyboard) {
    (void)jogBesideKeyboard;
    switch (model) {
        case ClieHhe::ux50:
        case ClieHhe::ux40: return {704, 320 + (keyboard ? 552 : 140)};
        case ClieHhe::th55: return {436 + (jogHidden ? 0 : 38), 480 + 150};
        case ClieHhe::vz90: return {624, 320 + 257};
    }
    return {0, 0};
}
