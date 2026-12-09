#pragma once
// The Handheld Engine CLIEs' window sizes the desktop fits a scale to: the LCD, the jog tab and
// the strip below (the UX's and VZ90's scaled to the screen's width). A test checks them against deviceControlsWidth and
// deviceControlsHeight.

enum class ClieHhe { ux50, ux40, th55, vz90 };

struct ClieHheFitSize { int width, height; };

// The UX and VZ90 have their jogs on the front, so the jog placement changes nothing; the TH55's
// tab (its jog is on the back) sits left of the LCD unless hidden, and its strip then spans both.
// keyboard hides the UX's keyboard rows only.
inline ClieHheFitSize clieHheWindowFit(ClieHhe model, bool keyboard, bool jogHidden, bool jogBesideKeyboard) {
    (void)jogBesideKeyboard;
    switch (model) {
        case ClieHhe::ux50:
        case ClieHhe::ux40: return {480, 320 + (keyboard ? 336 : 60)};
        case ClieHhe::th55: return {320 + (jogHidden ? 0 : 38), 480 + (jogHidden ? 54 : 61)};
        case ClieHhe::vz90: return {480, 320 + 128};
    }
    return {0, 0};
}
